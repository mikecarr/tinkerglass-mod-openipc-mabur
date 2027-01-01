"""Find and decode 802.11n (HT-mixed, 20 MHz) packets in 20 MS/s samples.

Written to be read and compared against, not to be fast. Handles MCS 0 and 1 with the long
guard interval, with or without LDPC and STBC; other packets are reported with `error`.
"""
from dataclasses import dataclass

import numpy as np

from ht import coding, ldpc

CP, NFFT = 16, 64
SYM = CP + NFFT
LIKENESS = 0.25  # least likeness to the training symbols worth a try; noise rarely gets there
EARLY = 4  # FFT windows start this far inside the guard interval

_L_LTF = np.array(
    [1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 0,
     1, -1, -1, 1, 1, -1, 1, -1, 1, -1, -1, -1, -1, -1, 1, 1, -1, -1, 1, -1, 1, -1, 1, 1, 1, 1])
L_TONES = np.array([k for k in range(-26, 27) if k])
HT_TONES = np.array([k for k in range(-28, 29) if k])
L_LTF = _L_LTF[_L_LTF != 0]
HT_LTF = np.concatenate([[1, 1], L_LTF, [-1, -1]])

PILOTS = np.array([-21, -7, 7, 21])
PILOT_SIGNS = np.array([1, 1, 1, -1])
PILOT_SIGNS_HT = {1: PILOT_SIGNS[None], 2: np.array([[1, 1, -1, -1], [1, -1, -1, 1]])}  # by transmit antennas
POLARITY = 1 - 2 * coding.scrambler_sequence(0x7F, 127).astype(int)
L_DATA = np.array([k for k in L_TONES if k not in PILOTS])
HT_DATA = np.array([k for k in HT_TONES if k not in PILOTS])


@dataclass
class Packet:
    start: int  # sample index of the first long training symbol
    cfo_hz: float
    mcs: int
    length: int
    ldpc: bool
    stbc: int
    aggregated: bool
    psdu: bytes = b""
    fcs_ok: bool = False
    error: str | None = None


def _ltf_waveform():
    spectrum = np.zeros(NFFT, complex)
    spectrum[L_TONES] = L_LTF
    return np.fft.ifft(spectrum)


_LTF_TIME = _ltf_waveform()


def _repeats(x, lag=16, span=64):
    """Where the signal repeats every `lag` samples, as the short training field does."""
    if len(x) < lag + span:
        return np.array([], int)
    window = np.ones(span)
    # The radio leaks a little of its own carrier, which repeats too; the training field has no such part.
    x = x - np.convolve(x, window / span, "same")
    corr = np.convolve(x[lag:] * np.conj(x[:-lag]), window, "valid")
    power = np.convolve(np.abs(x[lag:]) ** 2 + np.abs(x[:-lag]) ** 2, window, "valid") / 2
    return np.flatnonzero(np.abs(corr) > 0.6 * np.maximum(power, 1e-12))


def _likeness(x, ltf):
    """How much the samples look like the two long training symbols, 0 to 1."""
    symbols = x[ltf:ltf + 2 * NFFT].reshape(2, NFFT)
    energy = np.sum(np.abs(symbols) ** 2, axis=1) * np.sum(np.abs(_LTF_TIME) ** 2)
    return np.mean(np.abs(symbols @ np.conj(_LTF_TIME)) / np.sqrt(np.maximum(energy, 1e-30)))


def _spectrum(x, at):
    return np.fft.fft(x[at - EARLY:at - EARLY + NFFT])


def _bpsk_symbol(x, at, channel, polarity):
    """Soft bits of one legacy-format symbol whose useful part starts at `at`."""
    y = _spectrum(x, at)
    pilots = np.vdot(channel[PILOTS] * PILOT_SIGNS * polarity, y[PILOTS])
    y = y * np.conj(pilots) / max(abs(pilots), 1e-12)
    return y[L_DATA] * np.conj(channel[L_DATA])


