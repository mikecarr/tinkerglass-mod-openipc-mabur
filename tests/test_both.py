"""native/both.c: receives with our own firmware and sends between the drone's pictures. Here with a stand-in for the radio; native/turns.c, which makes
the two work together, runs in fpvOS's simulator of the chip."""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

import numpy as np

import loopback
from ht import coding
from tests import ht_tx
from tests.test_ldpc_stbc import PATHS, frame
from tests.test_loop import NATIVE, SOURCE

DRONE = bytes.fromhex("57427505d600")
PICTURES, EVERY, LONG = 36, 560000, 5  # one each 25 ms, packets in each


@unittest.skipUnless(SOURCE, "needs the fpvOS sources")
class Both(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        d = tempfile.TemporaryDirectory()
        cls.addClassCleanup(d.cleanup)
        cls.folder = Path(d.name)
        subprocess.run([NATIVE / "build.sh", cls.folder / "both", "bothtest"], check=True)
        for name in ("fpvos_ap.bin", "fpvos_l1c_standalone.bin"):
            (cls.folder / name).write_bytes(bytes(1000))
        for name in ("a", "b"):
            (cls.folder / name).write_bytes(np.full(2 * 3072, 400, np.int16).tobytes())
        packets = []
        for n in range(LONG):
            f = bytearray(frame(1405, seed=n))
            f[10:16], f[22:24] = DRONE, (n << 4).to_bytes(2, "little")
            f = coding.append_fcs(bytes(f[:-4]))
            packets += [ht_tx.packet(f, use_ldpc=True, stbc=True), np.zeros((2, 400))]
        x = ht_tx.through_air(np.concatenate(packets, axis=1), PATHS, 25, cfo_hz=20e3)
        x = loopback.resample(np.concatenate([x, np.zeros(-len(x) % 50)]), 100, 112)
        cls.busy = len(x)
        x = x * np.exp(-2j * np.pi * 0.5e6 / 22.4e6 * np.arange(len(x))) * 3000 / np.abs(x).max()
        rng = np.random.default_rng(1)
        one = rng.normal(0, 8, (EVERY, 2))
        one[:len(x)] += np.stack([x.real, x.imag], 1)
        np.tile(one.round().astype(np.int16), (PICTURES + 10, 1)).tofile(cls.folder / "air")
        np.tile(one.round().astype(np.int16), (2 * PICTURES + 10, 1)).tofile(cls.folder / "long")

    def run_it(self, *arguments, program="both", **environment):
        log = self.folder / "log"
        log.write_text("")
        done = subprocess.run([self.folder / program, *arguments], cwd=self.folder, capture_output=True, text=True, timeout=50,
                              env={"FAKE_S2_LOG": str(log), "FAKE_TURNS": str(self.folder / "air"), **environment})
        return done.returncode, done.stdout + done.stderr, [line.split() for line in log.read_text().splitlines()]

    def test_only_receives_without_waves(self):
        code, said, log = self.run_it("1")
        self.assertEqual(code, 0, said)
        self.assertEqual([c[0] for c in log if c[0] != "gain"], ["load", "tune", "limit", "power", "turns", "stock"])
        self.assertIn(f"drone={LONG * 40} ", said)
        self.assertIn("0 packets sent", said)

    def test_sends_between_the_pictures(self):
        code, said, log = self.run_it("1", "a", "b")
        self.assertEqual(code, 0, said)
        sent = [int(c[1]) for c in log if c[0] == "send"]
        self.assertIn(len(sent), (4, 5), said)
        for at in sent:
            self.assertGreater(at % EVERY, self.busy)
            self.assertLess(at % EVERY + 4096, EVERY)
        self.assertGreaterEqual(min(np.diff(sent)), 22.4e6 / 5 - EVERY)
        self.assertEqual(log[-1][0], "stock")
        # what was received from just before each of them on
        places = [(int(a), int(b)) for a, b in re.findall(r"packet \d+ for sample (\d+), kept 13 ms from sample (\d+)", said)]
        self.assertEqual([a for a, _ in places], sent)
        kept = np.fromfile(self.folder / "out.1", np.uint8).reshape(len(sent), 26, 16 + 2 * 11200)[:, :, 16:].astype(np.int8).reshape(len(sent), -1)
        air = np.fromfile(self.folder / "air", np.int16)
        for (at, first), part in zip(places, kept):
            self.assertTrue(first < at - 11200 and at + 8 * 22400 < first + 26 * 11200)
            there = air[2 * first:2 * first + len(part)]
            self.assertGreater(np.corrcoef(part, there)[0, 1], 0.99)

    def test_waits_for_what_it_cannot_read(self):
        """The drone's packets arrive damaged at times, and it hears nothing while it sends those either."""
        loud = self.busy + 2000, self.busy + 2000 + 8 * 22400
        one = np.random.default_rng(7).normal(0, 8, (2 * EVERY, 2))
        one[:EVERY] = np.fromfile(self.folder / "air", np.int16).reshape(-1, 2)[:EVERY]
        one[loud[0]:loud[1]] += np.random.default_rng(8).normal(0, 700, (loud[1] - loud[0], 2))
        np.tile(one.round().astype(np.int16), (PICTURES // 2 + 5, 1)).tofile(self.folder / "damaged")
        code, said, log = self.run_it("1", "a", FAKE_TURNS=str(self.folder / "damaged"))
        self.assertEqual(code, 0, said)
        sent = [int(c[1]) % (2 * EVERY) for c in log if c[0] == "send"]
        self.assertGreaterEqual(len(sent), 4, said)
        for at in sent:
            self.assertTrue(loud[1] < at < 2 * EVERY - 4096, (at, loud))

    def test_its_own_packets_are_not_the_drones(self):
        """Ours have the same sender. Heard by ourselves they must not count as the drone's, nor upset the count of missing ones."""
        parts = []
        for number, start in ((7, b"video"), (1000, b"CR\x14\x01"), (8, b"video")):
            head = bytearray(24)
            head[0], head[10:16], head[22:24] = 0x40, DRONE, (number << 4).to_bytes(2, "little")
            parts += [ht_tx.packet(coding.append_fcs(bytes(head) + start + bytes(40)), use_ldpc=True, stbc=True), np.zeros((2, 400))]
        x = ht_tx.through_air(np.concatenate(parts, axis=1), PATHS, 25, cfo_hz=20e3)
        x = loopback.resample(np.concatenate([x, np.zeros(-len(x) % 50)]), 100, 112)
        x = x * np.exp(-2j * np.pi * 0.5e6 / 22.4e6 * np.arange(len(x))) * 1000 / np.abs(x).max()
        air = np.random.default_rng(6).normal(0, 8, (11200 * 2010, 2))
        air[11200 * 100:][:len(x)] += np.stack([x.real, x.imag], 1)
        air.round().astype(np.int16).tofile(self.folder / "own")
        code, said, _ = self.run_it("1", FAKE_TURNS=str(self.folder / "own"))
        self.assertEqual(code, 0, said)
        self.assertRegex(said, r"good=3 .*drone=2 own=1 missing=0 ")

    def test_tries_one_gain_after_the_other(self):
        code, said, log = self.run_it("1:20,30")
        self.assertEqual(code, 0, said)
        self.assertEqual([c[:2] for c in log if c[0] == "turns"], [["turns", "2"]])
        self.assertRegex(said, r" 1 s: .*searched \d+ % with \d+ % of a core, gain 30 \(changed 2 times\)")
        gains = [(int(c[1]), int(c[2])) for c in log if c[0] == "gain"]
        self.assertEqual([g for g, _ in gains], [20, 30])
        self.assertAlmostEqual(gains[1][1] - gains[0][1], 11.2e6, delta=11200)
        kept, air = np.fromfile(self.folder / "out.0", np.int16).reshape(2, -1), np.fromfile(self.folder / "air", np.int16)
        self.assertEqual(kept.shape[1], 2 * 32 * 11200)
        places = re.findall(r"kept 16 ms from sample (\d+) with gain (\d+)", said)
        self.assertEqual([g for _, g in places], ["20", "30"])
        for (at, _), part in zip(places, kept):
            np.testing.assert_array_equal(part, air[2 * int(at):2 * int(at) + len(part)])
            self.assertGreater(np.abs(part[:2 * 11200]).max(), 1500)  # begins with a packet
        self.assertRegex(said, r" 1 s: .*gain 30 .*, loudest [23]\d{3}, 0 lost")

    def test_the_receivers_own_constant_does_not_matter(self):
        """The radio adds one that changes slowly and with the gain: on the goggles up to half of the signal."""
        air = np.fromfile(self.folder / "air", np.int16).reshape(-1, 2) / 20
        rms = np.sqrt((air[:self.busy] ** 2).sum(1).mean())
        turn = 2 * np.pi * np.arange(len(air)) / len(air)
        air += 0.5 * rms * np.stack([np.cos(turn), np.sin(turn)], 1)
        air.round().astype(np.int16).tofile(self.folder / "constant")
        code, said, _ = self.run_it("1", FAKE_TURNS=str(self.folder / "constant"))
        self.assertEqual(code, 0, said)
        self.assertIn(f"drone={LONG * 40} ", said)

    def test_many_undecodable_packets_do_not_upset_the_others(self):
        """45 in a row, more than the decoders' queue has places, then good ones so short that several come at once."""
        parts = [np.zeros((2, 300))]
        for n in range(45):
            parts += [ht_tx.packet(frame(20), stbc=True, announce_mcs=27)[:, :1000], np.zeros((2, 300))]
        for n in range(12):
            f = bytearray(frame(60, seed=n))
            f[10:16], f[22:24] = DRONE, (n << 4).to_bytes(2, "little")
            parts += [ht_tx.packet(coding.append_fcs(bytes(f[:-4])), use_ldpc=True, stbc=True), np.zeros((2, 120))]
        x = ht_tx.through_air(np.concatenate(parts, axis=1), PATHS, 25, cfo_hz=20e3)
        x = loopback.resample(np.concatenate([x, np.zeros(-len(x) % 50)]), 100, 112)
        x = x * np.exp(-2j * np.pi * 0.5e6 / 22.4e6 * np.arange(len(x))) * 3000 / np.abs(x).max()
        every = -(-len(x) // 11200) * 11200
        one = np.random.default_rng(3).normal(0, 8, (every, 2))
        one[:len(x)] += np.stack([x.real, x.imag], 1)
        times = -(-22400000 // every)
        np.tile(one.round().astype(np.int16), (times + 1, 1)).tofile(self.folder / "others")
        code, said, _ = self.run_it("1", FAKE_TURNS=str(self.folder / "others"))
        self.assertEqual(code, 0, said)
        self.assertGreaterEqual(int(re.search(r"other=(\d+)", said)[1]), 40 * (times - 1), said)
        self.assertGreaterEqual(int(re.search(r"drone=(\d+)", said)[1]), 12 * (times - 1), said)

    def test_finds_its_gain_and_leaves_it(self):
        """The air is as loud as 3000 at the given gain."""
        for name, taken in (("far too loud", 36), ("right", 20), ("too quiet", 12)):
            with self.subTest(name):
                code, said, log = self.run_it("2", FAKE_TURNS_GAIN=str(taken), FAKE_TURNS=str(self.folder / "long"))
                self.assertEqual(code, 0, said)
                gains = [(int(c[1]), int(c[2])) for c in log if c[0] == "gain"]
                end = gains[-1][0] if gains else int(next(c for c in log if c[0] == "turns")[2])
                level = 3000 * 10 ** ((taken - end) / 10)
                self.assertTrue(350 < level < 1600, (level, gains))
                self.assertLess(len(gains), 8, gains)
                self.assertTrue(not gains or gains[-1][1] < 1.9 * 22.4e6, gains)
                if name == "right":
                    self.assertEqual(gains, [])

    def test_keeps_what_the_decoder_could_not_keep_up_with(self):
        program = self.folder / "rxtest"
        subprocess.run([NATIVE / "build.sh", program], check=True)
        (self.folder / "out.0").unlink(missing_ok=True)
        code, said, _ = self.run_it("1")
        self.assertFalse((self.folder / "out.0").exists(), said)
        subprocess.run([NATIVE / "build.sh", self.folder / "slow", "bothtest", "-DBEHIND=-1"], check=True)  # the computer's decoder is too fast for the real limit
        code, said, _ = self.run_it("1", program="slow")
        self.assertEqual(code, 0, said)
        self.assertRegex(said, r"the decoder fell behind at sample \d+: kept 200 ms")
        self.assertEqual((self.folder / "out.0").stat().st_size, 400 * (16 + 2 * 11200))
        again = subprocess.run([program, self.folder / "out.0"], check=True, capture_output=True, text=True).stdout
        self.assertGreater(int(re.search(r"(\d+) good", again)[1]), 25, again)

    def test_tells_what_the_drone_heard(self):
        """Once a second the drone sends how many of our packets it heard since the last time, and how strong."""
        status = bytearray(b"CR\x14\x04" + bytes(53))
        status[34:36], status[41:43], status[43:45], status[7] = bytes([64, 60]), (3).to_bytes(2, "little"), (2).to_bytes(2, "little"), 1
        head = bytearray(24)
        head[0], head[10:16] = 0x40, DRONE
        packet = ht_tx.packet(coding.append_fcs(bytes(head) + bytes(status) + b"\0\0"), use_ldpc=True, stbc=True)
        x = ht_tx.through_air(np.hstack([packet, np.zeros((2, 300))]), PATHS, 25, cfo_hz=20e3)
        x = loopback.resample(np.concatenate([x, np.zeros(-len(x) % 50)]), 100, 112)
        x = x * np.exp(-2j * np.pi * 0.5e6 / 22.4e6 * np.arange(len(x))) * 1000 / np.abs(x).max()
        one = np.random.default_rng(5).normal(0, 8, (EVERY * 20, 2))
        one[:len(x)] += np.stack([x.real, x.imag], 1)
        np.tile(one.round().astype(np.int16), (3, 1)).tofile(self.folder / "status")
        code, said, _ = self.run_it("1", FAKE_TURNS=str(self.folder / "status"))
        self.assertEqual(code, 0, said)
        self.assertIn("the drone heard 3 of ours (-46 and -50 dBm) and 2 of others", said)
        self.assertRegex(said, r"status 0 at sample \d+: the drone heard 3 of ours")
        self.assertRegex(said, r"the drone heard [36] in all")

    def test_sends_nothing_to_silence(self):
        (self.folder / "silence").write_bytes(np.random.default_rng(2).normal(0, 8, 2 * 11200 * 2001).astype(np.int16).tobytes())
        code, said, log = self.run_it("1", "a", FAKE_TURNS=str(self.folder / "silence"))
        self.assertEqual(code, 0, said)
        self.assertNotIn("send", [c[0] for c in log])

    def test_wrong_requests_do_not_touch_the_radio(self):
        for wrong in ([], ["0"], ["41"], ["x"], ["5:"], ["5:x"], ["5:41"], ["5:-1"], ["5:1,2,3,4,5,6,7,8,9"], ["1", "missing"], ["1", "a", "a", "a", "a", "a"]):
            with self.subTest(wrong=wrong):
                code, _, log = self.run_it(*wrong)
                self.assertEqual((code, log), (2, []))

    def test_gives_the_radio_back_whatever_fails(self):
        for what in ("load", "tune", "limit", "power"):
            with self.subTest(fails=what):
                code, said, log = self.run_it("1", "a", FAKE_S2_FAIL=what)
                self.assertEqual((code, log[-1][0]), (1, "stock"), said)
                self.assertNotIn("turns", [c[0] for c in log])
        code, _, log = self.run_it("1", "a", FAKE_S2_POWER="-6")
        self.assertEqual((code, "turns" in [c[0] for c in log]), (1, False))


IMAGE = os.environ.get("SIMULATOR_IMAGE")  # a container image with a C compiler and make, for Linux: fpvOS's simulator is made for that


@unittest.skipUnless(SOURCE and IMAGE, "needs the fpvOS sources and $SIMULATOR_IMAGE")
class Simulated(unittest.TestCase):
    def test_receives_without_a_gap_and_sends_on_time(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(["cp", "-R", *(Path(SOURCE) / n for n in ("dsp", "include", "gen", "service", "sim")), d], check=True)
            subprocess.run(["patch", "-s", "-p1", "--fuzz=0", "-i", NATIVE / "fpvos.patch"], cwd=d, check=True)
            ours = Path(d) / "ours"
            ours.mkdir()
            subprocess.run(["cp", *(NATIVE / f"{n}.{e}" for n in ("turns", "own", "power") for e in "ch"), Path(__file__).parent / "sim_turns.c", ours], check=True)
            pack = subprocess.run(["tar", "-C", d, "-cf", "-", "."], check=True, capture_output=True, env={**os.environ, "COPYFILE_DISABLE": "1"}).stdout
        done = subprocess.run(["docker", "run", "--rm", "-i", "--network", "none", "--cap-drop", "ALL", "--entrypoint", "sh", IMAGE, "-c", SIMULATE],
                              input=pack, capture_output=True, timeout=200)
        self.assertEqual(done.returncode, 0, (done.stdout + done.stderr).decode()[-3000:])
        self.assertIn(b"as it should be", done.stdout)


SIMULATE = """set -e
mkdir /tmp/w && cd /tmp/w && tar -xof - && cd sim
make -s -j4 CC=gcc hal cores usb $(for c in ap cp l1c; do echo build/m7/g3/${c}_fpvos_sim.o; done) \\
    $(for f in ar8030_dsp_rx ar8030_burst ar8030_rx_wide ar8030_ldpc ar8030_tx ar8030_osd open8030_mac open8030_dev s2_loader; do echo build/svc/$f.o; done)
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -DFPVOS_HOST_SIM -DFPVOS_SIM_USB -DFPVOS_BURST_LIB -I../include -I../gen -Ihal -Icores -Iusb -I../ours ../ours/*.c \\
    build/hal/*.o build/cores/*.o build/usb/*.o build/svc/*.o build/m7/g3/*.o -lm -lpthread -o /tmp/t
timeout 100 /tmp/t
"""
