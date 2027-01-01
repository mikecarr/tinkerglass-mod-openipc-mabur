"""native/loop.c and loopback.py: a packet through the goggles' own transmitter and back inside the radio, with the amplifiers off."""
import filecmp
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import numpy as np

import loopback
from tests import test_ldpc_stbc

ROOT = Path(__file__).parent.parent
NATIVE = ROOT / "native"
SOURCE = os.environ.get("FPVOS")
FRAMES = [test_ldpc_stbc.frame(size - 30)[:-4] for size in (65, 78, 79, 160)]


class Wave(unittest.TestCase):
    def test_resampling_there_and_back(self):
        n = np.arange(2000)
        x = np.exp(2j * np.pi * 0.43 * n) + 0.5 * np.exp(-2j * np.pi * 0.43 * n)
        there = loopback.resample(x, 20, 24)
        self.assertEqual(len(there), 2400)
        self.assertLess(np.abs(loopback.resample(there, 24, 20) - x).max(), 1e-9)


@unittest.skipUnless(SOURCE, "needs the fpvOS sources")
class Patch(unittest.TestCase):
    def test_it_changes_two_places(self):
        with tempfile.TemporaryDirectory() as d:
            for name in ("dsp", "include", "service"):
                shutil.copytree(Path(SOURCE) / name, Path(d) / name)
            subprocess.run(["patch", "-p1", "--fuzz=0", "-i", NATIVE / "fpvos.patch"], cwd=d, check=True, stdout=subprocess.DEVNULL)
            files = [str(p.relative_to(d)) for p in Path(d).rglob("*") if p.is_file()]
            _, changed, errors = filecmp.cmpfiles(SOURCE, d, files, shallow=False)
            self.assertEqual((sorted(changed), errors), (["dsp/m7/ap_fpvos.c", "include/fpvos_tx_sched.h"], []))


@unittest.skipUnless(SOURCE, "needs the fpvOS sources")
class Loop(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        d = tempfile.TemporaryDirectory()
        cls.addClassCleanup(d.cleanup)
        cls.folder = Path(d.name)
        subprocess.run([NATIVE / "build.sh", cls.folder / "loop", "looptest"], check=True)
        for name in ("fpvos_ap.bin", "fpvos_l1c_standalone.bin"):
            (cls.folder / name).write_bytes(bytes(1000))
        subprocess.run([NATIVE / "build.sh", cls.folder / "txtest", "txtest"], check=True)
        for rate in (20, 24):
            loopback.make(cls.folder / "txtest", FRAMES, rate, cls.folder / f"wave{rate}")

    def run_it(self, *arguments, **environment):
        log = self.folder / "log"
        log.write_text("")
        done = subprocess.run([self.folder / "loop", *arguments], cwd=self.folder, capture_output=True, text=True,
                              env={"FAKE_S2_LOG": str(log), **environment})
        return done.returncode, done.stdout + done.stderr, [line.split() for line in log.read_text().splitlines()]

    def test_packets_come_back_at_both_rates(self):
        code, text, calls = self.run_it("out", "wave20:20000:4", "wave24:24000:70")
        self.assertEqual(code, 0, text)
        for n in (1, 2):
            self.assertEqual(loopback.packets(loopback.capture(self.folder / f"out.{n}")), FRAMES)
        self.assertEqual([c[0] for c in calls], ["load", "tune", "loopback", "read"] + 2 * ["stage", "settings", "loopback", "read"] + ["end", "stock"])
        self.assertEqual(calls[1][1:], ["5805", "4"])

    def test_the_settings_for_three_doublings(self):
        calls = self.run_it("out", "wave20:20000:4")[2]
        one, ratio, filters = (int(x, 16) for x in next(c for c in calls if c[0] == "settings")[1:])
        self.assertEqual((one >> 28, one >> 24 & 15), (6, 3))
        self.assertAlmostEqual(247e6 * ratio / 2**29 / 2**3, 20e6, delta=1)
        self.assertEqual(filters >> 16 & 0xff, 0x1f)  # 1: a doubling left out. fpvOS: 4 doublings, 0x0f; the radio's test tone: 1 doubling, 0x7f

    def test_the_tone_comes_first(self):
        self.assertEqual(self.run_it("out", "wave20:20000:4")[0], 0)
        x = loopback.capture(self.folder / "out.0")
        self.assertEqual(np.argmax(np.abs(np.fft.fft(x))) / len(x) * loopback.RATE, 2)

    def test_djis_radio_comes_back_whatever_fails(self):
        for step in ("load", "tune", "stage", "settings", "loopback", "read", "end"):
            with self.subTest(step=step):
                code, _, calls = self.run_it("out", "wave20:20000:4", FAKE_S2_FAIL=step)
                self.assertEqual((code, calls[-1][0]), (1, "stock"))

    def test_a_radio_that_does_not_come_back_is_told(self):
        code, text, calls = self.run_it("out", "wave20:20000:4", FAKE_S2_FAIL="stock")
        self.assertEqual((code, [c[0] for c in calls[-2:]]), (1, ["stock", "stock"]))
        self.assertIn("restart the goggles", text)

    def test_it_ends_at_once_if_an_amplifier_is_on(self):
        code, text, calls = self.run_it("out", "wave20:20000:4", FAKE_S2_AMPLIFIER="1")
        self.assertEqual((code, [c[0] for c in calls]), (1, ["load", "tune", "loopback", "end", "stock"]))
        self.assertIn("amplifier", text)

    def test_wrong_requests_do_not_touch_the_radio(self):
        (self.folder / "short").write_bytes(bytes(4 * 1024))
        (self.folder / "long").write_bytes(bytes(4 * 26624))
        (self.folder / "loud").write_bytes(np.full(2 * 24576, 2048, np.int16).tobytes())
        for wave in ("none:20000:4", "short:20000:4", "long:24000:4", "loud:20000:4", "wave20:31000:4", "wave20:5000:4", "wave20:20000:71", "wave20", "wave20:20000:4x"):
            with self.subTest(wave=wave):
                code, _, calls = self.run_it("out", wave)
                self.assertEqual((code, calls), (2, []))

    def test_only_the_restore(self):
        code, _, calls = self.run_it("stock")
        self.assertEqual((code, [c[0] for c in calls]), (0, ["stock"]))

    def test_it_has_no_way_to_transmit(self):
        text = (NATIVE / "loop.c").read_text() + (NATIVE / "own.c").read_text()
        for name in ("splice", "tx_pwr", "duplex", "sched"):
            self.assertNotIn(name, text)
