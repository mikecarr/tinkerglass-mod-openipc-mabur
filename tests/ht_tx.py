"""Makes 802.11n (HT-mixed, 20 MHz, one spatial stream) test signals at 20 MS/s."""
import numpy as np

from ht import coding, ldpc
from ht import receiver as rx

STF_TONES = np.array([-24, -20, -16, -12, -8, -4, 4, 8, 12, 16, 20, 24])
STF = np.array([1, -1, 1, -1, -1, 1, -1, -1, 1, 1, 1, 1]) * (1 + 1j)
PILOTS_TWO = np.array([[1, 1, -1, -1], [1, -1, -1, 1]])


def _bits(value, count):
    return [(value >> i) & 1 for i in range(count)]


def _interleave(bits, columns):
    n = len(bits)
    k = np.arange(n)
    out = np.empty(n, np.uint8)
    out[n // columns * (k % columns) + k // columns] = bits
    return out


def _time(tones, values, delay, prefix=16):
    spectrum = np.zeros(64, complex)
    spectrum[tones] = values * np.exp(-2j * np.pi * tones * delay / 64) / np.sqrt(len(tones))
    wave = np.fft.ifft(spectrum) * 64
    return np.concatenate([wave[-prefix:], wave]) if prefix else wave


def _legacy_symbol(bits, polarity, delay, rotation=1):
    data = (2.0 * _interleave(coding.conv_encode(bits), 16) - 1) * rotation
    return _time(np.concatenate([rx.L_DATA, rx.PILOTS]),
                 np.concatenate([data, rx.PILOT_SIGNS * polarity]), delay)


def _payload(psdu, mcs, use_ldpc, stbc, seed=0x5D):
    """Coded bits, one row per OFDM symbol."""
    per_symbol = 52 * (mcs + 1)
    data = np.concatenate([np.zeros(16, np.uint8), np.unpackbits(np.frombuffer(psdu, np.uint8), bitorder="little")])
    if use_ldpc:
        p = ldpc.plan(len(psdu), per_symbol, stbc)
        return ldpc.encode(data ^ coding.scrambler_sequence(seed, len(data)), p).reshape(-1, per_symbol)
    step = per_symbol // 2 * (2 if stbc else 1)
    total = step * -(-(len(data) + 6) // step)
    padded = np.concatenate([data, np.zeros(total - len(data), np.uint8)]) ^ coding.scrambler_sequence(seed, total)
    padded[len(data):len(data) + 6] = 0
    rows = coding.conv_encode(padded).reshape(-1, per_symbol)
    return np.array([_interleave(r, 13) for r in rows])


def packet(psdu, mcs=0, use_ldpc=False, stbc=False, announce_mcs=None, reserved=1):
    """Samples for each transmit antenna: two with STBC, else one. The last two change only the header."""
    coded = _payload(psdu, mcs, use_ldpc, stbc) * 2.0 - 1
    data = coded if mcs == 0 else (coded[:, ::2] + 1j * coded[:, 1::2]) / np.sqrt(2)
    count = len(data)
    if stbc:
        other = np.empty_like(data)
        other[::2], other[1::2] = -np.conj(data[1::2]), np.conj(data[::2])
        streams, training = [data, other], [[1, -1], [1, 1]]
    else:
        streams, training = [data], [[1]]

    after_legacy = 2 + 1 + len(training[0]) + count  # HT-SIG, HT-STF, HT-LTFs, data
    l_sig = _bits(0b1011, 4) + [0] + _bits(3 * after_legacy - 3, 12)
    l_sig = np.array(l_sig + [sum(l_sig) % 2] + [0] * 6, np.uint8)
    head = np.array(_bits(mcs if announce_mcs is None else announce_mcs, 7) + [0] + _bits(len(psdu), 16) + [1, 1, reserved, 0]
                    + _bits(int(stbc), 2) + [int(use_ldpc), 0, 0, 0], np.uint8)
    ht_sig = np.concatenate([head, coding.crc8(head), np.zeros(6, np.uint8)])
    ht_sig = _interleave_halves(ht_sig)

    antennas = []
    for a, stream in enumerate(streams):
        old, new = -4 * a, -8 * a  # cyclic shifts of 200 and 400 ns
        short, long = _time(STF_TONES, STF, old, 0), _time(rx.L_TONES, rx.L_LTF, old, 0)
        parts = [np.tile(short, 3)[:160], long[-32:], long, long, _legacy_symbol(l_sig, rx.POLARITY[0], old)]
        parts += [_time(np.concatenate([rx.L_DATA, rx.PILOTS]), np.concatenate([half, rx.PILOT_SIGNS * rx.POLARITY[1 + i]]), old)
                  for i, half in enumerate(ht_sig)]
        parts.append(_time(STF_TONES, STF, new))
        parts += [_time(rx.HT_TONES, rx.HT_LTF * sign, new) for sign in training[a]]
        signs = PILOTS_TWO[a] if stbc else rx.PILOT_SIGNS
        for n, row in enumerate(stream):
            pilots = signs[(n + np.arange(4)) % 4] * rx.POLARITY[(n + 3) % 127]
            parts.append(_time(np.concatenate([rx.HT_DATA, rx.PILOTS]), np.concatenate([row, pilots]), new))
        antennas.append(np.concatenate(parts) / np.sqrt(len(streams)))
    return np.array(antennas)


def _interleave_halves(bits):
    """HT-SIG is coded across two symbols and sent on the imaginary axis."""
    coded = coding.conv_encode(bits)
    return [(2.0 * _interleave(half, 16) - 1) * 1j for half in (coded[:48], coded[48:])]


def through_air(antennas, paths, snr_db, cfo_hz=0.0, seed=0, pad=500, later=None):
    """One receive antenna. `paths` holds each transmit antenna's impulse response, which changes steadily to `later`."""
    signal = sum(np.convolve(a, p) for a, p in zip(antennas, paths))
    if later:
        part = np.linspace(0, 1, len(signal))
        signal = (1 - part) * signal + part * sum(np.convolve(a, p) for a, p in zip(antennas, later))
    power = np.mean(np.abs(signal) ** 2)
    x = np.concatenate([np.zeros(pad), signal, np.zeros(pad)])
    x = x * np.exp(2j * np.pi * cfo_hz / 20e6 * np.arange(len(x)))
    rng = np.random.default_rng(seed)
    noise = rng.normal(size=len(x)) + 1j * rng.normal(size=len(x))
    return x + noise * np.sqrt(power / 10 ** (snr_db / 10) / 2)
