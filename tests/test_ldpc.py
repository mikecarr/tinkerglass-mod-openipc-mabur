import json
import unittest
from pathlib import Path

import numpy as np

from ht import ldpc

DATA = Path(__file__).parent / "data"


def unhex(text):
    return np.array([int(c) for c in bin(int(text, 16))[3:]], np.uint8)


class AgainstReference(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cases = json.loads((DATA / "ldpc_radiolab.json").read_text())

    def each(self):
        for c in self.cases:
            with self.subTest(ncbps=c["ncbps"], length=c["length"]):
                yield c, ldpc.plan(c["length"], c["ncbps"], stbc=False)

    def test_plan(self):
        for c, p in self.each():
            w = c["params"]
            self.assertEqual((p.symbols, p.n, p.shorten, p.puncture, p.repeat),
                             (w["nsym"], w["length"], w["shrt"], w["punc"], w["rep"]))

    def test_stbc_plan_rounds_to_symbol_pairs(self):
        # 52 bits a symbol in pairs has the same bit budget as 104 bits a symbol.
        for c in self.cases:
            if c["ncbps"] == 104:
                with self.subTest(length=c["length"]):
                    p, w = ldpc.plan(c["length"], 52, stbc=True), c["params"]
                    self.assertEqual((p.symbols, p.n, p.shorten, p.puncture, p.repeat),
                                     (2 * w["nsym"], w["length"], w["shrt"], w["punc"], w["rep"]))

    def test_encode(self):
        for c, p in self.each():
            np.testing.assert_array_equal(ldpc.encode(unhex(c["payload"]), p), unhex(c["coded"]))

    def test_decode_corrects_noise(self):
        rng = np.random.default_rng(2)
        sigma = 0.6
        for c, p in self.each():
            if c["length"] < 100:
                continue
            coded = unhex(c["coded"])
            rx = 1.0 - 2.0 * coded + rng.normal(0, sigma, len(coded))
            self.assertGreater(np.count_nonzero((rx < 0) != coded), 0)
            got, ok = ldpc.decode(2 * rx / sigma**2, p)
            self.assertTrue(ok)
            np.testing.assert_array_equal(got, unhex(c["payload"]))

    def test_decode_does_not_depend_on_signal_strength(self):
        c = next(c for c in self.cases if c["ncbps"] == 52 and c["length"] == 14)
        p = ldpc.plan(14, 52, stbc=False)
        for scale in (1e-6, 1e6):
            with self.subTest(scale=scale):
                rng = np.random.default_rng(6)
                rx = 1.0 - 2.0 * unhex(c["coded"]) + rng.normal(0, 0.6, len(unhex(c["coded"])))
                got, ok = ldpc.decode(rx * scale, p)
                self.assertTrue(ok)
                np.testing.assert_array_equal(got, unhex(c["payload"]))

    def test_decode_reports_failure_on_noise(self):
        p = ldpc.plan(1409, 52, stbc=False)
        noise = np.random.default_rng(5).normal(size=p.symbols * 52)
        self.assertFalse(ldpc.decode(noise, p)[1])


if __name__ == "__main__":
    unittest.main()
