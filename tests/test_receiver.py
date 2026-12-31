import unittest
from pathlib import Path

import numpy as np

from ht import receiver

DATA = Path(__file__).parent / "data"
# From the recordings' original file names.
ADDRESSES = {bytes.fromhex("985fd3c70627"), bytes.fromhex("e8de27906e42")}


def load(name):
    iq = np.fromfile(DATA / name, "<i2").astype(float)
    return iq[::2] + 1j * iq[1::2]


def good(packets):
    return [p for p in packets if p.fcs_ok]


class RealRecordings(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.iq = {0: load("openofdm_mcs0.dat"), 1: load("openofdm_mcs1.dat")}

    def test_decodes_packets_with_known_addresses(self):
        for mcs, iq in self.iq.items():
            with self.subTest(mcs=mcs):
                packets = good(receiver.receive(iq))
                self.assertTrue(packets)
                for p in packets:
                    self.assertEqual((p.mcs, p.ldpc, p.stbc), (mcs, False, 0))
                    self.assertEqual({p.psdu[4:10], p.psdu[10:16]}, ADDRESSES)

    def test_every_ht_header_found_gives_a_good_packet(self):
        for mcs, iq in self.iq.items():
            with self.subTest(mcs=mcs):
                packets = receiver.receive(iq)
                self.assertEqual([p.error for p in packets], [None] * len(packets))
                self.assertEqual(len(good(packets)), len(packets))

    def test_tolerates_carrier_offset(self):
        iq = self.iq[0]
        want = [p.psdu for p in receiver.receive(iq)]
        for hz in (-100e3, 100e3):
            with self.subTest(hz=hz):
                shifted = iq * np.exp(2j * np.pi * hz / 20e6 * np.arange(len(iq)))
                self.assertEqual([p.psdu for p in good(receiver.receive(shifted))], want)

    def test_tolerates_noise_at_10_db(self):
        iq = self.iq[0]
        want = [p.psdu for p in receiver.receive(iq)]
        first = receiver.receive(iq)[0].start
        power = np.mean(np.abs(iq[first:first + 4000]) ** 2)
        rng = np.random.default_rng(3)
        noise = rng.normal(size=len(iq)) + 1j * rng.normal(size=len(iq))
        noisy = iq + noise * np.sqrt(power / 10 / 2)
        self.assertEqual([p.psdu for p in good(receiver.receive(noisy))], want)


class NoSignal(unittest.TestCase):
    def test_noise_gives_no_packets(self):
        rng = np.random.default_rng(4)
        noise = rng.normal(size=50000) + 1j * rng.normal(size=50000)
        self.assertEqual(receiver.receive(noise), [])


if __name__ == "__main__":
    unittest.main()
