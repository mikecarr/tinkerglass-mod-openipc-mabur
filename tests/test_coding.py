import unittest

import numpy as np

from ht import coding


def bits(text):
    return np.array([int(c) for c in text if c in "01"], np.uint8)


class StandardVectors(unittest.TestCase):
    """Worked examples from IEEE 802.11."""

    def test_scrambler_all_ones_sequence(self):
        want = bits("00001110 11110010 11001001 00000010 00100110 00101110 10110110 00001100"
                    "11010100 11100111 10110100 00101010 11111010 01010001 10111000 1111111")
        np.testing.assert_array_equal(coding.scrambler_sequence(0x7F, 127), want)

    def test_signal_field_convolutional_code(self):
        signal = bits("1011 0001 0011 0000 0000 0000")
        want = bits("1101 0001 1010 0001 0000 0010 0011 1110 0111 0000 0000 0000")
        np.testing.assert_array_equal(coding.conv_encode(signal), want)

    def test_ht_sig_crc(self):
        field = bits("1111 0001 0010 0110 0000 0000 1110 0000 00")
        np.testing.assert_array_equal(coding.crc8(field), bits("1010 1000"))


class Coding(unittest.TestCase):
    def test_viterbi_corrects_scattered_errors(self):
        rng = np.random.default_rng(1)
        data = np.concatenate([rng.integers(0, 2, 200, np.uint8), np.zeros(6, np.uint8)])
        llr = 1.0 - 2.0 * coding.conv_encode(data)
        llr[5::40] *= -1
        np.testing.assert_array_equal(coding.viterbi(llr), data)

    def test_descramble_recovers_seed_from_service_field(self):
        clear = np.zeros(80, np.uint8)
        clear[20:60:3] = 1
        for seed in (1, 0x5D, 0x7F):
            with self.subTest(seed=seed):
                sent = clear ^ coding.scrambler_sequence(seed, 80)
                np.testing.assert_array_equal(coding.descramble(sent), clear)

    def test_fcs_accepts_good_frame(self):
        self.assertTrue(coding.fcs_ok(coding.append_fcs(b"mabur")))

    def test_fcs_rejects_changed_frame(self):
        frame = coding.append_fcs(b"mabur")
        self.assertFalse(coding.fcs_ok(b"x" + frame[1:]))


if __name__ == "__main__":
    unittest.main()
