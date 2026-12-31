"""native/livevideo.c as a whole, with stand-ins for OpenOFDM's radio program and server, DJI's display library and the menu."""
import fcntl
import os
import re
import signal
import struct
import subprocess
import sys
import time
import unittest
from pathlib import Path

from ht import coding
from tests import test_live, test_video
from tests.test_screen import ScreenCase

ROOT = Path(__file__).parent.parent
FRAME_SECONDS = test_live.FRAME / 27e6
SLOWER = 5 if os.environ.get("SCREEN_CHECKER") == "thread" else 1  # the thread checker makes decoding too slow for real time
RADIO = """#!{python}
import os, signal, sys, time
log = open({log!r}, "a", buffering=1)
def end(*_): log.write("end\\n"); os._exit(0)
signal.signal(signal.SIGTERM, end)
log.write(" ".join(sys.argv[1:]) + "\\n")
log.write("no screen %s, run folder %s\\n" % (os.environ.get("LIVEVIDEO_NO_SCREEN"), os.environ.get("TG_RUN_DIR")))
if sys.argv[1:] == ["stock"]: os._exit(0)
while True: time.sleep(.05)
"""


def on_air(packets):
    """The recorded packets as the drone sent them."""
    psdus = []
    for _, number, body in packets:
        video = body[:2] == b"\xb0\xf5" and body[3] & 127 == 0  # the OSD and the drone's status have another header
        head = bytearray(26 if video else 24)
        head[:2], head[10:16], head[22:24] = b"\x88\x00" if video else b"\x40\x00", test_live.DRONE, struct.pack("<H", (number & 4095) << 4)
        psdus.append(coding.append_fcs(bytes(head) + body))
    return psdus


