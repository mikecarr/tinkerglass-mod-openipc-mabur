"""native/rxlive.c against a stand-in for OpenOFDM's "IQ stream" server (TGIQ, view/iq_capture.h)."""
import mmap
import os
import re
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

import numpy as np

from ht import coding
from tests import ht_tx
from tests.test_ldpc_stbc import PATHS, frame

NATIVE = Path(__file__).parent.parent / "native"
HELLO, INFO, IQ, STAT, GAIN, MODE, BYE, SESSION, QUIET = 1, 2, 3, 4, 6, 7, 10, 17, 18
FRAME = 21152  # samples in a frame of the 27 MS/s mode
DRONE = bytes.fromhex("57427505d600")


def packet(kind, payload=b"", flags=0):
    return struct.pack("<4sHHI", b"TGIQ", kind, flags, len(payload)) + payload


def info(mode, rate=27000000, format=9):
    return struct.pack("<IIIIIiIIII8s16s", 1, mode, rate, format, 5806, 0, 0, 15, 0, 0, b"R5", b"zv902")


def six_bit(x, shift=2):
    """27 MS/s samples as payload bytes, 6+6 bits each: I first, least significant bits first."""
    i = np.clip(np.floor(x.real / 2**shift), -32, 31).astype(int) & 63
    q = np.clip(np.floor(x.imag / 2**shift), -32, 31).astype(int) & 63
    w = (i | q << 6).reshape(-1, 2)
    w = w[:, 0] | w[:, 1] << 12
    return np.column_stack([w & 255, w >> 8 & 255, w >> 16]).astype(np.uint8).tobytes()


def frames(x, first_seq=0, size=FRAME):
    """Radio frames of 27 MS/s samples."""
    x = np.concatenate([x, np.zeros(-len(x) % size)])
    return [struct.pack("<4sHBBHHI", b"IQP1", (first_seq + n) & 0xFFFF, 9, 2, size, 0, 0) + six_bit(x[at:at + size])
            for n, at in enumerate(range(0, len(x), size))]


