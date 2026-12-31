"""card.sh with a stand-in for adb that works in a folder here."""
import os, subprocess, tempfile, time, unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
ADB = """#!/bin/bash
here() {{ sed 's#/tmp/card#{root}/cd#g; s#/tmp/devourer#{root}/devourer#g'; }}
case $1 in
get-state) echo {state};;
shell) shift; echo "$*" | here > {root}/line; PATH={root}/bin:$PATH sh -c "$(cat {root}/line)";;
push) cp "$2" "$(echo "$3" | here)";;
pull) cp "$(echo "$2" | here)" "$3";;
esac
"""
CARD = "#!/bin/sh\necho options $*; echo x > packets; touch devourer-usb-3-1.lock; sleep {}; echo good=1\n"


class CardTrial(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = Path(d.name).resolve()
        (self.root / "bin").mkdir()
        self.script("adb", ADB.format(root=self.root, state="device"))
        self.script("bin/setsid", '#!/bin/sh\nexec "$@"\n') # a Mac has none
        # what still runs, as the goggles' pidof tells it
        self.script("bin/pidof", f'#!/bin/sh\npgrep -f "{self.root}/cd/(card|livevideo|link)"\n')
        self.script("card", CARD.format(1))

    def script(self, name, text):
        (self.root / name).write_text(text)
        (self.root / name).chmod(0o755)

    def run_it(self, *arguments):
        env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}")
        return subprocess.run([ROOT / "card.sh", *arguments], env=env, capture_output=True, text=True, timeout=20)

    def test_starts_and_returns_at_once_then_fetches_and_cleans_up(self):
        self.script("card", CARD.format(3))
        t = time.time()
        r = self.run_it("start", self.root, "-t 20 -c 144")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertLess(time.time() - t, 2.8)
        self.assertIn("options -t 20 -c 144 -o packets", r.stdout)
        r = self.run_it("fetch", self.root / "logs")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("good=1", (self.root / "logs/log").read_text()) # it waited for the end
        self.assertEqual((self.root / "logs/packets").read_text(), "x\n")
        self.assertIn("cleaned up", r.stdout)
        self.assertFalse((self.root / "cd").exists())

    def test_both_ways(self):
        self.script("livevideo", "#!/bin/sh\necho options $*; ls; touch " + str(self.root) + "/devourer-usb-3-1.lock; sleep 3; echo good=2\n")
        self.assertIn("missing", self.run_it("both", self.root, "").stdout)
        self.assertFalse((self.root / "cd").exists())
        for f in ("link", "maburgs.toml", "osd-text.dpf"):
            self.script(f, "")
        r = self.run_it("both", self.root, "-t 20 -P 10")
        self.assertIn("options card -t 20 -P 10", r.stdout)
        r = self.run_it("fetch", self.root / "logs")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        log = (self.root / "logs/log").read_text()
        for expected in ("link", "maburgs.toml", "osd-text.dpf", "good=2"):
            self.assertIn(expected, log)
        self.assertFalse((self.root / "cd").exists())
        self.assertEqual(list(self.root.glob("devourer*")), [])

    def test_leaves_a_folder_alone_that_is_there_already(self):
        (self.root / "cd").mkdir()
        (self.root / "cd/theirs").write_text("")
        self.assertNotEqual(self.run_it("start", self.root, "").returncode, 0)
        self.assertEqual(os.listdir(self.root / "cd"), ["theirs"])

    def test_keeps_what_it_does_not_know(self):
        self.run_it("start", self.root, "")
        (self.root / "cd/theirs").write_text("")
        r = self.run_it("fetch", self.root / "logs")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("NOT CLEANED UP", r.stdout)
        self.assertTrue((self.root / "cd/theirs").exists())

    def test_not_connected(self):
        self.script("adb", ADB.format(root=self.root, state="offline"))
        for what in (("start", self.root, ""), ("fetch", self.root / "logs")):
            self.assertIn("not connected", self.run_it(*what).stdout)
        self.assertFalse((self.root / "cd").exists())


if __name__ == "__main__":
    unittest.main()
