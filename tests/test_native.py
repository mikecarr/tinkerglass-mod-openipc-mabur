"""The C decoder in native/ must give the same packets as the Python one."""
import re
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

import numpy as np

import loopback
from ht import iqp, receiver
from tests import ht_tx, test_live
from tests.test_iqp import write
from tests.test_ldpc_stbc import LATER, PATHS, frame, header_then_packet
from tests.test_receiver import load

NATIVE = Path(__file__).parent.parent / "native"
RECORD = struct.Struct("<QfHBBBBxx")  # start, cfo, length, mcs, ldpc, stbc, status


class Native(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.program = Path(cls.dir.name) / "rxtest"
        subprocess.run([NATIVE / "build.sh", cls.program], check=True)

    def run_c(self, path, *options):
        out = Path(self.dir.name) / "out.bin"
        subprocess.run([self.program, path, "-o", out, *options], check=True, stdout=subprocess.DEVNULL)
        raw, at, packets = out.read_bytes(), 0, []
        while at < len(raw):
            start, cfo, length, mcs, ldpc, stbc, status = RECORD.unpack_from(raw, at)
            at += RECORD.size
            size = length if status < 2 else 0
            packets.append((start, cfo, mcs, bool(ldpc), stbc, length, status == 0, raw[at:at + size]))
            at += size
        return packets

    def decode(self, x):
        """Decode 20 MS/s samples."""
        path = Path(self.dir.name) / "in.c64"
        np.asarray(x, np.complex64).tofile(path)
        return self.run_c(path, "-r")

    def assert_same(self, got, want):
        self.assertEqual([g[2:] for g in got],
                         [(p.mcs, p.ldpc, p.stbc, p.length, p.fcs_ok, p.psdu) for p in want])
        for g, p in zip(got, want):
            self.assertLessEqual(abs(g[0] - p.start), 2)
            self.assertLess(abs(g[1] - p.cfo_hz), 1000)

    def test_real_recordings(self):
        for name in ("openofdm_mcs0.dat", "openofdm_mcs1.dat"):
            with self.subTest(name=name):
                x = load(name)
                want = receiver.receive(x)
                self.assertTrue(want)
                self.assert_same(self.decode(x), want)

    def test_every_supported_mode(self):
        for mcs in (0, 1):
            for use_ldpc in (False, True):
                for stbc in (False, True):
                    for size in (20, 90, 400, 1405):
                        with self.subTest(mcs=mcs, ldpc=use_ldpc, stbc=stbc, size=size):
                            sent = ht_tx.packet(frame(size), mcs=mcs, use_ldpc=use_ldpc, stbc=stbc)
                            x = ht_tx.through_air(sent, PATHS, 15, cfo_hz=40e3)
                            want = receiver.receive(x)
                            self.assertTrue(want[0].fcs_ok)
                            self.assert_same(self.decode(x), want)

    def test_follows_paths_that_change_within_a_packet(self):
        for mcs in (0, 1):
            for seed in range(3):
                with self.subTest(mcs=mcs, seed=seed):
                    sent = ht_tx.packet(frame(1405, seed), mcs=mcs, use_ldpc=True, stbc=True)
                    x = ht_tx.through_air(sent, PATHS, 20, 30e3, seed, later=LATER)
                    self.assertEqual([p[-2:] for p in self.decode(x)], [(True, frame(1405, seed))])

    def test_every_packet_of_a_burst(self):
        for gap in (120, 200, 320, 440):
            with self.subTest(gap=gap):
                psdus = [frame(200, seed=n) for n in range(5)]
                quiet = np.zeros((2, gap))
                burst = np.concatenate([np.hstack([ht_tx.packet(f, use_ldpc=True, stbc=True), quiet]) for f in psdus], axis=1)
                x = ht_tx.through_air(burst, PATHS, 25, cfo_hz=-35e3, pad=3000)
                x += 0.1 * np.sqrt(np.mean(np.abs(x) ** 2))
                self.assertEqual([p[-1] for p in self.decode(x) if p[-2]], psdus)

    def test_headers_that_must_not_hide_packets(self):
        for header in (dict(announce_mcs=27), dict(reserved=0), dict(announce_mcs=123)):
            with self.subTest(**header):
                x = header_then_packet(**header)
                self.assert_same(self.decode(x), receiver.receive(x))
                self.assertEqual(self.decode(x)[-1][-1], frame(200))

    def test_weak_signals_get_through_about_as_often(self):
        python = native = 0
        for seed in range(16):
            psdu = frame(400, seed)
            x = ht_tx.through_air(ht_tx.packet(psdu, use_ldpc=True, stbc=True), PATHS, 3, seed=seed)
            python += any(p.fcs_ok for p in receiver.receive(x))
            native += any(p[-2] for p in self.decode(x))
        self.assertGreater(python, 8)
        self.assertGreaterEqual(native, python - 2)

    def test_noise_and_a_steady_tone_give_no_packets(self):
        rng = np.random.default_rng(4)
        noise = rng.normal(size=50000) + 1j * rng.normal(size=50000)
        self.assertEqual(self.decode(noise), [])
        self.assertEqual(self.decode(noise + 5 * np.exp(0.7j * np.arange(50000))), [])

    def test_the_rate_of_our_own_firmware(self):
        for snr in (25, 8):
            with self.subTest(snr=snr):
                psdus = [frame(1405, seed=n) for n in range(4)]
                sent = np.concatenate([np.hstack([ht_tx.packet(f, use_ldpc=True, stbc=True), np.zeros((2, 250))]) for f in psdus], axis=1)
                x = ht_tx.through_air(sent, PATHS, snr, cfo_hz=30e3)
                x = loopback.resample(np.concatenate([x, np.zeros(-len(x) % 50)]), 100, 112)
                x = x * np.exp(-2j * np.pi * 0.5e6 / 22.4e6 * np.arange(len(x))) * 60 / np.abs(x).max()
                path = Path(self.dir.name) / "own.iqp"
                with open(path, "wb") as f:
                    for n, at in enumerate(range(0, len(x), 11200)):
                        part = x[at:at + 11200]
                        f.write(struct.pack("<IHBBHHI", 0x31505149, n, 13, 0, len(part), 60, 0))
                        f.write(np.round(np.stack([part.real, part.imag], 1)).astype(np.int8).tobytes())
                self.assertEqual([p[-1] for p in self.run_c(path) if p[-2]], psdus)

    def test_looks_once_at_each_foreign_packet(self):
        """Other Wi-Fi nearby: short packets of the old kind, which begin as ours do. 29 of 30 looks went to them on the goggles."""
        foreign = ht_tx.packet(frame(20))[:, :400]  # without the header that only 802.11n has
        x = ht_tx.through_air(np.tile(np.hstack([foreign, np.zeros((1, 1600))]), 50), PATHS[:1], 20, 30e3)
        path = Path(self.dir.name) / "foreign.c64"
        x.astype(np.complex64).tofile(path)
        said = subprocess.run([self.program, path, "-r"], check=True, capture_output=True, text=True).stdout
        self.assertIn(int(re.search(r"(\d+) looks", said)[1]), range(50, 66), said)

    def test_a_weak_foreign_packet_hides_no_louder_one(self):
        ours = ht_tx.packet(frame(400), use_ldpc=True, stbc=True)
        for later in range(0, 480, 20):
            with self.subTest(later=later):
                both = np.zeros((2, 4000 + ours.shape[1]), complex)
                both[:, later:later + ours.shape[1]] = ours
                both[0, :400] += 0.1 * ht_tx.packet(frame(20))[0, :400]
                self.assertEqual([p[-1] for p in self.decode(ht_tx.through_air(both, PATHS, 25)) if p[-2]], [frame(400)])

    def test_rests_while_it_is_quiet(self):
        """The radio's noise is hardly a step of the 8 bits. Its average moves a little, and with that how many of the samples are -1, not 0."""
        rng = np.random.default_rng(7)
        for name, scale in (("one scale", lambda n: 4), ("finer now and then", lambda n: 3 if n % 150 < 10 else 4)):
            with self.subTest(name):
                blocks = []
                for n in range(1200):
                    noise = rng.normal(5.6 * np.sin(n / 9), 6.4, (11200, 2)) / 2 ** scale(n)
                    blocks.append(struct.pack("<IHBBHHI", 0x31505149, n, 13, scale(n), 11200, 1, 0) + np.floor(noise).astype(np.int8).tobytes())
                path = Path(self.dir.name) / "quiet.iqp"
                path.write_bytes(b"".join(blocks))
                said = subprocess.run([self.program, path], check=True, capture_output=True, text=True).stdout
                self.assertLess(int(re.search(r"searched (\d+) %", said)[1]), 10, said)

    def recording(self, **options):
        psdus = [frame(1405, seed=n) for n in range(4)]
        sent = np.concatenate([np.hstack([ht_tx.packet(f, use_ldpc=True, stbc=True), np.zeros((2, 250))]) for f in psdus], axis=1)
        x = ht_tx.through_air(sent, PATHS, 20, cfo_hz=30e3)
        x = np.concatenate([x, np.zeros(-len(x) % 125)])
        spectrum, n = np.fft.fft(x), len(x)
        wide = np.zeros(n // 125 * 192, complex)
        wide[:n // 2], wide[-(n - n // 2):] = spectrum[:n // 2], spectrum[n // 2:]
        up = np.fft.ifft(wide) * np.exp(-2j * np.pi * 0.5e6 / iqp.RATE * np.arange(len(wide)))
        path = Path(self.dir.name) / "IQ_0001.iqp"
        write(path, up, **options)
        want = receiver.receive(iqp.to_20msps(iqp.read(path), -0.5e6))
        self.assertEqual([p.psdu for p in want], psdus)
        self.assert_same(self.run_c(path), want)

    def test_recording_from_the_goggles(self):
        self.recording()

    def test_six_bit_samples_at_27_msps(self):
        psdus = [test_live.video(n) for n in range(5)]
        for shifts in ("same", "changing"):
            with self.subTest(shifts=shifts):
                data = test_live.frames(test_live.on_air(psdus), size=2000)
                if shifts == "changing":
                    x = test_live.on_air(psdus)
                    data = [f[:7] + bytes([2 + n % 2]) + f[8:16] + test_live.six_bit(x[n * 2000:n * 2000 + 2000], 2 + n % 2)
                            for n, f in enumerate(data[:len(x) // 2000])]
                path = Path(self.dir.name) / "six.iqp"
                path.write_bytes(b"".join(data))
                self.assertEqual([p[-1] for p in self.run_c(path)], psdus)

    def test_recording_whose_scale_changes_within_packets(self):
        self.recording(shifts=[2, 5], size=1001)

    def test_skips_silence_but_no_packets(self):
        """Longer than the time it takes to learn the noise level; every other packet is 20 dB weaker."""
        psdus = [frame(300, seed=n) for n in range(6)]
        rng = np.random.default_rng(5)
        parts = []
        for n, f in enumerate(psdus):
            clean = ht_tx.through_air(ht_tx.packet(f, use_ldpc=True, stbc=True), PATHS, 60, cfo_hz=-480e3, seed=n)
            parts += [clean * (0.1 if n % 2 else 1), np.zeros(60000)]
        x = np.concatenate([np.zeros(120000)] + parts)
        x += 0.02 * (rng.normal(size=len(x)) + 1j * rng.normal(size=len(x)))
        x = x[:len(x) // 125 * 125]
        spectrum, n = np.fft.fft(x), len(x)
        wide = np.zeros(n // 125 * 192, complex)
        wide[:n // 2], wide[-(n - n // 2):] = spectrum[:n // 2], spectrum[n // 2:]
        path = Path(self.dir.name) / "IQ_0002.iqp"
        write(path, np.fft.ifft(wide), shift=2)
        self.assertEqual([p[-1] for p in self.run_c(path)], psdus)


if __name__ == "__main__":
    unittest.main()
