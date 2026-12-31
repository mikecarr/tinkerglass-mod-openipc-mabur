"""native/screen.c with stand-ins for DJI's display library and tinkerglass's menu."""
import fcntl
import os
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
VIDEO = ROOT / "results" / "first-video.h265"


def build_hal(folder):
    """The two libraries, in `folder`."""
    for name in ("libduml_hal.so", "libduml_vcodec.so"):
        # Both names lead to one library, as the two share their state.
        if name == "libduml_hal.so":
            subprocess.run(["cc", "-shared", "-fPIC", "-Wall", "-Wextra", "-o", folder / name, ROOT / "tests" / "fake_hal.c", "-pthread"], check=True)
        else:
            (folder / name).symlink_to("libduml_hal.so")


class Menu(threading.Thread):
    """Acknowledges a locked gui_hide file, as tinkerglass's core.display does, and takes it back when nobody holds it."""

    def __init__(self, root, answers=True):
        super().__init__(daemon=True)
        self.folder, self.answers, self.ended, self.lines = root / "display", answers, False, []
        self.folder.mkdir(exist_ok=True)
        self.start()

    def held(self):
        try:
            with open(self.folder / "gui_hide", "r+") as f:
                try:
                    fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    return None
                except BlockingIOError:
                    return f.read()
        except FileNotFoundError:
            return None

    def run(self):
        while not self.ended:
            line = self.held()
            if line and "alpha=" in line and self.answers:
                if not self.lines or self.lines[-1] != line:
                    self.lines.append(line)
                (self.folder / "gui_hidden").write_text("alpha=255\n")
            elif not line:
                (self.folder / "gui_hidden").unlink(missing_ok=True)
            time.sleep(0.02)


class ScreenCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.built = Path(cls.dir.name)
        build_hal(cls.built)

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = Path(d.name)
        (self.root / "input").mkdir()
        os.mkfifo(self.root / "input" / "event0")
        self.keys = os.open(self.root / "input" / "event0", os.O_RDWR | os.O_NONBLOCK)
        self.addCleanup(os.close, self.keys)
        self.menu = Menu(self.root)
        self.addCleanup(self.end_menu)
        self.env = dict(os.environ, TSAN_OPTIONS="atexit_sleep_ms=0",  # else it pauses a second at the end
                        TG_RUN_ROOT=str(self.root), LIVEVIDEO_INPUT=str(self.root / "input"),
                        FAKE_LOG=str(self.root / "log"), FAKE_VIDEO=str(self.root / "video"),
                        LD_LIBRARY_PATH=str(self.built), DYLD_LIBRARY_PATH=str(self.built))

    def end_menu(self):
        self.menu.ended = True
        self.menu.join()

    def log(self):
        f = self.root / "log"
        return f.read_text().splitlines() if f.exists() else []

    def press_back(self, code=158):
        for value in (1, 0):
            os.write(self.keys, struct.pack("<qqHHi", 0, 0, 1, code, value))


