"""trial.sh with a stand-in for adb that works in a folder here."""
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
ADB = """#!/bin/bash
here() {{ sed 's#/tmp/livevideo#{root}/lv#g; s#/proc/\\[#{root}/proc/[#g'; }}
echo "$1" >> {root}/calls
case $1 in
get-state) echo {state};;
shell) shift; echo "$*" | here > {root}/line; sh -c "$(cat {root}/line)";;
push) shift; cp "${{@:1:$#-1}}" {root}/lv/;;
pull) cp "$(echo "$2" | here)" "$3";;
esac
"""

CRASHES = """
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    int status;
    if (argc == 2) { sleep(8); return 0; }
    if (!fork()) execl(argv[0], argv[0], "--picture", (char *)0);
    wait(&status);
    printf(WIFSIGNALED(status) ? "the picture program failed\\n" : "no crash\\n");
    return WIFSIGNALED(status);
}
"""


class Trial(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = Path(d.name).resolve()
        self.adb("device")
        (self.root / "build").mkdir()
        for name, text in (("livevideo", "#!/bin/sh\necho ran $*; echo log > open_ofdm.log; exit ${1:-0}\n"), ("radio", ""), ("maburgs.toml", "")):
            (self.root / "build" / name).write_text(text)

    def adb(self, state):
        f = self.root / "adb"
        f.write_text(ADB.format(root=self.root, state=state))
        f.chmod(0o755)

    def run_trial(self, command, *files):
        env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}")
        return subprocess.run([ROOT / "trial.sh", self.root / "build", self.root / "logs", command, *files], env=env, capture_output=True, text=True, timeout=20)

    def test_runs_fetches_and_cleans_up(self):
        clip = self.root / "clip.h265"
        clip.write_text("video")
        done = self.run_trial("cat clip.h265; ./livevideo 0", clip)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("videoran 0", done.stdout)
        self.assertIn("cleaned up", done.stdout)
        self.assertEqual((self.root / "logs" / "open_ofdm.log").read_text(), "log\n")
        self.assertFalse((self.root / "lv").exists())
        self.assertTrue(clip.exists())

    def test_the_goggles_own_radio(self):
        (self.root / "build" / "radio").unlink()
        for name in ("link_own", "fpvos_ap.bin", "fpvos_l1c_standalone.bin"):
            (self.root / "build" / name).write_text("")
        done = self.run_trial("ls; [ -x link_own ] && ./livevideo 0")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        for name in ("link_own", "fpvos_ap.bin", "fpvos_l1c_standalone.bin"):
            self.assertIn(name, done.stdout)
        self.assertFalse((self.root / "lv").exists())

    def test_a_failure_is_told_and_cleaned_up(self):
        done = self.run_trial("./livevideo 1")
        self.assertEqual(done.returncode, 1)
        self.assertFalse((self.root / "lv").exists())

    def test_leaves_a_folder_alone_that_is_not_its_own(self):
        (self.root / "lv").mkdir()
        (self.root / "lv" / "livevideo").write_text("somebody's")
        self.assertEqual(self.run_trial("./livevideo 0").returncode, 1)
        self.assertEqual((self.root / "lv" / "livevideo").read_text(), "somebody's")

    def test_waits_for_its_programs(self):
        (self.root / "proc" / "1").mkdir(parents=True)
        exe = self.root / "proc" / "1" / "exe"
        exe.symlink_to(self.root / "lv" / "radio")
        done = self.run_trial(f"(sleep 1.5; rm {exe}; ls {self.root}/lv/radio > {self.root}/still) > /dev/null 2>&1 & ./livevideo 0")
        self.assertIn("cleaned up", done.stdout)
        self.assertIn("radio", (self.root / "still").read_text())

    @unittest.skipUnless(sys.platform == "linux", "it stops programs by their name: only in a container")
    def test_the_crash_command_of_the_document(self):
        row = next(x for x in (ROOT / "docs" / "trials.md").read_text().splitlines() if x.startswith("| 2 Crash"))
        command = re.search(r"LOGS/2 (['\"])(.*?)\1", row)[2].replace("\\$", "$")
        (self.root / "crash.c").write_text(CRASHES)
        subprocess.run(["gcc", "-o", self.root / "build" / "livevideo", self.root / "crash.c"], check=True)
        done = self.run_trial(command)
        self.assertIn("the picture program failed\nresult 1", done.stdout)
        self.assertIn("cleaned up", done.stdout)

    def test_not_connected(self):
        self.adb("offline")
        self.assertEqual(self.run_trial("./livevideo 0").returncode, 1)
        self.assertNotIn("push", (self.root / "calls").read_text())


if __name__ == "__main__":
    unittest.main()