def _deinterleave(llr, columns, bits_per_tone):
    n = len(llr)
    k = np.arange(n)
    return llr[n // columns * (k % columns) + k // columns]


def _to_int(bits):
    return int(sum(int(b) << i for i, b in enumerate(bits)))


def _read_l_sig(soft):
    """Legacy length in bytes, or None. HT-mixed packets always announce 6 Mbit/s."""
    bits = coding.viterbi(_deinterleave(soft, 16, 1))
    if bits[:18].sum() % 2 or bits[18:].any() or bits[:4].tolist() != [1, 1, 0, 1]:
        return None
    return _to_int(bits[5:17])


def _read_ht_sig(soft):
    bits = coding.viterbi(np.concatenate([_deinterleave(s, 16, 1) for s in soft]))
    if (coding.crc8(bits[:34]) != bits[34:42]).any() or bits[42:].any() or not bits[26] or _to_int(bits[:7]) > 76:
        return None
    return dict(mcs=_to_int(bits[:7]), wide=bool(bits[7]), length=_to_int(bits[8:24]),
                aggregated=bool(bits[27]), stbc=_to_int(bits[28:30]), ldpc=bool(bits[30]),
                short_gi=bool(bits[31]), extra_streams=_to_int(bits[32:34]))


def _unsupported(sig):
    checks = [(sig["mcs"] > 1, f"MCS {sig['mcs']}"), (sig["wide"], "40 MHz"),
              (sig["stbc"] > 1, f"STBC {sig['stbc']}"), (sig["short_gi"], "short guard interval"),
              (sig["extra_streams"], "extension streams")]
    names = [name for failed, name in checks if failed]
    return "not supported yet: " + ", ".join(names) if names else None


# How far a tone's path is taken from what its neighbours show: a triangle over 3 tones to each side. A flat average would not be stable.
_NEAR = np.maximum(0, 1 - np.abs(np.arange(-28, 29)[:, None] - HT_DATA) / 4)
_NEAR /= _NEAR.sum(axis=1, keepdims=True)
FOLLOW = 0.1  # of what a pair of symbols shows
SURE = 2  # a point at least half as far out as it should be is taken for what it seems. More loses weak packets


def _points(x, first, channels, count, bits_per_tone):
    """Transmitted points of the data tones of each symbol, weighted by how well each was received.

    The pilots correct phase and timing drift. With STBC the paths are also followed as they change, by the points themselves."""
    out = np.empty((count, len(HT_DATA)), complex)
    channels = channels.copy()
    tones = np.empty_like(out)
    slope = 0.0
    for n in range(count):
        y = _spectrum(x, first + n * SYM)
        signs = PILOT_SIGNS_HT[len(channels)][:, (n + np.arange(4)) % 4] * POLARITY[(n + 3) % 127]
        expected = (channels[:, PILOTS] * signs).sum(axis=0)
        p = y[PILOTS] * np.conj(expected) * np.exp(-1j * slope * PILOTS)
        common = np.angle(p.sum())
        residual = p * np.exp(-1j * common)
        slope += 0.1 * np.sum(PILOTS * residual.imag) / max(np.sum(PILOTS**2 * np.abs(p)), 1e-12)
        tones[n] = y[HT_DATA] * np.exp(-1j * (common + slope * HT_DATA))
        h = channels[:, HT_DATA]
        if len(h) == 1:
            out[n] = tones[n] * np.conj(h[0])
        elif n % 2:
            # STBC: antenna 1 sends a, b and antenna 2 sends -b*, a* over two symbols.
            even, odd = tones[n - 1], tones[n]
            out[n - 1] = np.conj(h[0]) * even + h[1] * np.conj(odd)
            out[n] = np.conj(h[0]) * odd - h[1] * np.conj(even)
            a, b = (_likely(z / ((np.abs(h) ** 2).sum(axis=0) + 1e-12), bits_per_tone) for z in (out[n - 1], out[n]))
            even, odd = even - h[0] * a + h[1] * np.conj(b), odd - h[0] * b - h[1] * np.conj(a)  # what they do not explain
            shown = np.stack([even * np.conj(a) + odd * np.conj(b), odd * a - even * b]) / 2
            channels[:, np.arange(-28, 29)] += FOLLOW * shown @ _NEAR.T
    return out


def _likely(points, bits_per_tone):
    """The points that were sent; only those in real doubt are nearer to 0, and so count less."""
    most = np.sqrt(1 / bits_per_tone)
    real = np.clip(SURE * points.real, -most, most)
    return real if bits_per_tone == 1 else real + 1j * np.clip(SURE * points.imag, -most, most)


def _soft_bits(points, bits_per_tone):
    """One row per symbol. Points carry 1 as +1; soft bits are positive for 0."""
    if bits_per_tone == 1:
        return -points.real
    return -np.stack([points.real, points.imag], axis=-1).reshape(len(points), -1)


def _decode_at(x, ltf):
    """Decode the packet whose first long training symbol starts at `ltf`.

    Returns the packet and where it ends, or None twice without a valid HT header.
    """
    l_sig, ht_sig = ltf + 2 * NFFT + CP, ltf + 2 * NFFT + SYM + CP
    ht_ltf = ht_sig + 3 * SYM  # after two HT-SIG symbols and the HT short training field
    if ltf < 2 * NFFT or ht_ltf + SYM > len(x):
        return None, None

    first, second = x[ltf:ltf + NFFT], x[ltf + NFFT:ltf + 2 * NFFT]
    cfo = np.angle(np.vdot(first, second)) / NFFT
    # The long symbols only resolve +-156 kHz; the short ones pick the right multiple.
    short = x[ltf - 160:ltf - 48] if ltf >= 160 else x[:ltf - 48]
    coarse = np.angle(np.vdot(short[:-16], short[16:])) / 16
    cfo += 2 * np.pi / NFFT * np.round((coarse - cfo) * NFFT / (2 * np.pi))

    base = EARLY - ltf  # position in x -> position in y

    def corrected(end):
        return x[ltf - EARLY:end] * np.exp(-1j * cfo * np.arange(end - ltf + EARLY))

    y = corrected(ht_ltf)

    legacy = np.zeros(NFFT, complex)
    legacy[L_TONES] = (_spectrum(y, ltf + base) + _spectrum(y, ltf + NFFT + base))[L_TONES] * L_LTF / 2
    legacy_length = _read_l_sig(-_bpsk_symbol(y, l_sig + base, legacy, POLARITY[0]).real)
    if legacy_length is None:
        return None, None
    rotated = [_bpsk_symbol(y, ht_sig + n * SYM + base, legacy, POLARITY[1 + n]) for n in range(2)]
    sig = _read_ht_sig([-s.imag for s in rotated])
    if sig is None:
        return None, None

    packet = Packet(ltf, cfo * 20e6 / (2 * np.pi), sig["mcs"], sig["length"], sig["ldpc"],
                    sig["stbc"], sig["aggregated"])
    resume = l_sig + SYM - CP + int(np.ceil((legacy_length + 3) / 3)) * SYM
    packet.error = _unsupported(sig)
    if packet.error:
        return packet, ltf + NFFT  # the header may be false and hide other packets

    bits_per_tone = sig["mcs"] + 1
    antennas = 1 + sig["stbc"]
    used = 16 + 8 * sig["length"]
    if sig["ldpc"]:
        layout = ldpc.plan(sig["length"], 52 * bits_per_tone, stbc=bool(sig["stbc"]))
        count = layout.symbols
    else:
        count = antennas * -(-(used + 6) // (26 * bits_per_tone * antennas))
    first_data = ht_ltf + antennas * SYM
    if first_data + count * SYM - CP > len(x):
        packet.error = "recording ends inside the packet"
        return packet, len(x)

    y = corrected(first_data + count * SYM)
    training = [_spectrum(y, ht_ltf + n * SYM + base)[HT_TONES] * HT_LTF for n in range(antennas)]
    channels = np.zeros((antennas, NFFT), complex)
    if sig["stbc"]:
        channels[0, HT_TONES] = (training[0] - training[1]) / 2
        channels[1, HT_TONES] = (training[0] + training[1]) / 2
    else:
        channels[0, HT_TONES] = training[0]
    soft = _soft_bits(_points(y, first_data + base, channels, count, bits_per_tone), bits_per_tone)
    if sig["ldpc"]:
        scrambled, _ = ldpc.decode(soft.ravel(), layout)
    else:
        soft = np.concatenate([_deinterleave(row, 13, bits_per_tone) for row in soft])
        scrambled = coding.viterbi(soft[:2 * (used + 6)])
    clear = coding.descramble(scrambled)
    packet.psdu = np.packbits(clear[16:used], bitorder="little").tobytes()
    packet.fcs_ok = coding.fcs_ok(packet.psdu)
    return packet, resume


def receive(x):
    """All packets with a valid HT header in the samples `x`, in order."""
    x = np.asarray(x, complex)
    candidates = _repeats(x)
    packets, position = [], 0
    while True:
        i = np.searchsorted(candidates, position)
        if i == len(candidates):
            return packets
        at = int(candidates[i])
        search = x[at:at + 480]
        if len(search) < 3 * NFFT:
            return packets
        match = np.abs(np.correlate(search, _LTF_TIME, "valid"))
        ltf = at + int(np.argmax(match[:-NFFT] + match[NFFT:]))
        packet = None
        if _likeness(x, ltf) > LIKENESS:
            packet, resume = _decode_at(x, ltf)
        if packet:
            packets.append(packet)
            position = max(resume, at + 16)
        else:
            position = at + 48  # not past a packet that starts right after a false alarm
