"""The two-way link with the goggles' own radio: native/livevideo.c with native/link.cpp, link_own.cpp and radio.c. The radio is a stand-in (fake_s2.c) and
the drone is simulated on the air (fake_air.cpp): its packets come as samples, and ours are read from the samples for the transmitter."""
import os, re, shutil, subprocess, tempfile, time, unittest
from pathlib import Path

from tests.test_link import Link
from tests.test_livevideo import ROOT, LiveVideo, test_video


@unittest.skipUnless(os.environ.get("MABUR") and os.environ.get("MABUR_GROUND") and os.environ.get("FPVOS"), "needs the sources")
class OwnRadio(LiveVideo):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        link = Path(folder.name) / "link_own"
        checker = os.environ.get("SCREEN_CHECKER")
        build = subprocess.Popen([ROOT / "native" / "build.sh", link, "link_owntest", *(["-g", f"-fsanitize={checker}"] if checker else [])])
        super().setUpClass()
        if build.wait():
            raise RuntimeError("link_own does not build")
        shutil.copy(link, cls.built / "link_own")
        for name in ("fpvos_ap.bin", "fpvos_l1c_standalone.bin"):
            (cls.built / name).write_bytes(bytes(1000))
        cls.key_on = cls.whole[cls.whole.index(b"\0\0\0\1\x40"):]
        cls.key_on = cls.key_on[:cls.key_on.index(b"\0\0\0\1\x40", 5)]

    def setUp(self):
        super().setUp()
        clip = self.root / "clip.h265"
        clip.write_bytes(self.key_on)
        self.heard, self.calls, self.sd = self.root / "link.log", self.root / "s2.log", self.root / "OPENIPC"
        self.heard.write_text("")
        self.calls.write_text("")
        self.sd.mkdir()
        self.env |= {"LIVEVIDEO_SD": str(self.sd), "FAKE_PICTURES": str(clip), "FAKE_LINK_LOG": str(self.heard), "FAKE_S2_LOG": str(self.calls),
                     "LIVEVIDEO_FONTS": str(ROOT / "native" / "fonts")}

    def fly(self, *options, code=0, fake="rate=30", seconds=6, **env):
        p = self.begin("own", "-t", seconds, *options, FAKE_LINK=fake, **env)
        out, err = p.communicate(timeout=40)
        self.said = out + err
        self.assertEqual(p.returncode, code, self.said[-3000:])
        self.assertNotIn("Sanitizer", err)
        good = [l for l in out.splitlines() if l.startswith("good=")]
        got = {k: float(v) for k, v in re.findall(r"(\w+)=(-?[\d.]+)", good[-1])} if good else {}
        return got, self.heard.read_text().splitlines()

    def given_back(self):
        calls = [l.split()[0] for l in self.calls.read_text().splitlines()]
        return calls and calls[-1] == "stock"

    def test_both_ways(self):
        got, drone = self.fly()
        self.assertGreater(got["shown"], 60)
        self.assertEqual(got["errors"], 0)
        self.assertGreaterEqual(got["osd"], 2)
        self.assertTrue(self.shown().startswith(self.key_on[:1000])) # the drone sends it only if asked to
        self.assertIn("heard 2", drone)
        self.assertGreater(drone.count("heard 1"), 20)
        self.assertLess(drone.count("met"), 0.05 * drone.count("sent"))
        self.assertTrue(self.given_back())
        self.assertFalse(self.radio_log.exists())
        load = [float(x) for x in re.findall(r"\d\.\d\d", next(l for l in self.said.splitlines() if l.startswith("cores: receiving")))]
        self.assertGreater(load[3], 0)
        self.assertLess(sum(load[:5]), load[5] + 0.03)
        calls = self.calls.read_text()
        self.assertIn("tune 5805", calls)
        self.assertLess(calls.index("power"), calls.index("stock"))

    watch_bar = Link.watch_bar

    def test_tells_about_the_link_at_the_bottom_left(self):
        above, below = self.watch_bar("own", FAKE_LINK="rate=30")
        self.assertEqual(above[:2], ["\U000F05A9 161", "\U000F066A 0/20 LDPC"])
        self.assertRegex(above[2], r"^\U000F07AF \d+%$")
        self.assertRegex(above[-1], r"^\U000F005D \d+% -110$")
        self.assertRegex(below[2], r"^\U000F0230 (2\d|3[0-3])$")
        self.assertEqual((len(above), len(below)), (5, 5))

    def test_first_answer_lost(self):
        got, drone = self.fly(fake="rate=30 lose_ack=1")
        self.assertIn("lost an answer", drone)
        self.assertGreater(got["shown"], 60)

    def test_short_pauses(self):
        got, drone = self.fly(fake="rate=60")
        self.assertGreater(got["shown"], 120)
        self.assertGreater(drone.count("heard 1"), 20)
        self.assertLess(got["damaged"], 10)

    def test_changes_nothing_on_the_drone(self):
        _, drone = self.fly()
        self.assertLessEqual({l for l in drone if l.startswith("heard")}, {"heard 1", "heard 2", "heard 7"})
        self.assertLessEqual({l for l in drone if l.startswith("hop")}, {"hop 0", "hop 161"})

    def test_a_lost_picture_is_repaired_by_a_new_key_picture(self):
        got, drone = self.fly(fake="rate=30 lose=80")
        self.assertTrue([l for l in drone[drone.index("lost"):] if l.startswith("key")])
        self.assertEqual(got["errors"], 0)
        self.assertGreater(got["shown"], 60)

    def test_sends_nothing_if_the_radio_refuses_the_power(self):
        _, drone = self.fly(code=1, FAKE_S2_REJECT="1")
        self.assertNotIn("sent", drone)
        self.assertTrue(self.given_back())

    def test_the_radio_stops(self):
        _, drone = self.fly(code=1, fake="rate=30 stops=2")
        self.assertIn("the radio has stopped", self.said)
        self.assertTrue(self.given_back())

    def test_a_crash_gives_the_radio_back(self):
        p = self.begin("own", "-t", 20, FAKE_LINK="rate=30")
        end = time.time() + 15
        while "heard 1" not in self.heard.read_text() and time.time() < end:
            time.sleep(0.1)
        for line in subprocess.run(["ps", "-axo", "pid,command"], capture_output=True, text=True).stdout.splitlines():
            if str((self.built / "link_own").resolve()) + " -c" in line or str(self.built / "link_own") + " -c" in line:
                os.kill(int(line.split()[0]), 9) # the one this test started: the folder is its own
        out, err = p.communicate(timeout=20)
        self.assertEqual(p.returncode, 1, out + err)
        self.assertIn("restoring DJI's radio software", err)
        self.assertTrue(self.given_back())

    def test_ends_when_told_to(self):
        p = self.begin("own", "-t", 100, FAKE_LINK="rate=30")
        time.sleep(3)
        p.terminate()
        out, err = p.communicate(timeout=15)
        self.assertEqual(p.returncode, 0, out + err)
        self.assertTrue(self.given_back())

    def test_not_while_openofdm_runs(self):
        import fcntl
        with open(self.root / "open_ofdm" / "view.lock", "w") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            self.fly(code=1)
        self.assertEqual(self.calls.read_text(), "")

    def test_without_openofdm(self):
        (self.root / "open_ofdm").rmdir()
        got, _ = self.fly(seconds=3)
        self.assertGreater(got["shown"], 0)

    def test_one_channel_and_power_only(self):
        for option in (("-c", 64), ("-P", 10)):
            self.fly(*option, code=2)
        self.assertEqual(self.calls.read_text(), "")

    def test_settings_on_the_sd_card(self):
        (self.sd / "openipc.toml").write_text("channel = 64\npower = 20\nseconds = 2\n")
        p = self.begin("own", FAKE_LINK="rate=30")
        out, err = p.communicate(timeout=20)
        self.assertEqual(p.returncode, 0, out + err)
        self.assertIn("openipc.toml: 2 s; its channel and power are for the card", out)
        self.assertIn("tune 5805", self.calls.read_text())

    def test_no_speed_that_we_cannot_receive(self):
        text = test_video.CONFIG.read_text()
        (self.sd / "maburgs.toml").write_text(re.sub(r"(?m)^static_mcs( *)=[^#\n]*", r"static_mcs\1= 3 ", text, count=1))
        _, drone = self.fly(code=1)
        self.assertIn("MCS 0 or 1", self.said)
        self.assertNotIn("sent", drone)


# the inherited tests run in test_livevideo.py
for name in dir(LiveVideo):
    if name.startswith("test_") and name not in vars(OwnRadio):
        setattr(OwnRadio, name, None)
del LiveVideo


del Link # its tests are not for here
