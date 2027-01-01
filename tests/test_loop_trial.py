"""loop.sh with a stand-in for adb that works in a folder here."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
ADB = """#!/bin/bash
here() {{ sed 's#/tmp/loop#{root}/there#g; s#/sys/#{root}/sys/#g; s#pidof [a-z]*#false#g'; }}
case $1 in
get-state) echo device;;
shell) shift; echo "$*" | here > {root}/line; sh -c "$(cat {root}/line)";;
push) shift; cp "${{@:1:$#-1}}" {root}/there/;;
pull) cp "$(echo "$2" | here)" "$3";;
esac
"""


class LoopTrial(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = Path(d.name).resolve()
        (self.root / "adb").write_text(ADB.format(root=self.root))
        (self.root / "adb").chmod(0o755)
        (self.root / "build").mkdir()
        self.program("echo $* > out.0; cp wave out.1")
        for name in ("fpvos_ap.bin", "fpvos_l1c_standalone.bin"):
            (self.root / "build" / name).write_text("firmware")
        (self.root / "wave").write_text("samples")
        self.usb = self.root / "sys/bus/usb/devices/1-1"
        self.usb.mkdir(parents=True)
        self.radio("1020")

    def program(self, text):
        (self.root / "build" / "loop").write_text("#!/bin/sh\n" + text + "\n")

    def radio(self, product):
        (self.usb / "idVendor").write_text("2ca3\n")
        (self.usb / "idProduct").write_text(product + "\n")

    def run_it(self):
        env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}")
        done = subprocess.run([ROOT / "loop.sh", self.root / "build", self.root / "logs", f"{self.root}/wave:20000:4"], env=env, capture_output=True, text=True, timeout=20)
        return done.returncode, done.stdout + done.stderr

    def test_runs_fetches_and_cleans_up(self):
        code, text = self.run_it()
        self.assertEqual(code, 0, text)
        self.assertEqual((self.root / "logs/out.0").read_text(), "out wave:20000:4\n")
        self.assertEqual((self.root / "logs/out.1").read_text(), "samples")
        self.assertIn("DJI's radio is there", text)
        self.assertIn("cleaned up", text)
        self.assertFalse((self.root / "there").exists())
        self.assertTrue((self.root / "wave").exists())

    def test_send_needs_its_own_word(self):
        (self.root / "build" / "send").write_text("#!/bin/sh\necho sends $*\n")
        env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}")
        done = subprocess.run([ROOT / "loop.sh", "send", self.root / "build", self.root / "logs", "5", self.root / "wave"], env=env, capture_output=True, text=True, timeout=20)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("sends 5 wave\n", done.stdout)
        self.assertFalse((self.root / "there").exists())
        self.assertNotIn("sends", self.run_it()[1])

    def test_both_without_waves_only_gets_the_seconds(self):
        (self.root / "build" / "both").write_text("#!/bin/sh\necho listens $# $*\n")
        env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}")
        done = subprocess.run(["/bin/bash", ROOT / "loop.sh", "both", self.root / "build", self.root / "logs", "20"], env=env, capture_output=True, text=True, timeout=20)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("listens 1 20\n", done.stdout)
        self.assertFalse((self.root / "there").exists())

    def test_a_failure_is_told_and_cleaned_up(self):
        self.program("exit 1")
        code, text = self.run_it()
        self.assertEqual(code, 1, text)
        self.assertFalse((self.root / "there").exists())

    def test_a_radio_that_did_not_come_back_is_told(self):
        self.program(f"echo 0040 > {self.usb}/idProduct")
        self.assertIn("RADIO IS NOT THERE", self.run_it()[1])

    def test_nothing_is_done_while_another_receiver_has_the_radio(self):
        self.radio("0040")
        code, text = self.run_it()
        self.assertEqual(code, 1)
        self.assertIn("close OpenIPC", text)
        self.assertFalse((self.root / "logs").exists())

    def test_leaves_a_folder_alone_that_is_not_its_own(self):
        (self.root / "there").mkdir()
        self.assertEqual(self.run_it()[0], 1)
        self.assertTrue((self.root / "there").exists())