class Screen(ScreenCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.program = cls.built / "screentest"
        extra = os.environ.get("SCREEN_CHECKER")
        subprocess.run([ROOT / "native" / "build.sh", cls.program, "screentest", *(["-g", f"-fsanitize={extra}"] if extra else [])], check=True)

    def video(self):
        """From the first key picture on."""
        raw = VIDEO.read_bytes()
        out = self.root / "in.h265"
        out.write_bytes(raw[raw.index(b"\0\0\0\1\x40"):])
        return out

    def begin(self, *args, **env):
        p = subprocess.Popen([self.program, *args], env=dict(self.env, **env), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.addCleanup(p.stdout.close)
        self.addCleanup(p.stderr.close)
        self.addCleanup(p.kill)
        return p

    def finish(self, p, timeout=20):
        out, err = p.communicate(timeout=timeout)
        self.assertNotIn("Sanitizer", err)
        return out, err

    def test_order_and_pictures(self):
        source = self.video()
        p = self.begin(source, "0.3")
        out, err = self.finish(p)
        self.assertEqual(p.returncode, 0, err)
        log = [x for x in self.log() if not x.startswith("memory")]
        self.assertEqual(log, ["initialize", "open /dev/dji_display", "display 0", "plane 4 mode 6", "blending 4 enable 1 alpha 255",
                               "open /dev/ion0", "start /dev/ion0", "open /dev/vdec0", "start /dev/vdec0"])
        self.assertEqual((self.root / "video").read_bytes(), source.read_bytes())
        self.assertIn("submitted=21 decoded=21 shown=21 errors=0", out)
        self.assertRegex(self.menu.lines[0], rf"^{p.pid} alpha=255 keys=158 *\n$")
        self.assertFalse((self.root / "display" / "gui_hide").exists())

    def test_slow_display(self):
        source = self.video()
        p = self.begin(source, "0.6", FAKE_SLOW="20")
        out, err = self.finish(p)
        self.assertEqual(p.returncode, 0, err)
        self.assertEqual((self.root / "video").read_bytes(), source.read_bytes())
        self.assertIn("submitted=21 decoded=21", out)

    def test_memory(self):
        self.finish(self.begin(self.video()))
        sizes = [int(x.split()[1]) for x in self.log() if x.startswith("memory")]
        self.assertEqual(len(sizes), 16)
        self.assertLess(sum(sizes), 36_000_000)

    def test_screen_taken(self):
        with open(self.root / "display" / "gui_hide", "w") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            begin = time.monotonic()
            p = self.begin(self.video())
            _, err = self.finish(p)
            self.assertLess(time.monotonic() - begin, 1)
            self.assertEqual(p.returncode, 1)
            self.assertIn("another program has the screen", err)
            self.assertEqual(self.log(), [])
            self.assertTrue((self.root / "display" / "gui_hide").exists())

    def test_plane_busy_then_free(self):
        p = self.begin(self.video(), FAKE_BUSY="1")
        self.finish(p)
        self.assertEqual(p.returncode, 0)

    def test_plane_busy_stop(self):
        p = self.begin(self.video(), FAKE_BUSY="30")
        time.sleep(0.8)
        p.send_signal(signal.SIGTERM)
        begin = time.monotonic()
        self.finish(p)
        self.assertLess(time.monotonic() - begin, 0.5)
        self.assertEqual(p.returncode, 1)
        self.assertFalse((self.root / "display" / "gui_hide").exists())

    def test_plane_busy_back(self):
        p = self.begin(self.video(), FAKE_BUSY="30")
        time.sleep(0.8)
        self.press_back()
        begin = time.monotonic()
        self.finish(p, 30)
        self.assertLess(time.monotonic() - begin, 0.5)
        self.assertFalse((self.root / "display" / "gui_hide").exists())

    def test_no_answer_from_menu(self):
        self.menu.answers = False
        begin = time.monotonic()
        p = self.begin(self.video())
        _, err = self.finish(p)
        self.assertLess(time.monotonic() - begin, 2)
        self.assertEqual(p.returncode, 1)
        self.assertIn("menu", err)
        self.assertFalse((self.root / "display" / "gui_hide").exists())
        self.assertEqual(self.log(), [])

    def test_killed(self):
        p = self.begin(self.video(), "10")
        self.assertEqual(p.stdout.readline(), "open\n")
        self.assertIsNotNone(self.menu.held())
        p.kill()
        p.wait()
        self.assertIsNone(self.menu.held())

    def test_wrong_size(self):
        source = self.root / "small.h265"
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc=size=1280x720:rate=30", "-frames:v", "2", "-c:v", "libx265",
                        "-x265-params", "log-level=none", "-pix_fmt", "yuv420p", source], check=True, stderr=subprocess.DEVNULL)
        p = self.begin(source)
        _, err = self.finish(p)
        self.assertEqual(p.returncode, 1)
        self.assertIn("1280x720", err)
        self.assertEqual((self.log(), self.menu.lines), ([], []))

    def test_decoder_stall(self):
        begin = time.monotonic()
        p = self.begin(self.video(), FAKE_STALL="5")
        out, err = self.finish(p)
        self.assertLess(time.monotonic() - begin, 2.5)
        self.assertEqual(p.returncode, 1)
        self.assertIn("decoder", err)
        self.assertIn("decoded=5", out)

    def test_back_key(self):
        p = self.begin(self.video(), "10")
        p.stdout.readline()
        self.press_back(code=103)
        time.sleep(0.2)
        self.assertIsNone(p.poll())
        self.press_back()
        out, _ = self.finish(p, 2)
        self.assertIn("back=1", out)

    def test_back_belongs_to_an_open_menu(self):
        p = self.begin(self.video(), "1")
        p.stdout.readline()
        (self.root / "display" / "ui_busy").touch()
        self.press_back()
        out, _ = self.finish(p)
        self.assertIn("back=0", out)


if __name__ == "__main__":
    unittest.main()
