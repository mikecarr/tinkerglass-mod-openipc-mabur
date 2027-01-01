"""native/send.c: a few packets on the air with the goggles' own transmitter, at its lowest power. Here with a stand-in for the radio."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

import numpy as np

import loopback
from ht import receiver
from tests.test_loop import FRAMES, NATIVE, SOURCE

LENGTH = """
#include <stdio.h>
#include "ar8030_tx.h"
#include "fpvos_tx_sched.h"
#include "own.h"
int main(void)
{
    uint32_t s[36];
    for (int n = 1024; n <= 25600; n += 1024)
        for (int k = 8000; k <= 30000; k += 2000) {
            own_settings(n, k * 1e3, s);
            printf("%u %u\\n", fpvos_txdfe_play_ticks(s[1], s[12]) + AR8030_S2_TXDFE_TAIL_TICKS, ar8030_s2_txdfe_burst_ticks_at(n, k * 1e3));
            ar8030_s2_build_txdfe_desc(S2_TX_BUF_BASE, n, 0, s);
            if (k < 15000 && !ar8030_s2_txdfe_rate(s, k * 1e3))
                printf("%u %u\\n", fpvos_txdfe_play_ticks(s[1], s[12]) + AR8030_S2_TXDFE_TAIL_TICKS, ar8030_s2_txdfe_burst_ticks_at(n, k * 1e3));
        }
}
"""


class Samples(unittest.TestCase):
    def test_what_is_heard_on_the_channel(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run([NATIVE / "build.sh", f"{d}/txtest", "txtest"], check=True)
            for frame in FRAMES:
                loopback.make_single(f"{d}/txtest", frame, f"{d}/wave")
                x = np.fromfile(f"{d}/wave", np.int16).reshape(-1, 2) @ [1, 1j]
                self.assertEqual(len(x) % 1024, 0)
                self.assertLess(np.abs(x[:200]).max(), 30)  # quiet while the amplifier comes on
                x = np.concatenate([x, np.zeros(-len(x) % 48)])
                x = x * np.exp(2j * np.pi * 0.5 / 24 * np.arange(len(x)))  # the radio is 500 kHz above the channel
                got = receiver.receive(np.concatenate([np.zeros(300), loopback.resample(x, 24, 20), np.zeros(300)]))
                self.assertEqual([(p.fcs_ok, p.psdu[:-4]) for p in got], [(True, frame)])
                self.assertLess(abs(got[0].cfo_hz), 2000)

    def test_what_the_card_heard(self):
        with tempfile.TemporaryDirectory() as d:
            file = Path(d) / "packets"
            file.write_bytes(b"".join(len(f[24:]).to_bytes(4, "little") + bytes(10) + f[24:] for f in (FRAMES[0], FRAMES[1], FRAMES[0])))
            self.assertEqual(loopback.heard(file, FRAMES[:3]), [2, 1, 0])


@unittest.skipUnless(SOURCE, "needs the fpvOS sources")
class Send(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        d = tempfile.TemporaryDirectory()
        cls.addClassCleanup(d.cleanup)
        cls.folder = Path(d.name)
        subprocess.run([NATIVE / "build.sh", cls.folder / "send", "sendtest"], check=True)
        for name in ("fpvos_ap.bin", "fpvos_l1c_standalone.bin"):
            (cls.folder / name).write_bytes(bytes(1000))
        for name in ("a", "b"):
            (cls.folder / name).write_bytes(np.full(2 * 3072, 400, np.int16).tobytes())

    def run_it(self, *arguments, **environment):
        log = self.folder / "log"
        log.write_text("")
        done = subprocess.run([self.folder / "send", *arguments], cwd=self.folder, capture_output=True, text=True,
                              env={"FAKE_S2_LOG": str(log), "SEND_PAUSE_MS": "1", **environment})
        return done.returncode, done.stdout + done.stderr, [line.split() for line in log.read_text().splitlines()]

    def test_sends_each_in_turns_at_the_lowest_power(self):
        code, text, calls = self.run_it("2", "a", "b")
        self.assertEqual(code, 0, text)
        self.assertEqual([c[0] for c in calls], ["load", "tune", "limit", "power"] + 4 * ["stage", "send"] + ["stock"])
        self.assertEqual(calls[1][1], "5805")
        self.assertEqual(calls[2][2], "-8")                           # never more than -4 dBm, in half dB
        self.assertEqual(calls[3][1:], ["5805000", "2", "0", "-8", "2"])  # front antenna, one amplifier, 20 MHz filter
        self.assertIn("4 packets sent", text)
        sent = next(c for c in calls if c[0] == "send")
        self.assertEqual((int(sent[4], 16) >> 24 & 15, int(sent[6], 16) >> 16 & 0xff), (3, 0x1f))
        self.assertAlmostEqual(247e6 * int(sent[5], 16) / 2**29 / 8, 24e6, delta=1)

    def test_a_check_sends_nothing(self):
        code, text, calls = self.run_it("0", "a")
        self.assertEqual((code, [c[0] for c in calls]), (0, ["load", "tune", "limit", "power", "stock"]), text)

    def test_djis_radio_comes_back_and_nothing_more_is_sent_whatever_fails(self):
        for step in ("load", "tune", "limit", "power", "stage", "send"):
            with self.subTest(step=step):
                code, _, calls = self.run_it("3", "a", FAKE_S2_FAIL=step)
                self.assertEqual((code, [c[0] for c in calls[-2:]]), (1, [step, "stock"]))

    def test_sends_nothing_if_the_radio_refuses_or_would_use_more_power(self):
        for extra in ({"FAKE_S2_REJECT": "1"}, {"FAKE_S2_POWER": "-7"}, {"FAKE_S2_POWER": "24"}):
            with self.subTest(extra=extra):
                code, _, calls = self.run_it("3", "a", **extra)
                self.assertEqual((code, [c[0] for c in calls[-2:]]), (1, ["power", "stock"]))

    def test_wrong_requests_do_not_touch_the_radio(self):
        (self.folder / "long").write_bytes(bytes(4 * 5120))
        (self.folder / "odd").write_bytes(bytes(4 * 1000))
        (self.folder / "loud").write_bytes(np.full(2 * 1024, 2048, np.int16).tobytes())
        for arguments in ((), ("3",), ("11", "a"), ("-1", "a"), ("x", "a"), ("1", "none"), ("1", "long"), ("1", "odd"), ("1", "loud"), ("10", "a", "b", "a", "b")):
            with self.subTest(arguments=arguments):
                code, _, calls = self.run_it(*arguments)
                self.assertEqual((code, calls), (2, []))

    def test_the_radio_knows_how_long_a_packet_takes(self):
        fpvos = self.folder / "fpvos"
        (fpvos / "include").mkdir(parents=True)
        for f in (Path(SOURCE) / "include").iterdir():
            (fpvos / "include" / f.name).write_bytes(f.read_bytes())
        (fpvos / "dsp/m7").mkdir(parents=True)
        (fpvos / "dsp/m7/ap_fpvos.c").write_bytes((Path(SOURCE) / "dsp/m7/ap_fpvos.c").read_bytes())
        subprocess.run(["patch", "-p1", "--fuzz=0", "-i", NATIVE / "fpvos.patch"], cwd=fpvos, check=True, stdout=subprocess.DEVNULL)
        (self.folder / "length.c").write_text(LENGTH)
        service = [f"{SOURCE}/service/{n}.c" for n in "ar8030_tx ar8030_dsp_rx ar8030_ldpc ar8030_osd open8030_mac open8030_dev s2_loader".split()]
        subprocess.run(["cc", "-std=gnu11", f"-I{fpvos}/include", f"-I{SOURCE}/gen", f"-I{NATIVE}", "-o", self.folder / "length",
                        self.folder / "length.c", NATIVE / "own.c", *service, "-lm"], check=True)
        out = subprocess.run([self.folder / "length"], check=True, capture_output=True, text=True).stdout.split()
        pairs = np.array(out, int).reshape(-1, 2)
        self.assertEqual(len(pairs), 25 * (12 + 4))
        self.assertLessEqual(np.abs(pairs[:, 0] - pairs[:, 1]).max(), 64)  # half a microsecond
