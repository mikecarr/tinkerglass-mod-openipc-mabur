"""The two-way link: native/livevideo.c with native/link.cpp, which gets a made-up card with a simulated drone (fake_link.cpp)."""
import os, re, shutil, signal, subprocess, tempfile, time, unittest
from pathlib import Path

from tests.test_osd import read_bar, small_font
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

    def watch_bar(self, *args, seconds=6, **env):
        """What the lines about the link say at the end of a run, as soon as they know everything"""
        fonts, font, says = self.root / "fonts", small_font(), None
        if not fonts.exists():
            shutil.copytree(ROOT / "native" / "fonts", fonts)
            (fonts / "stats.gfont").write_bytes(font)
        p = self.begin(*args, "-t", seconds, LIVEVIDEO_FONTS=str(fonts), **env)
        until = time.time() + 30
        while p.poll() is None and time.time() < until:
            new = read_bar(self.root / "display" / "overlay", font)
            says = new or says
            time.sleep(.1)
        p.communicate(timeout=20)
        return says

    def test_tells_about_the_link_at_the_bottom_left(self):
        above, below = self.watch_bar("card")
        self.assertEqual(above[:2], ["\U000F05A9 64", "\U000F066A 0/20"])
        self.assertIn("\U000F04A2 -50/-50", above)
        self.assertIn("\U000F147D 40/40", above)
        self.assertRegex(above[-1], r"^\U000F005D \d+% -110$")
        self.assertRegex(below[0], r"^\U000F04C5 \d+\.\d$")
        self.assertEqual(below[1], "\U000F0A24 1080p")
        self.assertRegex(below[2], r"^\U000F0230 [3-6]\d$")
        self.assertRegex(below[-1], r"^\U000F033A 0\.0/(0\.0|--)$")
        self.assertIsNone(self.watch_bar("card", seconds=3, LIVEVIDEO_STATS="0"))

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

    def test_sd_no_time_limit_is_only_for_the_menu(self):
        (self.sd / "openipc.toml").write_text("channel = 112\nseconds = 0\n")
        out, drone = self.with_card("-t", 1)
        self.assertEqual(drone[0], "open 112")
        p = self.begin("card")
        time.sleep(3)
        p.terminate()
        self.assertIn("power 10, 120 s", p.communicate(timeout=10)[0])

    def test_the_drones_clock_starts_again(self):
        self.env["FAKE_PTS"] = "1"
        got, _ = self.fly(fake=f"clock={2**32 - 2_000_000}", seconds=5) # after 71 minutes
        self.assertEqual(got["errors"], 0)
        times = [int(l.split()[1]) for l in self.log() if l.startswith("pts ")]
        self.assertGreater(len(times), 100)
        self.assertEqual(times, sorted(times))

    def test_sd_example(self):
        shutil.copy(ROOT / "sdcard" / "openipc.toml", self.sd)
        out, _ = self.with_card("-t", 1, "-W", 1)
        self.assertIn("openipc.toml: channel 64, power 10, 1 s", out)

    def test_sd_mistake_gives_the_normal_settings(self):
        for text in ("channel = 112\npower = 64", "channel = 112\npower = 4x", "channel = 65", "chanel = 112", "channel = 112\nseconds = 121", "channel = 112\nseconds = -1", "channel 112", "channel ="):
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

    def lend_the_sd_card(self):
        """As the goggles do to a computer: its device is there, but not its folder."""
        (self.root / "sdcard0").write_text("")
        (self.root / "usb" / "3-1").mkdir(parents=True)
        return dict(LIVEVIDEO_SD=str(self.root / "mnt" / "OPENIPC"), LIVEVIDEO_SD_DEVICE=str(self.root / "sdcard0"), LIVEVIDEO_USB=str(self.root / "usb"))

    def test_waits_until_the_computer_gives_the_sd_card_back(self):
        p = self.begin("card", **self.lend_the_sd_card())
        time.sleep(2)
        self.assertEqual(self.heard.read_text(), "")
        (self.root / "new" / "OPENIPC").mkdir(parents=True)
        (self.root / "new" / "OPENIPC" / "openipc.toml").write_text("channel = 112\nseconds = 1\n")
        (self.root / "new").rename(self.root / "mnt")
        out, err = p.communicate(timeout=20)
        self.assertEqual(p.returncode, 0, out + err)
        self.assertIn("open 112", self.heard.read_text())
        self.assertTrue((self.root / "mnt" / "OPENIPC" / "record-0000.mp4").exists())

    def test_goes_on_if_the_sd_card_does_not_come_back(self):
        env = self.lend_the_sd_card()
        (self.root / "usb" / "3-1" / "idVendor").write_text("0bda\n") # the Wi-Fi card is in
        t = time.time()
        out, _ = self.with_card("-t", 1, **env)
        self.assertGreater(time.time() - t, 10)
        self.assertIn("the goggles did not get the SD card back", out)
        self.assertIn("no recording: no SD card", out)

    # ---- recording ----

    def recordings(self):
        return sorted(self.sd.glob("*.mp4"))

    def look_at(self, file, *what):
        r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-of", "csv=p=0", *what, file], capture_output=True, text=True, timeout=30)
        return r.stdout.strip().split("\n")

    def test_records(self):
        out, _ = self.with_card("-t", 3)
        got = {k: float(v) for k, v in re.findall(r"(\w+)=(-?[\d.]+)", out)}
        file, = self.recordings()
        self.assertEqual(file.name, "record-0000.mp4")
        (tag, width, height, packets), = [l.split(",") for l in self.look_at(file, "-count_packets", "-show_entries", "stream=codec_tag_string,width,height,nb_read_packets")]
        self.assertEqual((tag, width, height), ("hvc1", "1920", "1080"))
        self.assertGreater(int(packets), 60)
        self.assertGreaterEqual(int(packets), got["shown"])
        self.assertIn(f"record-0000.mp4, {packets} pictures", out)
        times = [float(l.strip(",")) for l in self.look_at(file, "-show_entries", "packet=pts_time")]
        self.assertAlmostEqual(times[-1] - times[0], (len(times) - 1) / 60, delta=0.1) # the drone's own times
        # the same video as the drone's
        h265 = self.root / "back.h265"
        subprocess.run(["ffmpeg", "-v", "error", "-i", file, "-c", "copy", "-bsf:v", "hevc_mp4toannexb", "-f", "hevc", h265], check=True, timeout=30)
        names = lambda b: [n for n in re.split(b"\0\0\0?\1", b) if n and n[0] >> 1 & 63 < 32]
        self.assertEqual([len(n) for n in names(h265.read_bytes())][:20], [len(n) for n in names(self.key_on)][:20])

    def test_never_overwrites(self):
        (self.sd / "record-0006.mp4").write_text("theirs")
        self.with_card("-t", 1)
        self.with_card("-t", 1)
        self.assertEqual([f.name for f in self.recordings()], ["record-0006.mp4", "record-0007.mp4", "record-0008.mp4"])
        self.assertEqual((self.sd / "record-0006.mp4").read_text(), "theirs")

    def test_makes_the_folder(self):
        self.sd.rmdir()
        self.with_card("-t", 1)
        self.assertEqual(len(self.recordings()), 1)

    def test_no_card_no_recording(self):
        out, _ = self.with_card("-t", 1, LIVEVIDEO_SD=str(self.root / "none" / "OPENIPC"))
        self.assertIn("no recording", out)
        self.assertFalse((self.root / "none").exists())

    def test_recording_off(self):
        (self.sd / "openipc.toml").write_text("record = false\n")
        out, _ = self.with_card("-t", 1)
        self.assertEqual(self.recordings(), [])
        (self.sd / "openipc.toml").write_text("record = true\n")
        self.with_card("-t", 1)
        self.assertEqual(len(self.recordings()), 1)
        self.with_card("-t", 1, "-R") # what is asked for goes first
        self.assertEqual(len(self.recordings()), 1)
        for wrong in ("record = 1", "record = yes", "channel = true"):
            (self.sd / "openipc.toml").write_text(wrong)
            self.assertIn("openipc.toml, line 1", self.with_card("-t", 1, "-R")[0])

    def test_recording_plays_after_a_crash(self):
        p = self.begin("card", "-t", 20)
        deadline = time.time() + 12
        while time.time() < deadline and not (self.recordings() and self.recordings()[0].stat().st_size):
            time.sleep(0.05)
        time.sleep(3)
        subprocess.run(["pkill", "-KILL", "-f", f"{self.program.resolve()} --picture"])
        p.communicate(timeout=25)
        file, = self.recordings()
        self.assertGreater(len(self.look_at(file, "-show_entries", "packet=pts_time")), 30)

    def test_a_full_card_ends_only_the_recording(self):
        out, _ = self.with_card("-t", 2, LIVEVIDEO_SD_FREE="100")
        self.assertIn("full", out)
        self.assertGreater(float(re.search(r"shown=(\d+)", out)[1]), 30)
        self.assertEqual(self.recordings(), [])

    def test_a_slow_card_ends_only_the_recording(self):
        t = time.time()
        out, _ = self.with_card("-t", 7, LIVEVIDEO_SD_WAITS="30")
        self.assertIn("too slow", out)
        self.assertGreater(float(re.search(r"shown=(\d+)", out)[1]), 250)
        self.assertLess(float(re.search(r"pause_ms=(\d+)", out)[1]), 1500)
        self.assertLess(time.time() - t, 18) # nor does it hang at the end

    def test_ends_in_time_with_a_slow_card(self):
        p = self.begin("card", "-t", 20, LIVEVIDEO_SD_WAITS="30")
        time.sleep(4)
        p.send_signal(signal.SIGTERM)
        out, err = p.communicate(timeout=15)
        self.assertNotIn("killing it", out + err)
        self.assertIn("no recording", out)

    def test_lost_pictures_are_not_in_the_recording(self):
        out, drone = self.with_card("-t", 4, FAKE_LINK="lose=80")
        self.assertIn("lost", drone)
        file, = self.recordings()
        flags = self.look_at(file, "-show_entries", "packet=flags")
        self.assertGreaterEqual(len([f for f in flags if "K" in f]), 2) # goes on with the new key picture


# only this file's tests here, not those of the class it builds on
for name in [n for n in dir(LiveVideo) if n.startswith("test_") and n not in vars(Link)]:
    setattr(Link, name, None)
del LiveVideo

if __name__ == "__main__":
    unittest.main()
