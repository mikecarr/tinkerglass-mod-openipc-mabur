"""card.c, the program for the USB Wi-Fi card, with a made-up card."""
import os, re, signal, struct, subprocess, tempfile, time, unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent


class Card(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory(dir=os.environ.get("TEST_TMP"))
        cls.card = Path(cls.folder.name) / "card"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-pthread", "-o", cls.card,
                        ROOT / "native/card.c", ROOT / "tests/fake_card.c"], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    def run_card(self, *arguments, fake=""):
        r = subprocess.run([self.card, *arguments], env={**os.environ, "FAKE_CARD": fake}, capture_output=True, text=True, timeout=30)
        last = r.stdout.strip().splitlines()[-1] if r.stdout.strip() else ""
        return r, {k: int(v) for k, v in re.findall(r"(\w+)=(-?\d+)", last)}

    def test_counts_the_drones_packets(self):
        r, n = self.run_card("-t", "1", "-c", "144")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertGreater(n["good"], 30)
        self.assertAlmostEqual(n["others"], n["good"] / 3, delta=2)
        self.assertEqual(n["bad"], 0)
        self.assertEqual(n["channel"], 144)
        self.assertIn("closed", r.stderr)

    def test_missing_and_bad_packets(self):
        r, n = self.run_card("-t", "1", "-c", "144", fake="bad=10")
        self.assertGreater(n["bad"], 2)
        r, few = self.run_card("-t", "1", "-c", "144")
        r, more = self.run_card("-t", "1", "-c", "144", fake="skip=7")
        self.assertGreater(more["missing"], few["missing"] + 5)

    def test_strength_only_where_the_card_gives_it(self):
        r, n = self.run_card("-t", "1", "-c", "144", fake="dumb=3")
        self.assertEqual((n["strength_a"], n["strength_b"]), (60, 50))

    def test_waits_for_the_card(self):
        r, n = self.run_card("-t", "1", "-w", "10", "-c", "144", fake="after=3")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertGreater(n["good"], 30)

    def test_gives_up_without_a_card(self):
        t = time.time()
        r, n = self.run_card("-t", "1", "-w", "1", fake="after=1000")
        self.assertEqual(r.returncode, 1)
        self.assertIn("no card", r.stdout)
        self.assertLess(time.time() - t, 4)

    def test_a_card_that_does_not_start(self):
        r, n = self.run_card("-t", "1", "-w", "1", fake="broken=1")
        self.assertEqual(r.returncode, 1)
        self.assertIn("does not start", r.stdout)

    def test_the_card_is_pulled(self):
        r, n = self.run_card("-t", "20", "-c", "144", fake="gone=60")
        self.assertEqual(r.returncode, 1)
        self.assertIn("card is gone", r.stdout)
        self.assertGreater(n["good"], 30)
        self.assertIn("closed", r.stderr)

    def test_looks_for_the_drone_and_stays(self):
        r, n = self.run_card("-t", "2", "-s", "0.3", "-c", "144,136,112,64", fake="drone=112")
        self.assertEqual(re.findall(r"(?:opened|tuned) (\d+)", r.stderr), ["144", "136", "112"])
        self.assertEqual(n["channel"], 112)
        self.assertGreater(n["good"], 50)

    def test_goes_round_again(self):
        r, n = self.run_card("-t", "2", "-s", "0.3", "-c", "144,136", fake="drone=9")
        self.assertEqual(r.returncode, 1)
        self.assertEqual(re.findall(r"(?:opened|tuned) (\d+)", r.stderr)[:4], ["144", "136", "144", "136"])
        self.assertEqual(n["good"], 0)

    def test_records_packets_as_livevideo_reads_them(self):
        path = Path(self.folder.name) / "p.packets"
        r, n = self.run_card("-t", "1", "-c", "144", "-o", str(path), fake="bad=10")
        data, count, before = path.read_bytes(), 0, 0
        while data:
            size, us, number = struct.unpack_from("<IQH", data)
            self.assertEqual(data[14:14 + size], bytes([number & 255]) * 30) # the header and the checksum are gone
            self.assertGreaterEqual(us, before)
            data, count, before = data[14 + size:], count + 1, us
        self.assertEqual(count, n["good"])

    def test_ends_when_told(self):
        p = subprocess.Popen([self.card, "-t", "60", "-c", "144"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        time.sleep(1)
        p.send_signal(signal.SIGTERM)
        out, err = p.communicate(timeout=5)
        self.assertIn("good=", out)
        self.assertIn("closed", err)

    def test_goes_on_when_the_cable_is_pulled(self):
        p = subprocess.Popen([self.card, "-t", "1", "-c", "144"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        self.assertIn("ready", p.stdout.readline())
        p.send_signal(signal.SIGHUP)
        self.assertEqual(p.communicate(timeout=10)[0].count("good="), 1)
        self.assertEqual(p.returncode, 0)

    def test_wrong_options(self):
        for wrong in (["-c", "0"], ["-c", "144,x"], ["-t", "0"], ["-t", "500"], ["extra"]):
            self.assertEqual(self.run_card(*wrong)[0].returncode, 2, wrong)


if __name__ == "__main__":
    unittest.main()
