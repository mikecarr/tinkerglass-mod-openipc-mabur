"""Read recordings made by OpenOFDM's IQ recorder on the goggles (IQ_NNNN.iqp).

The file is a run of frames, each a 16-byte header and int8 I/Q samples at 30.72 MS/s.
"""
import struct

import numpy as np

RATE = 30_720_000
_HEADER = struct.Struct("<IHBBHHI")  # magic, sequence, format, shift, samples, peak, lost before
_MAGIC = 0x31505149
_FORMAT = 12


def read(path, start=0.0, seconds=None):
    """Samples of the wanted time; those the recorder lost are zeros."""
    first = round(start * RATE)
    last = None if seconds is None else first + round(seconds * RATE)
    parts, at = [], 0
    with open(path, "rb") as f:
        while last is None or at < last:
            head = f.read(_HEADER.size)
            if len(head) < _HEADER.size:
                break
            magic, _, fmt, shift, n, _, lost = _HEADER.unpack(head)
            if magic != _MAGIC or fmt & 0x0F != _FORMAT:
                raise ValueError(f"{path}: no IQP1 frame with 8-bit 30.72 MS/s samples at byte {f.tell() - len(head)}")
            end = at + lost + n
            if end <= first:
                f.seek(2 * n, 1)
            else:
                raw = np.frombuffer(f.read(2 * n), np.int8)
                raw = raw[:len(raw) // 2 * 2].reshape(-1, 2).astype(np.float32)
                values = (2 * raw + 1) * 2.0 ** (shift - 1)  # middle of the step each value stands for
                block = np.concatenate([np.zeros(lost, np.complex64), values[:, 0] + 1j * values[:, 1]])
                parts.append(block[max(0, first - at):None if last is None else last - at])
            at = end
    return np.concatenate(parts) if parts else np.zeros(0, np.complex64)


def to_20msps(x, offset_hz=0.0):
    """Move the signal at `offset_hz` to 0 Hz and resample to 20 MS/s (125/192)."""
    n = len(x) // 192 * 192
    x = x[:n] * np.exp(-2j * np.pi * offset_hz / RATE * np.arange(n))
    out, spectrum = n // 192 * 125, np.fft.fft(x)
    half = out // 2
    return np.fft.ifft(np.concatenate([spectrum[:out - half], spectrum[n - half:]])) * out / n
