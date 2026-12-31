import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np

from ht import iqp, receiver
from tests import ht_tx
from tests.test_ldpc_stbc import PATHS, frame


def write(path, x, shift=2, lost_before=None, size=1000, shifts=None):
    """A recording as OpenOFDM's IQ recorder writes it: 30.72 MS/s, int8 I/Q in frames.

    With `shifts` the frames take turns using those."""
    shifts = shifts or [shift]
    scale = 100 * 2**min(shifts) / np.abs(x).max()
    raw = np.column_stack([x.real, x.imag]) * scale
    with open(path, "wb") as f:
        for seq, at in enumerate(range(0, len(raw), size)):
            shift = shifts[seq % len(shifts)]
            part = np.clip(np.floor(raw[at:at + size] / 2**shift), -128, 127).astype(np.int8)
            lost = (lost_before or {}).get(seq, 0)
            f.write(struct.pack("<IHBBHHI", 0x31505149, seq & 0xFFFF, 12, shift, len(part), 0, lost))
            f.write(part.tobytes())


class Recording(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = Path(self.dir.name) / "IQ_0001.iqp"

    def test_sample_values_follow_each_frames_shift(self):
        self.path.write_bytes(struct.pack("<IHBBHHI", 0x31505149, 0, 12, 3, 2, 0, 0) + bytes([1, 0, 0xFF, 5]))
        np.testing.assert_array_equal(iqp.read(self.path), [12 + 4j, -4 + 44j])

    def test_lost_samples_become_zeros(self):
        write(self.path, np.ones(2000, complex), lost_before={1: 7})
        x = iqp.read(self.path)
        self.assertEqual(len(x), 2007)
        np.testing.assert_array_equal(np.flatnonzero(x == 0), np.arange(1000, 1007))

    def test_reads_only_the_requested_time(self):
        write(self.path, np.exp(0.01j * np.arange(5000)))
        whole = iqp.read(self.path)
        part = iqp.read(self.path, start=1500 / iqp.RATE, seconds=1200 / iqp.RATE)
        np.testing.assert_array_equal(part, whole[1500:2700])

    def test_rejects_other_files(self):
        self.path.write_bytes(b"not a recording at all")
        with self.assertRaisesRegex(ValueError, "IQP1"):
            iqp.read(self.path)

    def test_decodes_mabur_channel_161_recorded_on_r5(self):
        psdu = frame(1405)
        x = ht_tx.through_air(ht_tx.packet(psdu, use_ldpc=True, stbc=True), PATHS, 20, cfo_hz=30e3)
        x = np.concatenate([x, np.zeros(-len(x) % 125)])
        spectrum, n = np.fft.fft(x), len(x)
        wide = np.zeros(n // 125 * 192, complex)
        wide[:n // 2], wide[-(n - n // 2):] = spectrum[:n // 2], spectrum[n // 2:]
        up = np.fft.ifft(wide) * np.exp(-2j * np.pi * 1e6 / iqp.RATE * np.arange(len(wide)))
        write(self.path, up)
        packets = receiver.receive(iqp.to_20msps(iqp.read(self.path), offset_hz=-1e6))
        self.assertEqual([p.psdu for p in packets if p.fcs_ok], [psdu])


if __name__ == "__main__":
    unittest.main()
