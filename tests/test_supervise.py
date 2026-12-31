"""native/supervise.c with small scripts in place of the radio and picture programs."""
import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent
PROGRAM = """#!{python}
import os, signal, sys, time
def say(x):
    fd = os.open({log!r}, os.O_WRONLY | os.O_APPEND | os.O_CREAT)
    os.write(fd, ({name!r} + " " + x + "\\n").encode()); os.close(fd)
def radio_runs():
    while "radio pid" not in open({log!r}).read(): alive(); time.sleep(.01)
def alive(): os.write(int(os.environ["LIVEVIDEO_ALIVE"]), b"x")
def end(*_): say("term"); time.sleep({slow}); say("end"); os._exit({code})
signal.signal(signal.SIGTERM, end)
say("pid %d" % os.getpid())
{body}
"""
RUN = "while True: alive(); time.sleep(.05)"
WAIT = "while True: time.sleep(.05)"


class Supervise(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.built = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.built.cleanup)
        cls.program = Path(cls.built.name) / "supervisetest"
        subprocess.run([ROOT / "native" / "build.sh", cls.program, "supervisetest"], check=True)

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.folder = Path(d.name)
        (self.folder / "zones" / "thermal_zone0").mkdir(parents=True)
        self.heat(50)

    def heat(self, degrees):
        (self.folder / "zones" / "thermal_zone0" / "temp").write_text(f"{degrees * 1000}\n")

    def script(self, name, body, code=0, slow=0):
        f = self.folder / name
        f.write_text(PROGRAM.format(python=sys.executable, log=str(self.folder / "log"), name=name, body=body, code=code, slow=slow))
        f.chmod(0o755)
        return f

    def begin(self, picture=RUN, radio=WAIT, restore="say('done')", seconds=20, radio_code=0, radio_slow=0, zones="zones", log="none"):
        args = [self.script("picture", picture), self.script("radio", radio, radio_code, radio_slow) if radio else "-", self.script("restore", restore)]
        p = subprocess.Popen([self.program, str(seconds), self.folder / zones, self.folder / log, *args], stderr=subprocess.PIPE, text=True, start_new_session=True)
        self.addCleanup(p.stderr.close)
        self.addCleanup(self.clean_up, p)
        return p

    def clean_up(self, p):
        p.poll() is None and p.kill()
        p.wait()
        for pid in self.pids():
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass

    def log(self):
        f = self.folder / "log"
        return f.read_text().splitlines() if f.exists() else []

    def events(self):
        return [x for x in self.log() if " pid " not in x]

    def pids(self):
        return [int(x.split()[2]) for x in self.log() if " pid " in x]

    def running(self):
        """Children that still run; one that ended but was not waited for does not count."""
        out = subprocess.run(["ps", "-o", "stat=", "-p", ",".join(map(str, self.pids())) or "0"], capture_output=True, text=True).stdout
        return [x for x in out.split() if not x.startswith("Z")]

    def wait_started(self, count=2):
        until = time.monotonic() + 5
        while len(self.pids()) < count and time.monotonic() < until:
            time.sleep(0.01)
        self.assertEqual(len(self.pids()), count)

    def finish(self, p, code, timeout=12):
        _, err = p.communicate(timeout=timeout)
        self.assertEqual(p.returncode, code, err)
        self.assertEqual(self.running(), [])
        return err

    HANDED_BACK = ["picture term", "picture end", "radio term", "radio end"]

    def test_picture_ends_by_itself(self):
        self.finish(self.begin(picture="radio_runs(); say('back')"), 0)
        self.assertEqual(self.events(), ["picture back", "radio term", "radio end"])

    def test_without_radio(self):
        self.finish(self.begin(picture="alive()", radio=None), 0)
        self.assertEqual(self.events(), [])

    def test_signals(self):
        for s in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            with self.subTest(s):
                (self.folder / "log").unlink(missing_ok=True)
                p = self.begin()
                self.wait_started()
                os.killpg(p.pid, s)  # as a terminal does, or a pulled cable
                self.finish(p, 0)
                self.assertEqual(self.events(), self.HANDED_BACK)

    def test_time_is_up(self):
        begin = time.monotonic()
        self.finish(self.begin(seconds=1), 0)
        self.assertLess(time.monotonic() - begin, 3)
        self.assertEqual(self.events(), self.HANDED_BACK)

    def test_no_time_limit(self):
        p = self.begin(seconds=0)
        self.wait_started()
        time.sleep(3)
        self.assertIsNone(p.poll())
        self.heat(83)
        self.assertIn("83", self.finish(p, 1))

    def test_no_time_limit_needs_a_temperature(self):
        os.environ["LIVEVIDEO_BLIND"] = "2" # instead of 30
        self.addCleanup(os.environ.pop, "LIVEVIDEO_BLIND")
        begin = time.monotonic()
        self.assertIn("no temperature to watch", self.finish(self.begin(zones="nothing", seconds=0), 0))
        self.assertGreater(time.monotonic() - begin, 2)

    def test_too_hot(self):
        p = self.begin()
        self.wait_started()
        self.heat(83)
        self.assertIn("83", self.finish(p, 1))
        self.assertEqual(self.events(), self.HANDED_BACK)

    def test_hot_only_once(self):
        p = self.begin(seconds=4)
        self.wait_started()
        self.heat(83)
        time.sleep(1.1)
        self.heat(60)
        self.finish(p, 0)

    def test_no_temperature(self):
        p = self.begin(zones="nothing", seconds=1)
        self.assertIn("30 s", self.finish(p, 0))

    def write_log(self, e3t, s2=500, mode="a"):
        """As DJI's programs do, in tenths of a degree; much else is in it."""
        with open(self.folder / "dji.log", mode) as f:
            f.write("DUSS12  :[vsi_dec_picture_consumed] PIC  1, type IDR,  168 cycles / mb\n" * 50)
            f.write(f"DUSS5A  :          panel_temperature_group, 1<-> 990,  60, 0, 0, 0\n"
                    f"DUSS5A  :             s2_temperature_group, 2<-> {s2},  60, 0, 0, 0\n"
                    f"DUSS5A  :            e3t_temperature_group, 0<-> {e3t},  60, 0, 0, 0\n")

    def test_too_hot_by_the_log(self):
        for hot in ({"e3t": 830}, {"e3t": 600, "s2": 830}):
            with self.subTest(hot):
                (self.folder / "log").unlink(missing_ok=True)
                self.write_log(600)
                p = self.begin(zones="nothing", log="dji.log")
                self.wait_started()
                time.sleep(1.2)
                self.assertIsNone(p.poll())
                self.write_log(**hot)
                err = self.finish(p, 1)
                self.assertIn("83", err)
                self.assertNotIn("no temperature", err)

    def test_a_log_that_starts_again(self):
        self.write_log(600)
        for _ in range(5):
            self.write_log(600)
        p = self.begin(zones="nothing", log="dji.log")
        self.wait_started()
        time.sleep(1.2)
        self.write_log(840, mode="w")
        self.assertIn("84", self.finish(p, 1))

    def test_a_log_that_stops(self):
        """With 1 s for each of the two limits instead of 15 and 30"""
        os.environ["LIVEVIDEO_BLIND"] = "1"
        self.addCleanup(os.environ.pop, "LIVEVIDEO_BLIND")
        self.write_log(600)
        begin = time.monotonic()
        self.assertIn("no temperature", self.finish(self.begin(zones="nothing", log="dji.log"), 1))
        self.assertLess(time.monotonic() - begin, 6)

    def test_picture_crashes(self):
        self.finish(self.begin(picture="radio_runs(); os.kill(os.getpid(), signal.SIGSEGV)"), 1)
        self.assertEqual(self.events(), ["radio term", "radio end"])

    def test_picture_hangs(self):
        begin = time.monotonic()
        self.finish(self.begin(picture="signal.signal(signal.SIGTERM, signal.SIG_IGN); radio_runs(); time.sleep(60)"), 1)
        self.assertLess(time.monotonic() - begin, 7)
        self.assertEqual(self.events(), ["radio term", "radio end"])

    def test_radio_crashes(self):
        self.finish(self.begin(radio="time.sleep(.3); os.kill(os.getpid(), signal.SIGKILL)"), 1)
        self.assertEqual(self.events(), ["picture term", "picture end", "restore done"])

    def test_radio_could_not_restore(self):
        self.finish(self.begin(seconds=1, radio_code=3), 1)
        self.assertEqual(self.events(), self.HANDED_BACK + ["restore done"])

    def test_radio_ends_by_itself_in_order(self):
        self.finish(self.begin(radio="time.sleep(.3)"), 1)
        self.assertEqual(self.events(), ["picture term", "picture end"])

    def test_restore_fails_once(self):
        self.finish(self.begin(seconds=1, radio_code=3, restore=f"n = len(open({str(self.folder / 'log')!r}).read().split('restore pid')); say('try'); os._exit(n < 3)"), 1)
        self.assertEqual(self.events()[-2:], ["restore try", "restore try"])

    def test_restore_fails(self):
        err = self.finish(self.begin(seconds=1, radio_code=3, restore="os._exit(1)"), 2)
        self.assertIn("RADIO NOT RESTORED: switch the goggles off and on", err)

    def test_impatient_user(self):
        p = self.begin(radio_slow=1)
        self.wait_started()
        for _ in range(4):
            p.send_signal(signal.SIGINT)
            time.sleep(0.2)
        self.finish(p, 0)
        self.assertEqual(self.events(), self.HANDED_BACK)

    def test_program_missing(self):
        args = [self.folder / "none", "-", self.folder / "none"]
        done = subprocess.run([self.program, "5", self.folder / "zones", self.folder / "none", *args], capture_output=True, text=True, timeout=5)
        self.assertEqual(done.returncode, 1)

    @unittest.skipUnless(sys.platform == "linux", "needs Linux")
    def test_supervisor_killed(self):
        p = self.begin()
        self.wait_started()
        p.kill()
        p.wait()
        time.sleep(0.5)
        self.assertEqual(self.running(), [])
        self.assertEqual(sorted(self.events()), sorted(self.HANDED_BACK))


if __name__ == "__main__":
    unittest.main()
