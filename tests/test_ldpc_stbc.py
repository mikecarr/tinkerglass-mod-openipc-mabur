import unittest

import numpy as np

from ht import coding, receiver
from tests import ht_tx

SENDER = bytes.fromhex("57427505d600")  # mabur's fixed 802.11 sender address
PATHS = [[0.9, 0, 0.3j, 0.1], [0.5j, 0.4, 0, -0.2]]
LATER = [[0.4 * np.exp(1.2j) * c for c in PATHS[0]], [np.exp(-0.9j) * c for c in PATHS[1]]]  # as much as on the goggles on 2027-01-01 within a long packet


def frame(size, seed=1):
    body = np.random.default_rng(seed).integers(0, 256, size, np.uint8).tobytes()
    return coding.append_fcs(b"\x88\0\0\0" + b"\xff" * 6 + SENDER * 2 + b"\0\0\x20\0" + body)


class Generated(unittest.TestCase):
    def check(self, size, paths=PATHS, snr_db=15, cfo_hz=40e3, **mode):
        psdu = frame(size)
        x = ht_tx.through_air(ht_tx.packet(psdu, **mode), paths, snr_db, cfo_hz)
        packets = receiver.receive(x)
        self.assertEqual([p.error for p in packets], [None])
        p = packets[0]
        self.assertEqual((p.mcs, p.ldpc, p.stbc), (mode.get("mcs", 0), mode["use_ldpc"], int(mode["stbc"])))
        self.assertTrue(p.fcs_ok)
        self.assertEqual(p.psdu, psdu)

    def test_generator_matches_receiver_proven_on_recordings(self):
        for mcs in (0, 1):
            with self.subTest(mcs=mcs):
                self.check(300, mcs=mcs, use_ldpc=False, stbc=False)

    def test_ldpc(self):
        for mcs in (0, 1):
            for size in (20, 90, 400, 1405):
                with self.subTest(mcs=mcs, size=size):
                    self.check(size, mcs=mcs, use_ldpc=True, stbc=False)

    def test_stbc(self):
        for mcs in (0, 1):
            with self.subTest(mcs=mcs):
                self.check(300, mcs=mcs, use_ldpc=False, stbc=True)

    def test_ldpc_with_stbc(self):
        for mcs in (0, 1):
            for size in (20, 90, 400, 1405):
                with self.subTest(mcs=mcs, size=size):
                    self.check(size, mcs=mcs, use_ldpc=True, stbc=True)

    def test_stbc_survives_losing_either_antenna(self):
        for paths in ([[1], [0]], [[0], [1]]):
            with self.subTest(paths=paths):
                self.check(400, paths=paths, use_ldpc=True, stbc=True)


class BackToBack(unittest.TestCase):
    """The drone sends packets some 10 us apart, and the goggles' radio leaks a little of its own carrier."""

    def test_finds_every_packet_of_a_burst(self):
        for gap in (120, 200, 320, 440):
            with self.subTest(gap=gap):
                psdus = [frame(200, seed=n) for n in range(5)]
                quiet = np.zeros((2, gap))
                burst = np.concatenate([np.hstack([ht_tx.packet(f, use_ldpc=True, stbc=True), quiet]) for f in psdus], axis=1)
                x = ht_tx.through_air(burst, PATHS, 25, cfo_hz=-35e3, pad=3000)
                x += 0.1 * np.sqrt(np.mean(np.abs(x) ** 2))
                self.assertEqual([p.psdu for p in receiver.receive(x) if p.fcs_ok], psdus)


class Changing(unittest.TestCase):
    def test_follows_paths_that_change_within_a_packet(self):
        for mcs in (0, 1):
            for seed in range(3):
                with self.subTest(mcs=mcs, seed=seed):
                    psdu = frame(1405, seed)
                    x = ht_tx.through_air(ht_tx.packet(psdu, mcs=mcs, use_ldpc=True, stbc=True), PATHS, 20, 30e3, seed, later=LATER)
                    self.assertEqual([(p.fcs_ok, p.psdu) for p in receiver.receive(x)], [(True, psdu)])


def header_then_packet(**header):
    """Only the start of a long packet with that header, then a whole packet inside its announced time."""
    cut = ht_tx.packet(frame(1405), use_ldpc=True, stbc=True, **header)[:, :900]
    whole = ht_tx.packet(frame(200), use_ldpc=True, stbc=True)
    return ht_tx.through_air(np.hstack([cut, np.zeros((2, 700)), whole]), PATHS, 25)


class Headers(unittest.TestCase):
    def test_a_packet_it_cannot_decode_hides_no_other(self):
        packets = receiver.receive(header_then_packet(announce_mcs=27))
        self.assertEqual([(p.mcs, p.psdu) for p in packets], [(27, b""), (0, frame(200))])

    def test_ignores_impossible_headers(self):
        for header in (dict(reserved=0), dict(announce_mcs=123)):
            with self.subTest(**header):
                self.assertEqual([p.psdu for p in receiver.receive(header_then_packet(**header))], [frame(200)])


if __name__ == "__main__":
    unittest.main()