def on_air(psdus, gap=600, seed=1, ending=20000):
    """The packets one after another at 27 MS/s, with noise, its centre 0.5 MHz low as on channel R5."""
    silence = np.zeros((2, gap))
    sent = np.concatenate([np.hstack([ht_tx.packet(p, use_ldpc=True, stbc=True), silence]) for p in psdus], axis=1)
    x = ht_tx.through_air(sent, PATHS, 25, cfo_hz=20e3, pad=3000, seed=seed)
    x = np.concatenate([x, np.zeros(ending)])
    x = np.concatenate([x, np.zeros(-len(x) % 80)])
    spectrum, n = np.fft.fft(x), len(x)
    wide = np.zeros(n // 20 * 27, complex)
    wide[:n // 2], wide[-(n - n // 2):] = spectrum[:n // 2], spectrum[n // 2:]
    x = np.fft.ifft(wide) * np.exp(-2j * np.pi * 0.5e6 / 27e6 * np.arange(len(wide)))
    x *= 100 / np.abs(x).max()
    rng = np.random.default_rng(seed)
    return x + rng.normal(size=len(x)) + 1j * rng.normal(size=len(x))


def video(number, size=1405):
    """A packet of the drone with that sequence number."""
    body = bytearray(frame(size, seed=number)[:-4])
    body[:2], body[10:16], body[22:24] = b"\x88\x00", DRONE, struct.pack("<H", (number & 4095) << 4)
    return coding.append_fcs(bytes(body))


class Server(threading.Thread):
    """Sends `data` once the client has asked for the samples, a frame every `pace` seconds. Like the goggles' radio, it does not survive a change of mode."""

    def __init__(self, data, ending=None, stat=None, pace=0, ring=None):
        super().__init__(daemon=True)
        self.ring, self.longest = ring, 0
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        self.data, self.ending, self.stat, self.pace = data, ending, stat, pace
        self.commands = []
        self.start()

    def read_command(self, c):
        head = c.recv(12, socket.MSG_WAITALL)
        if len(head) < 12:
            return None
        magic, kind, _, size = struct.unpack("<4sHHI", head)
        assert magic == b"TGIQ"
        self.commands.append((kind, c.recv(size, socket.MSG_WAITALL) if size else b""))
        return kind

    def run(self):
        with self.listener:
            c, _ = self.listener.accept()
        with c:
            c.sendall(packet(HELLO, info(0)) + packet(SESSION, bytes(32)))
            while (kind := self.read_command(c)) != QUIET:
                if kind is None:
                    return
                if kind == MODE:
                    while self.read_command(c) is not None:
                        pass
                    return
                c.sendall(packet(INFO, info(0)))
            try:
                if not self.ring:
                    c.sendall(packet(IQ, bytes(16 + FRAME * 3 // 2)))  # OpenOFDM's first one was never filled in
                begin = time.monotonic()
                for n, f in enumerate(self.data):
                    while self.pace and time.monotonic() < begin + n * self.pace:
                        time.sleep(0.002)
                    before = time.monotonic()
                    if self.ring:
                        self.ring.write(f)
                    else:
                        c.sendall(packet(IQ, f))
                    self.longest = max(self.longest, time.monotonic() - before)
                    if self.stat and n == len(self.data) // 2:
                        c.sendall(packet(STAT, self.stat))
                if self.ending == "close":
                    return
                while self.read_command(c) is not None:
                    pass
            except OSError:
                pass


class Ring:
    """The samples' way without the socket, as native/radio.patch has it: a head, then `slots` places with a length and a frame."""

    def __init__(self, slots=512, room=32768):
        self.file = tempfile.TemporaryFile()
        self.file.truncate(4096 + slots * (4 + room))
        self.map = mmap.mmap(self.file.fileno(), 0)
        self.slots, self.size, self.written = slots, 4 + room, 0
        self.map[:16] = struct.pack("<4I", 0x3152564C, self.size, slots, 0)

    def write(self, frame):
        at = 4096 + self.written % self.slots * self.size
        self.map[at:at + 4 + len(frame)] = struct.pack("<I", len(frame)) + frame
        self.written += 1
        self.map[12:16] = struct.pack("<I", self.written)


class Live(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.program = Path(cls.dir.name) / "rxlive"
        subprocess.run([NATIVE / "build.sh", cls.program, "rxlive"], check=True)

    def run_live(self, server, *options, seconds=1):
        out = Path(self.dir.name) / "packets.bin"
        out.unlink(missing_ok=True)
        ring = server.ring and server.ring.file.fileno()
        done = subprocess.run([self.program, "-p", str(server.port), "-t", str(seconds), "-o", out, *options],
                              capture_output=True, text=True, timeout=30, pass_fds=[ring] if ring else [],
                              env={**os.environ, **({"LIVEVIDEO_RING": str(ring)} if ring else {})})
        server.join(5)
        raw, at, packets = out.read_bytes() if out.exists() else b"", 0, []
        while at < len(raw):
            _, _, length, _, _, _, status = struct.unpack_from("<QfHBBBBxx", raw, at)
            at += 20
            self.assertEqual(status, 0)
            packets.append(raw[at:at + length])
            at += length
        return done, packets

    def summary(self, done):
        """The numbers of the last line, by name."""
        return {k: float(v) for k, v in re.findall(r"(\w+)=([\d.]+)", done.stdout.strip().splitlines()[-1])}

    def test_every_packet_once_and_in_order_whatever_the_number_of_threads(self):
        psdus = [video(n, size) for n, size in enumerate([1405, 200, 1405, 60, 700] * 8)]
        data = frames(on_air(psdus))
        for workers in (1, 2, 4):
            with self.subTest(workers=workers):
                server = Server(data)
                done, packets = self.run_live(server, "-w", str(workers))
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertEqual(packets, psdus)
                got = self.summary(done)
                self.assertEqual((got["good"], got["drone"], got["missing"]), (40, 40, 0))
                self.assertEqual((got["radio_lost"], got["dropped"]), (0, 0))

    def test_asks_only_for_the_samples_and_says_goodbye(self):
        server = Server(frames(on_air([video(0)])))
        self.run_live(server)
        self.assertEqual(server.commands, [(QUIET, struct.pack("<I", 2)), (BYE, b"")])

    def test_sets_the_gain_only_when_told(self):
        server = Server(frames(on_air([video(0)])))
        self.run_live(server, "-g", "-12")
        self.assertEqual(server.commands[:2], [(GAIN, struct.pack("<iI", -12, 0)), (QUIET, struct.pack("<I", 2))])

    def test_counts_packets_the_drone_sent_but_we_did_not_get(self):
        server = Server(frames(on_air([video(n) for n in (4093, 4094, 1, 2, 5)])))
        done, packets = self.run_live(server)
        self.assertEqual(len(packets), 5)
        self.assertEqual(self.summary(done)["missing"], 4)

    def test_missing_frames_keep_the_time_and_are_counted(self):
        data = frames(on_air([video(n) for n in range(30)]), first_seq=65530)
        del data[20:23]
        server = Server(data)
        done, packets = self.run_live(server)
        self.assertEqual(self.summary(done)["dropped"], 3 * FRAME)
        self.assertGreater(len(packets), 24)
        self.assertEqual(packets, [p for p in [video(n) for n in range(30)] if p in packets])

    def test_a_leaked_carrier_between_packets_hides_none_and_is_not_searched(self):
        """The drone's radio leaks its carrier all the time, some 20 dB below its packets and well above the noise."""
        psdus = [video(n, 700) for n in range(12)]
        x = on_air(psdus, gap=40000)
        x += 10 * np.exp(2j * np.pi * -0.45e6 / 27e6 * np.arange(len(x)))
        done, packets = self.run_live(Server(frames(x)))
        self.assertEqual(packets, psdus)
        self.assertLess(int(re.search(r"(\d+) looks", done.stdout)[1]), 100)

    def test_a_packet_with_a_hole_is_given_up_and_the_next_one_found(self):
        psdus = [video(n) for n in range(9)]
        data = frames(on_air(psdus, gap=4000), size=4000)
        del data[40]
        done, packets = self.run_live(Server(data))
        self.assertEqual(len(packets), 8)
        self.assertEqual(packets, [p for p in psdus if p in packets])
        got = self.summary(done)
        self.assertEqual((got["bad"], got["missing"]), (0, 1))

    def test_a_stream_that_starts_again_is_no_long_gap(self):
        server = Server(frames(on_air([video(1)]), first_seq=100) + frames(on_air([video(2)]), first_seq=40000))
        done, packets = self.run_live(server)
        self.assertEqual(packets, [video(1), video(2)])
        self.assertEqual(self.summary(done)["restarts"], 1)

    def test_reports_what_the_radio_lost(self):
        data = frames(on_air([video(n) for n in range(6)]))
        data[-1] = data[-1][:12] + struct.pack("<I", 1234) + data[-1][16:]
        done, _ = self.run_live(Server(data))
        self.assertEqual(self.summary(done)["radio_lost"], 1234)

    def test_a_drone_that_fills_65_percent_of_the_air(self):
        """The most mabur allows itself. Half that is what the first live tests on the goggles had."""
        psdus = [video(n) for n in range(100)]
        length = ht_tx.packet(psdus[0], use_ldpc=True, stbc=True).shape[1]
        air = on_air(psdus, gap=round(length * 0.35 / 0.65), ending=0)
        data = frames(air)
        self.assertAlmostEqual(100 * length / 20e6 / (len(air) / 27e6), 0.65, delta=0.02)
        done, packets = self.run_live(Server(data, pace=FRAME / 27e6))
        self.assertEqual(packets, psdus)
        got = self.summary(done)
        self.assertEqual((got["missing"], got["dropped"], got["given_up"]), (0, 0, 0))
        print("\n65% on air:", done.stdout.strip().splitlines()[-2], "| cores", got["cores"])

    def test_tells_which_programs_keep_the_cores_busy(self):
        """In a folder that looks like /proc; the times in it change while it runs"""
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)

            def write(interrupts, **ticks):
                (root / "stat").write_text(f"cpu  0 0 0 0 0 {interrupts} {interrupts} 0 0 0\n")
                for pid, (name, t) in enumerate(ticks.items(), 7):
                    (root / str(pid)).mkdir(exist_ok=True)
                    fields = f"{pid} ({name.replace('_', ' ) ')}) S " + "0 " * 10 + f"{t} {t} " + "0 " * 9
                    (root / str(pid) / "stat").write_text(fields)
            write(0, dji_ui=1000, adbd=5, sleeper=100000)
            os.environ["LIVEVIDEO_PROC"] = d
            self.addCleanup(os.environ.pop, "LIVEVIDEO_PROC", None)
            changed = threading.Timer(0.9, write, [50], {"dji_ui": 1200, "adbd": 25, "sleeper": 100000})
            changed.start()
            done, _ = self.run_live(Server(frames(on_air([video(i) for i in range(4)]))), seconds=2)
            changed.join()
        line = next(x for x in done.stdout.splitlines() if x.startswith("busiest: "))
        found = dict((n, float(v)) for n, v in re.findall(r"([^,:]+) ([\d.]+)(?:,|$)", line.removeprefix("busiest: ")))
        names = [n.strip() for n in found]
        self.assertEqual(names, ["dji ) ui", "interrupts", "adbd"])
        values = list(found.values())
        self.assertAlmostEqual(values[0] / values[2], 10, delta=2.5)

    def test_samples_from_the_ring(self):
        psdus = [video(n, size) for n, size in enumerate([1405, 200, 1405, 60, 700] * 8)]
        data = frames(on_air(psdus))
        server = Server(data, pace=0.001, ring=Ring())
        done, packets = self.run_live(server, seconds=2)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(packets, psdus)
        self.assertEqual(self.summary(done)["dropped"], 0)
        self.assertEqual(server.commands, [(QUIET, struct.pack("<I", 3)), (BYE, b"")])

    def test_a_ring_that_overtakes_us_is_a_counted_gap(self):
        """With 8 places and all frames at once most are overwritten before they are read."""
        sent = [video(n) for n in range(40)]
        data = frames(on_air(sent, gap=6000))
        for pace in (0, 0.0001):
            done, packets = self.run_live(Server(data, pace=pace, ring=Ring(slots=8)), seconds=2)
            self.assertEqual(done.returncode, 0, done.stderr)
            got = [sent.index(p) for p in packets]
            self.assertEqual(got, sorted(set(got)))
            self.assertEqual(self.summary(done)["restarts"], 0)
            if pace:  # otherwise only the end is there when the first look comes
                self.assertGreater(self.summary(done)["dropped"], 0)

    def test_a_ring_nobody_fills_in_is_not_used(self):
        ring = Ring()
        ring.map[:16] = bytes(16)
        server = Server(frames(on_air([video(0)])), ring=ring)
        server.ring = None
        out = subprocess.run([self.program, "-p", str(server.port), "-t", "1"], capture_output=True, text=True, timeout=30,
                             pass_fds=[ring.file.fileno()], env={**os.environ, "LIVEVIDEO_RING": str(ring.file.fileno())})
        self.assertEqual(self.summary(out)["good"], 1)

    def test_a_slow_look_at_the_programs_holds_up_no_samples(self):
        with tempfile.TemporaryDirectory() as d:
            os.mkfifo(Path(d) / "stat")  # reading it waits until somebody writes
            os.environ["LIVEVIDEO_PROC"] = d
            self.addCleanup(os.environ.pop, "LIVEVIDEO_PROC", None)

            def write():
                for _ in range(2):
                    with open(Path(d) / "stat", "w") as f:  # waits until it is being read
                        time.sleep(0.6)
                        f.write("cpu  0 0 0 0 0 0 0 0 0 0\n")
                    time.sleep(0.1)
            threading.Thread(target=write, daemon=True).start()
            data = frames(on_air([video(n) for n in range(60)], gap=6000))
            server = Server(data, pace=0.001)
            done, packets = self.run_live(server, seconds=2)
        self.assertEqual(len(packets), 60)
        self.assertLess(server.longest, 0.3)

    def test_ends_by_itself_when_the_server_goes(self):
        started = time.monotonic()
        done, packets = self.run_live(Server(frames(on_air([video(0)])), ending="close"), seconds=20)
        self.assertLess(time.monotonic() - started, 5)
        self.assertEqual((done.returncode, packets), (1, [video(0)]))
        self.assertIn("closed", done.stderr)

    def test_refuses_a_format_it_cannot_read(self):
        done, _ = self.run_live(Server([struct.pack("<4sHBBHHI", b"IQP1", 0, 4, 2, 100, 0, 0) + bytes(800)]))
        self.assertEqual(done.returncode, 1)
        self.assertIn("format 4", done.stderr)

    def test_says_when_nothing_listens(self):
        with socket.create_server(("127.0.0.1", 0)) as s:
            port = s.getsockname()[1]
        done = subprocess.run([self.program, "-p", str(port)], capture_output=True, text=True, timeout=10)
        self.assertEqual(done.returncode, 1)
        self.assertIn("IQ stream", done.stderr)


if __name__ == "__main__":
    unittest.main()