@unittest.skipUnless(os.environ.get("MABUR") and os.environ.get("MABUR_GROUND"), "needs the mabur sources")
class LiveVideo(ScreenCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.program = cls.built / "livevideo"
        checker = os.environ.get("SCREEN_CHECKER")
        subprocess.run([ROOT / "native" / "build.sh", cls.program, "livevideo", *(["-g", f"-fsanitize={checker}"] if checker else [])], check=True)
        cls.keyframes = test_video.read(test_video.DATA / "keyframes.packets")
        cls.whole = (ROOT / "results" / "first-video.h265").read_bytes()

    def setUp(self):
        super().setUp()
        self.radio_log = self.root / "radio.log"
        radio = self.built / "radio"
        radio.write_text(RADIO.format(python=sys.executable, log=str(self.radio_log)))
        radio.chmod(0o755)
        (self.root / "open_ofdm").mkdir()
        (self.root / "zones" / "thermal_zone0").mkdir(parents=True)
        (self.root / "zones" / "thermal_zone0" / "temp").write_text("51000\n")
        (self.root / "meminfo").write_text("MemTotal: 400000 kB\nMemAvailable:      97116 kB\n")
        self.env |= {"LIVEVIDEO_CONFIG": str(test_video.CONFIG), "LIVEVIDEO_MEMINFO": str(self.root / "meminfo"),
                     "LIVEVIDEO_THERMAL": str(self.root / "zones"), "LIVEVIDEO_ANALOG": str(self.root / "analog"), "LIVEVIDEO_LOG": str(self.root / "dji.log")}

    def begin(self, *args, **env):
        p = subprocess.Popen([self.program, *map(str, args)], env=dict(self.env, **env), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.addCleanup(p.stdout.close)
        self.addCleanup(p.stderr.close)
        self.addCleanup(p.kill)
        return p

    def finish(self, p, code=0, timeout=25):
        out, err = p.communicate(timeout=timeout)
        self.assertEqual(p.returncode, code, out[-1500:] + err[-1500:])
        self.assertNotIn("Sanitizer", err)
        self.assertFalse((self.root / "display" / "gui_hide").exists())
        return {k: float(v) for k, v in re.findall(r"(\w+)=(-?[\d.]+)", [l for l in out.splitlines() if l.startswith("good=")][-1])} if code == 0 else out + err

    def shown(self):
        f = self.root / "video"
        return f.read_bytes() if f.exists() else b""

    def write(self, packets):
        f = self.root / "packets"
        f.write_bytes(b"".join(test_video.HEAD.pack(len(b), us, n) + b for us, n, b in packets))
        return f

    def assert_from_a_key(self, video):
        """`video` is the end of the recording, from one of its full pictures on."""
        self.assertTrue(video.startswith(b"\0\0\0\1\x40"), video[:8])
        self.assertTrue(self.whole.endswith(video))

    def test_clip(self):
        clip = self.root / "clip.h265"
        clip.write_bytes(self.whole[self.whole.index(b"\0\0\0\1\x40"):])
        got = self.finish(self.begin("clip", clip, "-t", 2, "-r", 30))
        self.assertEqual(got["errors"], 0)
        self.assertGreater(got["shown"], 45)
        self.assertLess(got["shown"], 65)
        self.assertTrue(self.shown().startswith(clip.read_bytes()))
        self.assertFalse(self.radio_log.exists())

    def test_recorded_packets(self):
        got = self.finish(self.begin("packets", self.write(self.keyframes), "-t", 10))
        self.assert_from_a_key(self.shown())
        self.assertEqual((got["bad"], got["missing"], got["errors"]), (0, 0, 0))
        self.assertEqual(got["pictures"], len(re.findall(b"\0\0\1[\x02\x26]\x01[\x80-\xff]", self.whole)))
        self.assertGreater(got["shown"], 4)

    def test_live_to_screen(self):
        data = test_live.frames(test_live.on_air(on_air(self.keyframes)))
        server = test_live.Server(data, pace=FRAME_SECONDS * SLOWER)
        got = self.finish(self.begin("live", "-t", 3 * SLOWER, "-p", server.port))
        self.assert_from_a_key(self.shown())
        self.assertEqual((got["good"], got["bad"], got["missing"], got["dropped"], got["given_up"]), (len(self.keyframes), 0, 0, 0, 0))
        self.assertGreater(got["shown"], 4)
        self.assertGreater(got["osd"], 3)
        if SLOWER == 1:
            self.assertLess(got["delay_ms"], 300)
        self.assertEqual(self.radio_log.read_text().splitlines(),
                         ["--iq-capture -f 5806 --gain -18", f"no screen 1, run folder {self.built.resolve()}", "end"])
        self.assertEqual(server.commands[0], (test_live.GAIN, struct.pack("<iI", -18, 0)))
        self.assertNotIn(test_live.MODE, [k for k, _ in server.commands])

    def test_live_without_screen(self):
        server = test_live.Server(test_live.frames(test_live.on_air(on_air(self.keyframes[:60]))), pace=FRAME_SECONDS)
        got = self.finish(self.begin("live", "-n", "-t", 1, "-p", server.port))
        self.assertEqual((got["good"], self.log(), self.menu.lines), (60, [], []))

    def osd_run(self, *options, **env):
        """The drone's video until the screen is open, then its longer recording, which has only the OSD for us."""
        live = test_video.read(test_video.DATA / "live20s.packets")[:900]
        shift = self.keyframes[-1][0] + 200_000 - live[0][0]
        p = self.begin("packets", self.write(self.keyframes + [(us + shift, n, b) for us, n, b in live]), "-t", 20, *options,
                       **{"LIVEVIDEO_FONTS": str(ROOT / "native" / "fonts"), **env})
        card, seen = self.root / "display" / "overlay", b""
        while p.poll() is None:
            try:
                seen = card.read_bytes()
            except FileNotFoundError:
                pass
            time.sleep(0.05)
        return self.finish(p), seen

    def test_osd(self):
        got, card = self.osd_run()
        self.assertGreater(got["osd"], 10)
        self.assertEqual((got["errors"], struct.unpack_from("<4i", card, 8)), (0, (60, 54, 1800, 972)))
        self.assertGreater(len(card.replace(b"\0", b"")), 10000)
        self.assertFalse((self.root / "display" / "overlay").exists())

    def test_osd_off_or_impossible(self):
        self.assertEqual(self.osd_run("-O")[1], b"")
        got, card = self.osd_run(LIVEVIDEO_FONTS="/nonexistent")
        self.assertEqual(card, b"")
        self.assertGreater(got["shown"], 4)

    def test_osd_of_another_mod_stays(self):
        (self.root / "display" / "overlay").write_text("theirs")
        with open(self.root / "display" / "overlay.lock", "w") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            got, card = self.osd_run()
        self.assertEqual(card, b"theirs")
        self.assertGreater(got["shown"], 4)

    def test_drone_off_and_on(self):
        again = self.keyframes[-1][0] + 5_000_000 - self.keyframes[0][0]
        twice = self.keyframes + [(us + again, n, b) for us, n, b in self.keyframes]
        got = self.finish(self.begin("packets", self.write(twice), "-t", 20))
        first = self.whole[self.whole.index(b"\0\0\0\1\x40"):]
        self.assertTrue(self.shown().endswith(first))       # after the pause: from the first full picture on
        self.assertGreater(len(self.shown()), len(first))   # and something before it
        self.assertEqual(got["errors"], 0)

    def test_low_memory(self):
        (self.root / "meminfo").write_text("MemAvailable:      59000 kB\n")
        text = self.finish(self.begin("live", "-t", 1), code=1)
        self.assertIn("57 MB", text)
        self.assertEqual((self.log(), self.menu.lines, self.radio_log.exists()), ([], [], False))

    def test_openofdm_is_running(self):
        with open(self.root / "open_ofdm" / "view.lock", "w") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            self.assertIn("OpenOFDM is running", self.finish(self.begin("live", "-t", 1), code=1))
        self.assertFalse(self.radio_log.exists())

    def test_analog_has_the_radio(self):
        folder = self.root / "analog"
        folder.mkdir()
        with open(folder / "service.lock", "w") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            self.assertIn("Analog", self.finish(self.begin("live", "-t", 1), code=1))
        (self.root / "boot").write_text("this start\n")
        (folder / "radio").write_text("this start\n")  # it could not restore the radio
        self.assertIn("Analog", self.finish(self.begin("live", "-t", 1, LIVEVIDEO_BOOT_ID=str(self.root / "boot")), code=1))
        self.assertFalse(self.radio_log.exists())
        (folder / "radio").write_text("an earlier\n")
        server = test_live.Server(test_live.frames(test_live.on_air(on_air(self.keyframes[:5]))))
        self.finish(self.begin("live", "-n", "-t", 1, "-p", server.port, LIVEVIDEO_BOOT_ID=str(self.root / "boot")))

    @unittest.skipUnless(os.environ.get("TINKERGLASS"), "needs the tinkerglass sources")
    def test_the_paths_are_tinkerglass_s(self):
        contract = (Path(os.environ["TINKERGLASS"]) / "device" / "sdk" / "tg_contract.h").read_text()
        for name in ("TG_PATH_ANALOG_DIR", "TG_PATH_BLACKBOX_LOG"):
            path = re.search(rf'{name} "(.*)"', contract)[1]
            self.assertIn(f'"{path}"', (ROOT / "native" / "livevideo.c").read_text())

    def test_no_temperature(self):
        clip = self.root / "clip.h265"
        clip.write_bytes(self.whole[self.whole.index(b"\0\0\0\1\x40"):])
        begin = time.monotonic()
        self.finish(self.begin("clip", clip, "-t", 120, LIVEVIDEO_THERMAL=str(self.root / "none")), timeout=45)
        self.assertLess(time.monotonic() - begin, 34)

    def test_back_while_the_screen_opens(self):
        clip = self.root / "clip.h265"
        clip.write_bytes(self.whole[self.whole.index(b"\0\0\0\1\x40"):])
        p = self.begin("clip", clip, "-t", 20, FAKE_BUSY="30")
        until = time.monotonic() + 5
        while not (self.root / "display" / "gui_hide").exists() and time.monotonic() < until:
            time.sleep(0.02)
        time.sleep(0.5)
        self.press_back()
        begin = time.monotonic()
        self.finish(p)
        self.assertLess(time.monotonic() - begin, 1.5)

    def test_back_button(self):
        clip = self.root / "clip.h265"
        clip.write_bytes(self.whole[self.whole.index(b"\0\0\0\1\x40"):])
        p = self.begin("clip", clip, "-t", 20)
        until = time.monotonic() + 5
        while not self.shown() and time.monotonic() < until:
            time.sleep(0.02)
        self.press_back()
        begin = time.monotonic()
        self.finish(p)
        self.assertLess(time.monotonic() - begin, 1.5)

    def test_nobody_reads_any_more(self):
        """What a pulled USB cable looks like."""
        clip = self.root / "clip.h265"
        clip.write_bytes(self.whole[self.whole.index(b"\0\0\0\1\x40"):])
        r, w = os.pipe()
        p = subprocess.Popen([self.program, "clip", clip, "-t", "30"], env=self.env, stdout=w, stderr=w)
        self.addCleanup(p.kill)
        os.close(w)
        time.sleep(0.5)
        os.close(r)
        self.assertEqual(p.wait(timeout=5), 0)

    def test_decoder_stalls(self):
        clip = self.root / "clip.h265"
        clip.write_bytes(self.whole[self.whole.index(b"\0\0\0\1\x40"):])
        self.assertIn("decoder", self.finish(self.begin("clip", clip, "-t", 20, FAKE_STALL="5"), code=1))

    def test_screen_taken(self):
        with open(self.root / "display" / "gui_hide", "w") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            p = self.begin("packets", self.write(self.keyframes), "-t", 10)
            out, err = p.communicate(timeout=10)
        self.assertEqual(p.returncode, 1)
        self.assertIn("another program has the screen", err)


if __name__ == "__main__":
    unittest.main()
