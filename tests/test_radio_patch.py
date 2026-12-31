"""native/radio.patch: OpenOFDM's IQ server without its screen and buttons, and nothing else changed."""
import filecmp
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
SOURCE = os.environ.get("OPENOFDM")


@unittest.skipUnless(SOURCE, "needs the OpenOFDM sources")
class RadioPatch(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        d = tempfile.TemporaryDirectory()
        cls.addClassCleanup(d.cleanup)
        cls.view, cls.original = Path(d.name) / "view", Path(SOURCE) / "view"
        shutil.copytree(cls.original, cls.view)
        done = subprocess.run(["patch", "-p1", "--fuzz=0", "-i", ROOT / "native" / "radio.patch"], cwd=d.name, capture_output=True, text=True)
        assert done.returncode == 0, done.stdout + done.stderr
        cls.text = (cls.view / "iq_capture.c").read_text()

    def test_one_file_and_few_lines(self):
        names = [p.name for p in self.original.iterdir() if p.is_file()]
        _, changed, errors = filecmp.cmpfiles(self.original, self.view, names, shallow=False)
        self.assertEqual((changed, errors), (["iq_capture.c"], []))
        lines = [x for x in (ROOT / "native" / "radio.patch").read_text().splitlines() if x[:1] in "+-" and x[:3] not in ("+++", "---")]
        self.assertLessEqual(sum(x[0] == "+" for x in lines), 30)

    def test_no_screen_and_no_buttons(self):
        draw = self.text.split("static void draw_iq_dashboard(")[1]
        self.assertLess(draw.index('getenv("LIVEVIDEO_NO_SCREEN")'), draw.index("screen_open("))
        start = next(x for x in self.text.splitlines() if "iq_key_thread, &ctx" in x)
        self.assertIn('!getenv("LIVEVIDEO_NO_SCREEN") &&', start)

    def test_a_failed_restore_is_told(self):
        run = self.text.split("int run_iq_capture(")[1].split("\n}\n")[0]
        self.assertEqual(run.count("(void)viewer_radio_back()"), 0)
        self.assertEqual(run.count("viewer_radio_back()"), 4)
        self.assertTrue(run.endswith("return not_restored ? 3 : 0;"))


if __name__ == "__main__":
    unittest.main()
