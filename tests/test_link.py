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


# only this file's tests here, not those of the class it builds on
for name in [n for n in dir(LiveVideo) if n.startswith("test_") and n not in vars(Link)]:
    setattr(Link, name, None)
del LiveVideo

if __name__ == "__main__":
    unittest.main()
