"""native/tx.c, which makes the Wi-Fi packets for mabur's replies: compared with the Python transmitter, and read by our receiver."""
import subprocess
import tempfile
import unittest
from pathlib import Path

import numpy as np

from ht import coding, receiver
from tests import ht_tx
from tests import test_ldpc_stbc

NATIVE = Path(__file__).parent.parent / "native"
LEVEL = 500  # as the goggles' transmitter wants it
SIZES = (30, 37, 38, 65, 78, 79, 119, 120, 160, 161, 162, 300, 640, 900)  # bytes with the checksum: every kind of codeword


def frame(size):
    return test_ldpc_stbc.frame(size - 30)


class Transmit(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.folder = Path(folder.name)
        builds = [subprocess.Popen([NATIVE / "build.sh", cls.folder / name, name]) for name in ("txtest", "rxtest")]
        assert [b.wait() for b in builds] == [0, 0]

    def send(self, body, level=LEVEL):
        """The samples for a frame without its checksum, as the radio takes them."""
        source, out = self.folder / "frame", self.folder / "iq"
        source.write_bytes(body)
        subprocess.run([self.folder / "txtest", source, out, str(level)], check=True, stdout=subprocess.DEVNULL)
        return np.fromfile(out, np.int16).reshape(-1, 2)

    def test_the_same_samples_as_the_python_transmitter(self):
        for size in SIZES:
            with self.subTest(size=size):
                psdu = frame(size)
                want = ht_tx.packet(psdu, use_ldpc=True)[0] * LEVEL
                got = self.send(psdu[:-4]) @ [1, 1j]
                self.assertEqual(len(got), len(want))
                self.assertLess(np.abs(got - want).max(), 1)

    def test_both_receivers_read_it(self):
        for size in SIZES:
            with self.subTest(size=size):
                psdu = frame(size)
                x = ht_tx.through_air([self.send(psdu[:-4]) @ [1, 1j]], [[1, 0.3j, -0.1]], 12, cfo_hz=40e3)
                self.assertEqual([(p.mcs, p.ldpc, p.stbc, p.fcs_ok, p.psdu) for p in receiver.receive(x)], [(0, True, 0, True, psdu)])
                source, out = self.folder / "x", self.folder / "packets"
                np.asarray(x / LEVEL, np.complex64).tofile(source)
                subprocess.run([self.folder / "rxtest", source, "-r", "-o", out], check=True, stdout=subprocess.DEVNULL)
                self.assertEqual(out.read_bytes()[20:], psdu)

    def test_the_level_is_kept_and_nothing_is_cut_off(self):
        for level in (100, LEVEL, 2000):
            iq = self.send(frame(300)[:-4], level) @ [1, 1j]
            self.assertAlmostEqual(np.sqrt(np.mean(np.abs(iq) ** 2)) / level, 1, delta=0.05)
            self.assertLess(np.abs(iq).max(), 32767)

    def test_too_long_or_empty_is_refused(self):
        for size, good in ((0, False), (896, True), (897, False)):
            (self.folder / "frame").write_bytes(bytes(size))
            r = subprocess.run([self.folder / "txtest", self.folder / "frame", self.folder / "iq", "500"], capture_output=True)
            self.assertEqual(r.returncode == 0, good, size)


if __name__ == "__main__":
    unittest.main()
