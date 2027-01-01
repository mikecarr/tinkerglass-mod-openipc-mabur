"""The menu's program (mod/start.c) with tinkerglass's own screen toolkit in its form for computers, and the real livevideo with a made-up card or radio."""
import fcntl, os, re, shutil, signal, subprocess, sys, time, unittest
from pathlib import Path

from tests.test_link import Link
from tests.test_link_own import OwnRadio
from tests.test_livevideo import ROOT

TINKERGLASS = Path(os.environ.get("TINKERGLASS", "/none"))
FAKE = """#!{python}
import os, signal, sys, time
print("arguments", *sys.argv[1:], flush=True)
print("stats", os.environ.get("LIVEVIDEO_STATS"), flush=True)
{body}
"""


class Menu:
    RADIO = None # the setting "Radio"

    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        mod = cls.built / "mod"
        (mod / "bin").mkdir(parents=True)
        (mod / "assets").mkdir()
        checker = os.environ.get("SCREEN_CHECKER")
        device = TINKERGLASS / "device"
        subprocess.run(["cc", "-DTG_HOST", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation", *(["-Dst_mtim=st_mtimespec"] if sys.platform == "darwin" else []), *(["-g", f"-fsanitize={checker}"] if checker else []),
                        "-I", device / "sdk", "-I", device / "runtime" / "common", "-I", device / "lib" / "ui", "-o", mod / "bin" / "start", ROOT / "mod" / "start.c",
                        device / "lib" / "ui" / "ui.c", device / "lib" / "ui" / "draw.c", device / "runtime" / "common" / "tgc.c", "-lm", "-lpthread"], check=True)
        cls.start = mod / "bin" / "start"

    def setUp(self):
        super().setUp()
        (self.root / "data" / "tinkerglass").mkdir(parents=True)
        (self.root / "data" / "tinkerglass" / "run").symlink_to(self.root) # so the message's files are next to those of the menu
        self.usb = self.root / "usb" / "3-1"
        self.usb.mkdir(parents=True)
        self.work = self.root / "work"
        self.env |= {"TG_ROOT": str(self.root), "TG_RUN_DIR": str(self.root), "TG_UI_KEYS": "-", "TG_UI_FONTS": str(TINKERGLASS / "device" / "lib" / "ui" / "font"),
                     "OPENIPC_WORK": str(self.work), "LIVEVIDEO_USB": str(self.root / "usb"), "LIVEVIDEO_SD_DEVICE": str(self.root / "none")}
        (self.root / "data" / "tinkerglass" / "config").mkdir()
        self.choose()
        assets = self.start.parent.parent / "assets"
        shutil.rmtree(assets)
        assets.mkdir()
        self.assets = assets

    def choose(self, **settings):
        settings = ({"radio": self.RADIO} if self.RADIO else {}) | settings
        (self.root / "data" / "tinkerglass" / "config" / "openipc.conf").write_text("".join(f"{k}={v}\n" for k, v in settings.items()))

    def plug_in(self):
        (self.usb / "idVendor").write_text("0bda\n")

    def real(self):
        for name in ("livevideo", *self.PARTS):
            shutil.copyfile(self.built / name, self.assets / name) # as installed: no program by its rights

    def fake(self, body):
        (self.assets / "livevideo").write_text(FAKE.format(python=sys.executable, body=body))
        for name in self.PARTS:
            (self.assets / name).write_text("")

    def press_menu(self, **env):
        p = subprocess.Popen([self.start], env=dict(self.env, **env), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        for f in (p.stdin, p.stdout):
            self.addCleanup(f.close)
        self.addCleanup(p.kill)
        return p

    def key(self, p, name):
        p.stdin.write(name + "\n")
        p.stdin.flush()

    def so_far(self):
        return (self.work / "log").read_text() if (self.work / "log").exists() else ""

    def wait_for(self, condition, seconds=20):
        until = time.time() + seconds
        while not condition():
            self.assertLess(time.time(), until, self.so_far())
            time.sleep(0.01)

    def says(self, text, **more):
        self.wait_for(lambda: f"start: {text}" in self.so_far(), **more)

    def ends(self, p, seconds=20):
        p.wait(seconds)
        self.assertEqual(p.returncode, 0, p.stdout.read())
        self.assertFalse(self.work.exists())
        for name in ("popup", "gui_hide"):
            self.assertFalse((self.root / "display" / name).exists(), name)
        return (self.sd / "log.txt").read_text()


@unittest.skipUnless(os.environ.get("TINKERGLASS"), "needs the tinkerglass sources")
class Start(Menu, Link):
    """With the Wi-Fi card, which has to be chosen"""
    RADIO, PARTS = "Wi-Fi card", ("link",)

    # ---- with the real livevideo ----

    def test_waits_for_the_card_shows_the_video_and_ends_with_back(self):
        self.real()
        p = self.press_menu()
        self.says("Plug in the Wi-Fi card")
        self.assertTrue((self.root / "display" / "popup").exists())
        self.assertEqual(self.heard.read_text(), "")
        self.plug_in()
        self.wait_for(lambda: len(self.shown()) > 1000)
        self.assertFalse((self.root / "display" / "popup").exists()) # it would keep the video's screen from opening
        self.assertTrue((self.root / "display" / "gui_hide").exists())
        time.sleep(1)
        self.press_back()
        log = self.ends(p)
        self.assertIn("BACK was pressed", log)
        self.assertNotIn("The time is up", log)
        self.assertEqual(self.heard.read_text().splitlines()[-1], "closed") # nothing is sent any more
        self.assertEqual(len(self.recordings()), 1)

    def test_the_time_is_up(self):
        self.real(), self.plug_in()
        (self.sd / "openipc.toml").write_text("seconds = 2\nrecord = false\n")
        p = self.press_menu()
        self.says("The time is up")
        self.key(p, "BACK")
        self.ends(p)

    def test_lasts_until_back_without_a_settings_file(self):
        self.real(), self.plug_in()
        p = self.press_menu()
        self.wait_for(lambda: len(self.shown()) > 1000)
        programs = subprocess.run(["ps", "-A", "-o", "args="], capture_output=True, text=True).stdout
        self.assertRegex(programs, rf"{self.work.resolve()}/livevideo --picture card -t 0")
        time.sleep(3)
        self.assertIsNone(p.poll())
        self.press_back()
        log = self.ends(p)
        self.assertIn("BACK was pressed", log)
        self.assertGreater(float(re.search(r"shown=(\d+)", log)[1]), 100)

    def test_seconds_0_means_until_back(self):
        self.real(), self.plug_in()
        (self.sd / "openipc.toml").write_text("seconds = 0\nrecord = false\n")
        p = self.press_menu()
        self.wait_for(lambda: len(self.shown()) > 1000)
        self.assertIn("until BACK", self.so_far())
        time.sleep(2)
        self.assertIsNone(p.poll())
        self.press_back()
        self.ends(p)

    def test_without_a_temperature_it_still_ends(self):
        self.real(), self.plug_in()
        p = self.press_menu(LIVEVIDEO_THERMAL=str(self.root / "none"))
        self.wait_for(lambda: len(self.shown()) > 1000)
        programs = subprocess.run(["ps", "-A", "-o", "args="], capture_output=True, text=True).stdout
        self.assertRegex(programs, rf"{self.work.resolve()}/livevideo --picture card -t 0 -t 30")
        self.press_back()
        self.ends(p)

    def test_the_menu_s_setting_for_recording(self):
        self.plug_in()
        self.fake("sys.exit(0)")
        for setting, want in ((None, "arguments card\n"), ("Both", "arguments card\n"), ("OpenIPC", "arguments card\n"),
                              ("DJI", "arguments card -R\n"), ("Off", "arguments card -R\n")):
            with self.subTest(setting):
                if setting:
                    self.choose(recording=setting)
                p = self.press_menu()
                self.wait_for(lambda: "arguments" in self.so_far())
                self.wait_for(lambda: "ended with" in self.so_far())
                self.key(p, "BACK")
                self.assertIn(want, self.ends(p))

    def test_rec_in_the_osd_while_dji_s_recorder_runs(self):
        self.real(), self.plug_in()
        p = self.press_menu(LIVEVIDEO_FONTS=str(ROOT / "native" / "fonts"))
        self.wait_for(lambda: len(self.shown()) > 1000)
        card = self.root / "display" / "overlay"
        colour = lambda: len(card.read_bytes().replace(b"\0", b"")) if card.exists() else 0
        time.sleep(1.5)
        before = colour()
        (self.root / "recording").touch()
        self.wait_for(lambda: colour() > before + 500)
        (self.root / "recording").unlink()
        self.wait_for(lambda: colour() < before + 100)
        self.press_back()
        self.ends(p)

    def test_a_long_log_keeps_what_matters(self):
        self.plug_in()
        self.fake("""for i in range(40000): print("link %5.1f s: linked; pictures %d, 0 damaged, and so on, and so on, and so on, and so on" % (i, i))
print("something else"); sys.exit(1)""")
        p = self.press_menu()
        self.says("It ended with an error", seconds=40)
        self.key(p, "BACK")
        log = self.ends(p)
        self.assertLess(len(log), 2_200_000)
        self.assertIn("something else", log)

    def test_back_while_looking_for_the_drone(self):
        self.real(), self.plug_in()
        p = self.press_menu(FAKE_LINK="deaf=1")
        self.says("Looking for the drone")
        self.key(p, "BACK")
        self.ends(p)
        self.assertEqual(self.heard.read_text().splitlines()[-1], "closed")

    def test_wrong_key(self):
        self.real(), self.plug_in()
        p = self.press_menu(FAKE_KEY=self.KEY)
        self.says("The drone has another pairing key")
        self.key(p, "BACK")
        self.assertNotIn(self.KEY, self.ends(p))

    def test_broken_key(self):
        self.real(), self.plug_in()
        (self.sd / "mabur.key").write_text(self.KEY[1:])
        p = self.press_menu()
        self.says("The pairing key cannot be used")
        self.key(p, "BACK")
        self.assertNotIn(self.KEY[1:], self.ends(p))

    def test_told_to_end_while_the_video_is_on(self):
        self.real(), self.plug_in()
        p = self.press_menu()
        self.wait_for(lambda: len(self.shown()) > 1000)
        p.send_signal(signal.SIGTERM)
        self.ends(p)
        self.assertEqual(self.heard.read_text().splitlines()[-1], "closed")

    # ---- with a made-up one ----

    def test_back_without_a_card(self):
        self.fake("")
        p = self.press_menu()
        self.says("Plug in the Wi-Fi card")
        self.key(p, "BACK")
        self.assertNotIn("arguments", self.ends(p))

    def test_says_why_it_ended(self):
        self.plug_in()
        for line, text in (("supervisor: too hot, 83 degrees", "The goggles got too hot"), ("link: no card (RTL8812AU) found, or it cannot be used", "The Wi-Fi card cannot be used"),
                           ("something else", "It ended with an error")):
            self.fake(f"print({line!r}); sys.exit(1)")
            p = self.press_menu()
            self.says(text)
            self.key(p, "BACK")
            self.assertIn(line, self.ends(p))

    def test_a_warning_is_not_the_reason(self):
        self.plug_in()
        self.fake("print('supervisor: no temperature to watch, so at most 30 s', flush=True); time.sleep(1)")
        p = self.press_menu()
        self.says("No picture came from the drone")
        self.key(p, "BACK")
        self.assertNotIn("cannot be read", self.ends(p))

    def test_one_that_does_not_end(self):
        self.plug_in()
        self.fake("signal.signal(signal.SIGTERM, signal.SIG_IGN); print('ready', flush=True); time.sleep(60)")
        p = self.press_menu()
        self.wait_for(lambda: "ready" in self.so_far())
        self.key(p, "BACK")
        self.assertIn("ended with -9", self.ends(p, 30))

    def test_pressed_twice(self):
        self.fake("")
        p = self.press_menu()
        self.says("Plug in the Wi-Fi card")
        self.assertEqual(self.press_menu().wait(5), 1)
        self.key(p, "BACK")
        self.ends(p)

    def test_keeps_two_logs_and_strangers_files(self):
        self.fake("print('first')"), self.plug_in()
        for text in ("first", "second"):
            self.fake(f"print({text!r}); sys.exit(1)")
            p = self.press_menu()
            self.says("It ended with an error")
            self.key(p, "BACK")
            self.assertIn(text, self.ends(p))
        self.assertIn("first", (self.sd / "log-before.txt").read_text())
        self.work.mkdir()
        (self.work / "theirs").write_text("x")
        p = self.press_menu()
        self.says("It ended with an error")
        self.key(p, "BACK")
        p.wait(10)
        self.assertEqual([f.name for f in self.work.iterdir()], ["theirs"])

    def test_without_an_sd_card(self):
        self.fake("sys.exit(1)"), self.plug_in()
        p = self.press_menu(LIVEVIDEO_SD=str(self.root / "none" / "OPENIPC"))
        self.says("It ended with an error")
        self.key(p, "BACK")
        self.assertEqual(p.wait(10), 0)
        self.assertFalse((self.root / "none").exists())

    def test_not_whole(self):
        self.fake(""), self.plug_in()
        (self.assets / "link").unlink()
        p = self.press_menu()
        self.wait_for((self.root / "display" / "popup").exists)
        self.key(p, "BACK")
        self.assertEqual(p.wait(10), 0)
        self.assertFalse(self.work.exists())


@unittest.skipUnless(os.environ.get("TINKERGLASS"), "needs the tinkerglass sources")
class StartOwn(Menu, OwnRadio):
    """With the goggles' own radio, as it is without a setting"""
    PARTS = ("link_own", "fpvos_ap.bin", "fpvos_l1c_standalone.bin")

    def setUp(self):
        super().setUp()
        self.env["FAKE_LINK"] = "rate=30"

    def refuses(self, text):
        """It says so, and DJI's radio was not touched."""
        p = self.press_menu()
        self.says(text)
        self.key(p, "BACK")
        log = self.ends(p)
        self.assertEqual(self.calls.read_text(), "")
        return log

    def hold(self, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        f = open(path, "w")
        self.addCleanup(f.close)
        fcntl.flock(f, fcntl.LOCK_EX)

    def test_shows_and_records_the_video_without_a_card_and_ends_with_back(self):
        self.real()
        p = self.press_menu()
        self.wait_for(lambda: len(self.shown()) > 1000)
        self.assertNotIn("Plug in", self.so_far())
        self.assertFalse((self.root / "display" / "popup").exists())
        programs = subprocess.run(["ps", "-A", "-o", "args="], capture_output=True, text=True).stdout
        self.assertRegex(programs, rf"{self.work.resolve()}/livevideo --picture own -t 0")
        time.sleep(2)
        self.assertIsNone(p.poll())
        self.press_back()
        log = self.ends(p)
        self.assertIn("BACK was pressed", log)
        self.assertTrue(self.given_back())
        recorded = list(self.sd.glob("record-*.mp4"))
        self.assertEqual(len(recorded), 1)
        self.assertGreater(recorded[0].stat().st_size, 10000)

    def test_back_while_looking_for_the_drone(self):
        self.real()
        p = self.press_menu(FAKE_LINK="deaf=1")
        self.says("Looking for the drone. Is it switched on, and on channel 161?")
        self.key(p, "BACK")
        self.ends(p)
        self.assertTrue(self.given_back())

    def test_told_to_end_while_the_video_is_on(self):
        self.real()
        p = self.press_menu()
        self.wait_for(lambda: len(self.shown()) > 1000)
        p.send_signal(signal.SIGTERM)
        self.ends(p)
        self.assertTrue(self.given_back())

    def test_not_while_a_dji_aircraft_is_armed(self):
        self.real()
        (self.root / "flying").touch()
        self.assertNotIn("livevideo ended", self.refuses("A DJI aircraft is armed"))

    def test_not_while_another_mod_has_the_radio(self):
        self.real()
        for lock in ("open_ofdm/view.lock", "fpvos/view.lock", "twotoz_analog/view.lock", "analog/service.lock"):
            with self.subTest(lock):
                self.hold(self.root / lock)
                self.refuses("Another mod has the radio")
                (self.root / lock).unlink() # the next file there has no lock

    def test_a_computer_that_has_the_sd_card_does_not_hold_it_up_for_long(self):
        self.real()
        (self.root / "sdcard0").touch()
        p = self.press_menu(LIVEVIDEO_SD=str(self.root / "mnt" / "OPENIPC"), LIVEVIDEO_SD_DEVICE=str(self.root / "sdcard0"))
        self.says("Waiting for the SD card")
        self.wait_for(lambda: len(self.shown()) > 1000, 18)
        self.press_back()
        self.assertEqual(p.wait(20), 0)

    def test_what_it_starts(self):
        self.fake("sys.exit(0)")
        for settings, want in (({}, "arguments own\n"), ({"link_data": "Off"}, "stats 0\n"), ({"link_data": "On"}, "stats 1\n"), ({"radio": "Goggles"}, "arguments own\n"), ({"radio": "Goggles", "recording": "DJI"}, "arguments own -R\n")):
            with self.subTest(settings):
                self.choose(**settings)
                p = self.press_menu()
                self.wait_for(lambda: "ended with" in self.so_far())
                self.key(p, "BACK")
                self.assertIn(want, self.ends(p))

    def test_radio_not_given_back(self):
        self.fake("print('RADIO NOT RESTORED: switch the goggles off and on'); sys.exit(1)")
        for left in (False, True):
            with self.subTest(left):
                if left: # also when the user has pressed BACK
                    self.fake("def end(*_): print('RADIO NOT RESTORED: switch the goggles off and on', flush=True); os._exit(1)\nsignal.signal(signal.SIGTERM, end); print('ready', flush=True); time.sleep(60)")
                p = self.press_menu()
                if left:
                    self.wait_for(lambda: "ready" in self.so_far())
                    self.key(p, "BACK")
                self.says("DJI's radio did not come back. Switch the goggles off and on.")
                self.key(p, "BACK")
                self.ends(p)

    def test_not_whole(self):
        self.fake("")
        (self.assets / "fpvos_ap.bin").unlink()
        p = self.press_menu()
        self.wait_for((self.root / "display" / "popup").exists)
        self.key(p, "BACK")
        self.assertEqual(p.wait(10), 0)
        self.assertFalse(self.work.exists())


# only this file's tests here
for case, base in ((Start, Link), (StartOwn, OwnRadio)):
    for name in [n for n in dir(base) if n.startswith("test_") and n not in vars(case)]:
        setattr(case, name, None)
del Link, OwnRadio, case, base

if __name__ == "__main__":
    unittest.main()
