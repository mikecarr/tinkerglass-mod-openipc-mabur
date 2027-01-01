"""Packets for the goggles' own transmitter: back inside the radio with native/loop.c, or on the air with native/send.c (docs/trials.md).

    python3 loopback.py make TXTEST RATE WAVE FRAME...      the samples for loop, at RATE million a second. FRAME: a file, without its checksum
    python3 loopback.py check CAPTURE FRAME...              which of them came back
    python3 loopback.py single TXTEST WAVE FRAME            the samples for send
    python3 loopback.py heard PACKETS FRAME...              how often each is in what `card -o PACKETS` heard
"""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

from ht import receiver

RATE = 27          # million samples a second, of what the radio records
LEVEL = 500        # as fpvOS uses for its replies
GAP = 40e-6        # seconds before every packet
RECORDED = 1e-3    # seconds
PLAYED = 1.03e-3   # at least: the transmitter must not run dry while it is recorded


def resample(x, rate, new):
    """By way of the spectrum: for a signal that is narrower than both rates. The length has to fit both."""
    n, out = len(x), len(x) * new // rate
    spectrum, half = np.fft.fft(x), min(n, out) // 2
    wide = np.zeros(out, complex)
    wide[:half], wide[out - half:] = spectrum[:half], spectrum[n - half:]
    return np.fft.ifft(wide) * out / n


def samples(txtest, frame):
    with tempfile.TemporaryDirectory() as d:
        source, out = Path(d) / "frame", Path(d) / "iq"
        source.write_bytes(frame)
        subprocess.run([txtest, source, out, str(LEVEL)], check=True, stdout=subprocess.DEVNULL)
        return np.fromfile(out, np.int16).reshape(-1, 2) @ [1, 1j]


def save(x, path):
    iq = np.round(np.stack([x.real, x.imag], 1))
    if np.abs(iq).max() > 2047:
        raise ValueError("too loud for the transmitter's 12 bits")
    iq.astype(np.int16).tofile(path)


def make_single(txtest, frame, path):
    """One packet at 24 MS/s, 10 us after the start, and 500 kHz lower: the radio's middle is that much above the channel's."""
    x = np.concatenate([np.zeros(200), samples(txtest, frame), np.zeros(200)])
    x = resample(np.concatenate([x, np.zeros(-len(x) % 5)]), 20, 24)
    x = x * np.exp(-2j * np.pi * 0.5 / 24 * np.arange(len(x)))
    save(np.concatenate([x, np.zeros(-len(x) % 1024)]), path)


def heard(path, frames):
    """native/card.c writes a packet's length, time and number, and what follows the header, which is 24 bytes here."""
    data, at, bodies = Path(path).read_bytes(), 0, []
    while at + 14 <= len(data):
        length = struct.unpack_from("<I", data, at)[0]
        bodies.append(data[at + 14:at + 14 + length])
        at += 14 + length
    return [bodies.count(f[24:]) for f in frames]


def make(txtest, frames, rate, path):
    parts = []
    for frame in frames:
        parts += [np.zeros(round(GAP * 20e6)), samples(txtest, frame)]
    x = np.concatenate(parts)
    if len(x) > (RECORDED - GAP) * 20e6:
        raise ValueError("these packets take too long")
    x = resample(np.concatenate([x, np.zeros(round(2 * RECORDED * 20e6) - len(x))]), 20, rate)
    save(x[:int(np.ceil(PLAYED * rate * 1e6 / 1024)) * 1024], path)


def capture(path):
    """The first of the two antennas in what the radio recorded."""
    return np.fromfile(path, np.int16).reshape(-1, 4)[:, :2] @ [1, 1j]


def packets(x):
    x = x[:len(x) // RATE * RATE]
    return [p.psdu[:-4] for p in receiver.receive(resample(x - x.mean(), RATE, 20)) if p.fcs_ok]


def main():
    what, *rest = sys.argv[1:] or [""]
    if what == "make" and len(rest) > 3:
        txtest, rate, path, *names = rest
        make(Path(txtest).resolve(), [Path(n).read_bytes() for n in names], int(rate), path)
    elif what == "check" and len(rest) > 1:
        x, sent = capture(rest[0]), [Path(n).read_bytes() for n in rest[1:]]
        came = packets(x)
        part = np.abs(x - x.mean())
        print(f"level {np.sqrt((part ** 2).mean()):.0f}, highest {part.max():.0f}, constant part {abs(x.mean()):.0f}")
        print(f"{sum(f in came for f in sent)} of {len(sent)} packets came back whole, and {sum(f not in sent for f in came)} others")
        return came != sent
    elif what == "single" and len(rest) == 3:
        make_single(Path(rest[0]).resolve(), Path(rest[2]).read_bytes(), rest[1])
    elif what == "heard" and len(rest) > 1:
        for name, n in zip(rest[1:], heard(rest[0], [Path(n).read_bytes() for n in rest[1:]])):
            print(f"{Path(name).name}: heard {n} times")
    else:
        print(__doc__)
        return 2


if __name__ == "__main__":
    sys.exit(main())
