"""mod/awake.c, record.c and clean.c, which hold off the goggles' screensaver, make the Record button work and hide what DJI says without its aircraft, in a stand-in for DJI's menu program."""
import fcntl, os, subprocess, tempfile, time, unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
ACTIVE, SCREENSAVER, BUSY = 0, 1, 3


@unittest.skipUnless(os.environ.get("TINKERGLASS"), "needs the tinkerglass sources")
class Awake(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.program = Path(folder.name) / "menu"
        checker = os.environ.get("SCREEN_CHECKER")
        dji = Path(folder.name) / "libdji.so"
        subprocess.run(["cc", "-shared", "-fPIC", "-DDJI", "-o", dji, ROOT / "tests" / "fake_menu.c"], check=True)
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-rdynamic", *(["-g", f"-fsanitize={checker}"] if checker else []), "-I", Path(os.environ["TINKERGLASS"]) / "device" / "sdk",
                        "-o", cls.program, ROOT / "tests" / "fake_menu.c", ROOT / "mod" / "awake.c", ROOT / "mod" / "record.c", ROOT / "mod" / "clean.c", ROOT / "mod" / "clip.c", "-Wl,-rpath," + folder.name, dji, "-lpthread", "-ldl"], check=True)

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.folder = Path(d.name)
        self.lock = None
        (self.folder / "setting").write_text("Both")

    def video(self, on):
        if on:
            self.lock = open(self.folder / "lock", "w")
            fcntl.flock(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        else:
            self.lock.close()

    def menu(self, state=ACTIVE, reason=0, *more):
        p = subprocess.Popen([self.program, self.folder, str(state), str(reason), *more], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        for f in (p.stdin, p.stdout):
            self.addCleanup(f.close)
        self.addCleanup(p.kill)
        return p

    def lines(self, p):
        out, _ = p.communicate(timeout=5)
        self.assertEqual(p.returncode, 0, out)
        return [l for l in out.splitlines() if not l.startswith("I ")]

    def test_only_while_the_video_is_on(self):
        p = self.menu()
        time.sleep(2.5)
        self.video(True)
        time.sleep(2.5)
        self.video(False)
        time.sleep(2.5)
        self.assertEqual(self.lines(p), ["init 0", "busy, was 0", "not busy"])

    def test_closes_a_screensaver_that_came_anyway(self):
        self.video(True)
        p = self.menu()
        time.sleep(1)
        p.stdin.write(f"{SCREENSAVER}\n"), p.stdin.flush()
        time.sleep(2.5)
        self.assertEqual(self.lines(p), ["init 0", "busy, was 0", "busy, was 1"])
        self.video(False)

    def test_dji_s_own_reason_stays(self):
        self.video(True)
        p = self.menu(BUSY, 1)
        time.sleep(1)
        self.video(False)
        time.sleep(2.5)
        self.assertEqual(self.lines(p), ["init 0"])

    def test_does_not_keep_the_lock(self):
        p = self.menu()
        for _ in range(3000): # as start.c does; it tries again when the module looks at the very moment
            self.video(True), self.video(False)
        self.lines(p)

    def test_goes_on_without_tinkerglass_s_display(self):
        p = self.menu(ACTIVE, 0, "without")
        out = self.lines(p)
        self.assertEqual(out, ["W openipc: the screensaver cannot be held off here", "init 0"])

    # ---- DJI's question for its last clip

    def test_the_last_clip_is_asked_for_once_while_the_video_is_on(self):
        p = self.menu()
        self.type(p, "g", "g")
        self.video(True)
        self.type(p, "g", "g", "h", "g")
        self.video(False)
        self.type(p, "g")
        self.assertEqual([l for l in self.lines(p) if "ask" in l or "answer" in l], ["DJI asked 16", "answer 0 1", "DJI asked 16", "answer 0 2",
            "DJI asked 16", "answer 0 3", "answer 0 3", "DJI asked 32", "answer 0 4", "answer 0 3", "DJI asked 16", "answer 0 5"])

    # ---- an armed DJI aircraft

    def test_says_while_an_aircraft_is_armed(self):
        sign = self.folder / "flying"
        sign.touch() # from before the goggles were switched off
        p = self.menu()
        time.sleep(1)
        self.assertFalse(sign.exists())
        self.type(p, "u")
        time.sleep(1.2)
        self.assertFalse(sign.exists())
        self.type(p, "a")
        time.sleep(1.2)
        self.assertTrue(sign.exists())
        self.type(p, "n") # the link is lost: it may still be in the air
        time.sleep(1.2)
        self.assertTrue(sign.exists())
        self.type(p, "u") # connected and not armed: landed
        time.sleep(1.2)
        self.assertFalse(sign.exists())
        self.lines(p)

    # ---- the Record button

    def type(self, p, *keys):
        for k in keys:
            p.stdin.write(k + "\n"), p.stdin.flush()
            time.sleep(0.1)

    def rec(self):
        return (self.folder / "recording").exists()

    def button(self, p): # without what is about the screensaver
        return [l for l in self.lines(p) if not l.startswith("W ") and "busy" not in l and l != "init 0"]

    def test_button_starts_and_stops(self):
        self.video(True)
        p = self.menu()
        time.sleep(0.5)
        self.assertFalse(self.rec())
        self.type(p, "r")
        time.sleep(1)
        self.assertTrue(self.rec())
        self.type(p, "r")
        time.sleep(1)
        self.assertFalse(self.rec())
        self.assertEqual(self.button(p), ["record", "stop"])
        self.video(False)

    def test_button_is_dji_s_without_our_video(self):
        p = self.menu()
        time.sleep(0.3)
        self.type(p, "r", "l", "m")
        self.assertEqual(self.button(p), ["DJI's button 0 3", "DJI's button 1 3", "DJI's button 0 4"])

    def test_record_in_the_shortcut_bar(self):
        self.video(True)
        p = self.menu()
        time.sleep(1.5)
        self.type(p, "b", "t")
        time.sleep(1)
        self.assertTrue(self.rec())
        self.type(p, "b", "t")
        self.assertEqual(self.button(p), ["colour 0", "active 0", "record", "active 1", "colour 0", "active 1", "stop", "active 0"])
        self.video(False)

    def test_shortcut_bar_is_dji_s_without_our_video_or_with_the_setting_off(self):
        for on in (False, True):
            with self.subTest(on):
                (self.folder / "setting").write_text("OpenIPC" if on else "Both")
                if on:
                    self.video(True)
                p = self.menu()
                time.sleep(1.5)
                self.type(p, "b", "t")
                self.assertEqual(self.button(p), ["colour 2", "active 0", "DJI's shortcut"])
        self.video(False)

    def test_long_press_and_motors_do_nothing(self):
        self.video(True)
        p = self.menu()
        time.sleep(0.3)
        self.type(p, "l", "m")
        self.assertEqual(self.button(p), [])
        self.video(False)

    def test_the_setting_leaves_the_button_to_dji(self):
        self.video(True)
        for setting, want in ((None, ["DJI's button 0 3"]), ("Off", ["DJI's button 0 3"]), ("OpenIPC", ["DJI's button 0 3"]), ("DJI", ["record"]), ("Both", ["record"])):
            with self.subTest(setting):
                (self.folder / "setting").unlink(missing_ok=True) # then it is OpenIPC
                if setting:
                    (self.folder / "setting").write_text(setting)
                p = self.menu()
                time.sleep(0.3)
                self.type(p, "r")
                self.assertEqual(self.button(p), want)
        self.video(False)

    def test_a_recording_can_be_stopped_after_the_setting_changed(self):
        self.video(True)
        p = self.menu()
        time.sleep(0.3)
        self.type(p, "r")
        until = time.time() + 10
        while not self.rec() and time.time() < until:
            time.sleep(0.05)
        (self.folder / "setting").write_text("Off")
        self.type(p, "r")
        self.assertEqual(self.button(p), ["record", "stop"])
        self.video(False)

    def test_recording_ends_with_the_video(self):
        self.video(True)
        p = self.menu()
        time.sleep(0.3)
        self.type(p, "r", "x") # the first stop is refused
        self.video(False)
        time.sleep(3)
        self.assertFalse(self.rec())
        self.assertEqual(self.button(p), ["record", "stop refused", "stop"])

    def test_recorder_that_does_not_start_or_stops_by_itself(self):
        self.video(True)
        p = self.menu()
        time.sleep(0.3)
        self.type(p, "x", "r")
        time.sleep(1)
        self.assertFalse(self.rec())
        self.type(p, "r")
        time.sleep(1)
        self.assertTrue(self.rec())
        self.type(p, "i") # a full card
        time.sleep(1)
        self.assertFalse(self.rec())
        self.assertEqual(self.button(p), ["record refused", "record"])
        self.video(False)

    def test_a_sign_left_by_a_crash_goes(self):
        (self.folder / "recording").touch()
        p = self.menu()
        time.sleep(0.5)
        self.assertFalse(self.rec())
        self.lines(p)

    # ---- what DJI's menu shows

    ALL = "shows battery link mode cross gesture card aircraft-card obstacles connecting failed"

    def test_hides_what_is_about_dji_s_aircraft(self):
        p = self.menu()
        time.sleep(0.8)
        self.type(p, "v")
        self.video(True)
        time.sleep(1.2)
        self.type(p, "v", "f", "c")
        time.sleep(0.6)
        self.type(p, "v")
        self.video(False)
        time.sleep(1.2)
        self.type(p, "v")
        ours = "shows battery cross gesture card"
        self.assertEqual(self.button(p), [self.ALL, ours, ours, self.ALL.replace("link", "link=200")])

    def test_other_messages_are_shown(self):
        self.video(True)
        p = self.menu()
        time.sleep(1.2)
        self.type(p, "o", "v")
        self.assertEqual(self.button(p), ["shows battery cross gesture card failed"]) # that is the box, with the other message
        self.video(False)


if __name__ == "__main__":
    unittest.main()
