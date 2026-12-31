"""native/video.cpp: the drone's packets to whole pictures, and native/gate.c: which of them may be shown."""
import os
import random
import re
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
DATA = ROOT / "tests" / "data"
CONFIG = Path(os.environ.get("MABUR_GROUND", "")) / "gs" / "bundle" / "maburgs.default.toml"
HEAD = struct.Struct("<IQH")  # bytes, microseconds, number


def read(path):
    raw, at, packets = path.read_bytes(), 0, []
    while at < len(raw):
        size, us, number = HEAD.unpack_from(raw, at)
        at += HEAD.size
        packets.append((us, number, raw[at:at + size]))
        at += size
    return packets


@unittest.skipUnless(os.environ.get("MABUR") and os.environ.get("MABUR_GROUND"), "needs the mabur sources")
class Video(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.program = Path(cls.dir.name) / "videotest"
        subprocess.run([ROOT / "native" / "build.sh", cls.program, "videotest", "-g", "-fsanitize=address,undefined"], check=True)

    def run_video(self, packets, *options):
        """The pictures as (us, number, bytes, key, whole), and the video."""
        source, out = Path(self.dir.name) / "in", Path(self.dir.name) / "out"
        source.write_bytes(b"".join(HEAD.pack(len(b), us, n) + b for us, n, b in packets))
        done = subprocess.run([self.program, "-c", CONFIG, *options, source, out], capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr[-2000:])
        lines = re.findall(r"^picture us=(\d+) number=(\d+) bytes=(\d+) key=(\d) whole=(\d)$", done.stdout, re.M)
        return [tuple(map(int, x)) for x in lines], out.read_bytes()

    def test_live_20s(self):
        pictures, video = self.run_video(read(DATA / "live20s.packets"))
        self.assertEqual(len(pictures), 300)
        self.assertTrue(all(p[4] for p in pictures))
        self.assertEqual(sum(p[3] for p in pictures), 0)
        self.assertEqual(max(p[2] for p in pictures), 8509)
        self.assertEqual(len(video), 1373321)

    def osds(self, packets):
        source = Path(self.dir.name) / "in"
        source.write_bytes(b"".join(HEAD.pack(len(b), us, n) + b for us, n, b in packets))
        done = subprocess.run([self.program, "-c", CONFIG, source, "/dev/null"], capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr[-2000:])
        return [(int(us), size, bytes.fromhex(x)) for us, size, x in re.findall(r"^osd us=(\d+) (\w+) (\w+)$", done.stdout, re.M)]

    def test_osd(self):
        osds = self.osds(read(DATA / "live20s.packets"))
        self.assertGreater(len(osds), 50)
        self.assertEqual({size for _, size, _ in osds}, {"50x18"})
        for text, row, col in ((b"BATT < FULL", 8, 21), (b"12.0\x06", 10, 2), (b"SEEKER", 14, 0), (b"00:00", 14, 44)):
            self.assertEqual(osds[-2][2].replace(b"\0", b" ").find(text), row * 50 + col, text)

    def test_osd_goes_when_none_comes(self):
        """The video goes on, but the numbers are old."""
        packets = read(DATA / "live20s.packets")
        start = packets[0][0]
        osds = self.osds([p for p in packets if p[0] < start + 5_000_000 or p[2][3] & 127 != 4])
        self.assertEqual(set(osds[-1][2]), {0})
        self.assertAlmostEqual((osds[-1][0] - osds[-2][0]) / 1e6, 5, delta=0.2)
        self.assertTrue(any(osds[-2][2]))

    def test_damaged_osd(self):
        r = random.Random(1)
        packets = [(us, n, b if b[3] & 127 != 4 else bytes(v ^ (r.random() < 0.002) * r.randrange(256) for v in b))
                   for us, n, b in read(DATA / "live20s.packets")]
        self.osds(packets)

    def test_keyframes(self):
        pictures, video = self.run_video(read(DATA / "keyframes.packets"))
        self.assertEqual(video, (ROOT / "results" / "first-video.h265").read_bytes())
        self.assertEqual(sum(p[3] for p in pictures), 3)

    def test_lost_packets(self):
        packets = read(DATA / "live20s.packets")
        pictures, _ = self.run_video(packets[:1000] + packets[1020:])
        self.assertEqual((len(pictures), all(p[4] for p in pictures)), (300, True))  # the drone's error correction
        pictures, _ = self.run_video(packets[:1000] + packets[1100:])
        gap = any((b[1] - a[1]) & 65535 != 1 for a, b in zip(pictures, pictures[1:]))
        self.assertTrue(gap or not all(p[4] for p in pictures))
        self.assertGreater(len(pictures), 270)

    def test_drone_restart(self):
        packets = read(DATA / "live20s.packets")
        again = packets[-1][0] + 5_000_000
        pictures, _ = self.run_video(packets + [(us + again, n, b) for us, n, b in packets])
        late = [p[0] for p in pictures if p[0] >= again]
        self.assertTrue(late)
        self.assertLess(late[0] - again, 1_000_000)
        self.assertGreater(len(late), 280)

    def test_garbage(self):
        rng = random.Random(1)
        self.run_video([(n * 1000, n & 4095, rng.randbytes(rng.randrange(1601))) for n in range(10000)])

    def test_only_what_can_be_shown(self):
        _, video = self.run_video(read(DATA / "keyframes.packets"), "-k")
        whole = (ROOT / "results" / "first-video.h265").read_bytes()
        self.assertTrue(video and whole.endswith(video))
        self.assertEqual(video[:5], bytes([0, 0, 0, 1, 32 << 1]))
        out = Path(self.dir.name) / "shown.h265"
        out.write_bytes(video)
        done = subprocess.run(["ffmpeg", "-v", "error", "-i", out, "-f", "null", "-"], capture_output=True, text=True)
        self.assertEqual((done.returncode, done.stderr), (0, ""))


class Gate(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.program = Path(cls.dir.name) / "gatetest"
        subprocess.run([ROOT / "native" / "build.sh", cls.program, "gatetest"], check=True)

    def passed(self, *pictures):
        """Which of the pictures "NUMBER[k][c]" (key, cut) pass."""
        out = subprocess.run([self.program, *pictures], check=True, capture_output=True, text=True).stdout.split()
        return "".join(out)

    def test_waits_for_a_key_picture(self):
        self.assertEqual(self.passed("5", "6", "7k", "8", "9"), "00111")

    def test_a_cut_picture_closes_it(self):
        self.assertEqual(self.passed("1k", "2c", "3", "4k", "5"), "10011")

    def test_a_missing_picture_closes_it(self):
        self.assertEqual(self.passed("1k", "2", "4", "5", "6k", "7"), "110011")

    def test_a_cut_key_picture_does_not_open_it(self):
        self.assertEqual(self.passed("1kc", "2", "3k"), "001")

    def test_a_key_picture_after_a_gap_passes(self):
        self.assertEqual(self.passed("1k", "9k", "10"), "111")

    def test_repeated_number(self):
        self.assertEqual(self.passed("1k", "2", "2", "3"), "1101")

    def test_numbers_wrap(self):
        self.assertEqual(self.passed("65534k", "65535", "0", "1"), "1111")

    def test_drone_restart(self):
        self.assertEqual(self.passed("5000k", "5001", "0", "1", "2k", "3"), "110011")


if __name__ == "__main__":
    unittest.main()
