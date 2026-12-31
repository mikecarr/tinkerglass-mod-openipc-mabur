"""The two-way link: native/livevideo.c with native/link.cpp, which gets a made-up card with a simulated drone (fake_link.cpp)."""
import os, re, shutil, subprocess, tempfile, time, unittest
from pathlib import Path

from tests.test_livevideo import ROOT, LiveVideo, test_video

VIDEO = ROOT / "results" / "first-video.h265"


@unittest.skipUnless(os.environ.get("MABUR") and os.environ.get("MABUR_GROUND") and os.environ.get("DEVOURER"), "needs the sources")
class Link(LiveVideo):
    @classmethod
    def setUpClass(cls):
        checker = os.environ.get("SCREEN_CHECKER")
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        link = Path(folder.name) / "link"
        build = subprocess.Popen([ROOT / "native" / "build.sh", link, "linktest", *(["-g", f"-fsanitize={checker}"] if checker else [])])
        super().setUpClass() # builds the rest meanwhile
        if build.wait():
            raise RuntimeError("link does not build")
        shutil.copy(link, cls.built / "link")
        cls.key_on = cls.whole[cls.whole.index(b"\0\0\0\1\x40"):]
        cls.key_on = cls.key_on[:cls.key_on.index(b"\0\0\0\1\x40", 5)] # one key picture only: the drone sends no other unasked

    def setUp(self):
        super().setUp()
        clip = self.root / "clip.h265"
        clip.write_bytes(self.key_on)
        self.heard = self.root / "link.log"
        self.heard.write_text("")
        self.sd = self.root / "OPENIPC"
        self.sd.mkdir()
        self.env["LIVEVIDEO_SD"] = str(self.sd)
        self.env |= {"FAKE_PICTURES": str(clip), "FAKE_LINK_LOG": str(self.heard), "LIVEVIDEO_FONTS": str(ROOT / "native" / "fonts")}

    def fly(self, *options, code=0, fake="", seconds=4):
        got = self.finish(self.begin("card", "-t", seconds, *options, FAKE_LINK=fake), code)
        return got, self.heard.read_text().splitlines()

    def test_both_ways(self):
        got, drone = self.fly("-c", 112)
        self.assertGreater(got["shown"], 60)
        self.assertEqual(got["errors"], 0)
        self.assertGreaterEqual(got["osd"], 2) # one a second
        self.assertTrue(self.shown().startswith(self.key_on[:1000]))
        self.assertEqual(drone[:2], ["open 112", "power 10"]) # before the first message
        self.assertEqual(drone[-1], "closed")
        self.assertIn("heard 2", drone)
        self.assertGreater(drone.count("heard 1"), 30)
        self.assertFalse(self.radio_log.exists()) # the goggles' own radio stays DJI's

    def test_changes_nothing_on_the_drone(self):
        _, drone = self.fly()
        kinds = {l for l in drone if l.startswith("heard")}
        self.assertEqual(kinds - {"heard 7"}, {"heard 1", "heard 2"}) # feedback, search, repeats: no settings (8)
        self.assertLessEqual({l for l in drone if l.startswith("hop")}, {"hop 0", "hop 64"})
        self.assertFalse([l for l in drone if l.startswith("tuned") and l != "tuned 64"])

    def test_a_lost_picture_is_repaired_by_a_new_key_picture(self):
        got, drone = self.fly(fake="lose=80", seconds=5)
        after = drone[drone.index("lost"):]
        self.assertTrue([l for l in after if l.startswith("key")])
        self.assertEqual(got["errors"], 0)
        self.assertGreater(got["damaged"], 0)
        self.assertGreater(got["shown"], 100)

    def test_a_lost_extra_picture_needs_none(self):
        got, drone = self.fly(fake="lose_extra=80", seconds=5)
        after = drone[drone.index("lost an extra"):]
        self.assertFalse([l for l in after if l.startswith("key")])
        self.assertGreater(got["damaged"], 0)
        self.assertGreater(got["pictures"], 130) # so there was time to ask for one

    def test_an_osd_that_hangs_does_not_hold_up_the_video(self):
        self.env["LIVEVIDEO_OSD_WAITS"] = "30"
        got, drone = self.fly()
        self.assertGreater(got["shown"], 60)
        self.assertEqual(got["errors"], 0)

    def test_says_what_took_long_and_the_load(self):
        got, drone = self.fly()
        self.assertGreater(got["cores"], 0)
        for what in ("osd_ms", "decoder_ms", "pause_ms"):
            self.assertGreater(got[what], 0)
        self.assertLess(got["pause_ms"], 1500)

    def test_a_drone_that_does_not_answer(self):
        got, drone = self.fly(fake="deaf=1", seconds=2)
        self.assertEqual(got["shown"], 0)
        self.assertNotIn("heard 1", drone)

    def test_sends_nothing_if_the_power_cannot_be_set(self):
        out, drone = self.fly("-P", 4, code=1, fake="weak=1")
        self.assertIn("power", out)
        self.assertEqual(drone, ["open 64", "power 4", "closed"])

    def test_waits_for_the_card(self):
        got, drone = self.fly(fake="after=5")
        self.assertGreater(got["shown"], 30)

    def test_no_card(self):
        t = time.time()
        out, drone = self.fly("-W", 1, code=1, fake="after=1000")
        self.assertIn("no card", out)
        self.assertEqual(drone, [])
        self.assertLess(time.time() - t, 8)

    def test_card_pulled_and_back(self):
        got, drone = self.fly(fake="gone=120", seconds=7)
        self.assertEqual([l for l in drone if re.match("open|power|closed", l)], ["open 64", "power 10", "closed", "open 64", "power 10", "closed"])
        self.assertEqual(got["errors"], 0)

    def test_too_much_power(self):
        for power in ("64", "-1", "x"):
            self.assertEqual(self.begin("card", "-P", power).wait(5), 2)

    # ---- the files on the SD card ----

    def with_card(self, *options, code=0, **env):
        self.heard.write_text("")
        out, err = (p := self.begin("card", *options, **env)).communicate(timeout=25)
        self.assertEqual(p.returncode, code, out + err)
        return out + err, self.heard.read_text().splitlines()

    def test_sd_channel_power_and_time(self):
        (self.sd / "openipc.toml").write_text("# ours\r\nchannel = 112   # the drone's\r\n\r\npower=4\r\nseconds = 2\r\n")
        t = time.time()
        out, drone = self.with_card()
        self.assertEqual(drone[:2], ["open 112", "power 4"])
        self.assertLess(time.time() - t, 8) # not the normal 20
        self.assertIn("channel 112, power 4, 2 s", out)
        _, drone = self.with_card("-t", 1, "-c", 144, "-P", 7) # what is asked for goes first
        self.assertEqual(drone[:2], ["open 144", "power 7"])

    def test_sd_example(self):
        shutil.copy(ROOT / "sdcard" / "openipc.toml", self.sd)
        out, _ = self.with_card("-t", 1, "-W", 1)
        self.assertIn("openipc.toml: channel 64, power 10, 1 s", out)

    def test_sd_mistake_gives_the_normal_settings(self):
        for text in ("channel = 112\npower = 64", "channel = 112\npower = 4x", "channel = 65", "chanel = 112", "channel = 112\nseconds = 121", "channel 112", "channel ="):
            (self.sd / "openipc.toml").write_text(text)
            out, drone = self.with_card("-t", 1)
            self.assertEqual(drone[:2], ["open 64", "power 10"], text)
            self.assertIn(f"openipc.toml, line {text.count(chr(10)) + 1}", out)

    def mabur_settings(self, *changes):
        text = test_video.CONFIG.read_text()
        for name, value in changes:
            text, n = re.subn(rf"(?m)^{name}( *)=[^#\n]*", rf"{name}\1= {value} ", text, count=1)
            self.assertEqual(n, 1, name)
        (self.sd / "maburgs.toml").write_text(text)

    def test_sd_mabur_settings(self):
        _, normal = self.with_card("-t", 2)
        self.mabur_settings(("feedback_ms", 200))
        out, drone = self.with_card("-t", 2)
        self.assertIn("mabur's settings: from the SD card", out)
        self.assertLess(drone.count("heard 1"), 0.6 * normal.count("heard 1"))

    def test_sd_mistake_in_mabur_settings(self):
        self.mabur_settings(("feedback_ms", '"often"'))
        out, drone = self.with_card("-t", 1)
        self.assertIn("feedback_ms", out) # what is wrong
        self.assertIn("the normal ones", out)
        self.assertIn("heard 1", drone)

    def test_sd_no_40_mhz(self):
        self.mabur_settings(("static_mcs", 0), ("static_bw", 40)) # this would tell the drone to send what our card is not set to receive
        out, drone = self.with_card("-t", 1)
        self.assertIn("40 MHz", out)
        self.assertIn("the normal ones", out)

    KEY = "00112233445566778899aabbccddeeff"

    def test_sd_key(self):
        (self.sd / "mabur.key").write_text(f"# my drone\r\n{self.KEY}\r\n")
        out, drone = self.with_card("-t", 1, FAKE_KEY=self.KEY)
        self.assertIn("heard 1", drone)
        self.assertIn("pairing key: from the SD card", out)
        self.assertNotIn(self.KEY, out)

    def test_wrong_key(self):
        out, drone = self.with_card("-t", 3, FAKE_KEY=self.KEY)
        self.assertIn("pairing key: mabur's own", out)
        self.assertIn("WRONG KEY", out)
        self.assertNotIn("heard 1", drone)

    def test_sd_broken_key_never_means_the_known_one(self):
        for text in (self.KEY[1:], "", self.KEY + "\n" + self.KEY):
            (self.sd / "mabur.key").write_text(text)
            out, drone = self.with_card("-t", 1, code=1)
            self.assertIn("mabur.key", out)
            self.assertEqual(drone, [])
            self.assertNotIn(self.KEY[1:], out)

    def test_sd_key_in_broken_mabur_settings(self):
        self.mabur_settings(("feedback_ms", '"often"'), ("key_file", f'"/etc/mabur.key"\nkey = "{self.KEY}"'))
        out, drone = self.with_card("-t", 1, code=1)
        self.assertEqual(drone, [])
        self.assertNotIn(self.KEY, out)
        (self.sd / "mabur.key").write_text(self.KEY) # this one counts, whatever the other file says
        _, drone = self.with_card("-t", 1, FAKE_KEY=self.KEY)
        self.assertIn("heard 1", drone)


# only this file's tests here, not those of the class it builds on
for name in [n for n in dir(LiveVideo) if n.startswith("test_") and n not in vars(Link)]:
    setattr(Link, name, None)
del LiveVideo

if __name__ == "__main__":
    unittest.main()
