"""native/osd.c: the OSD's characters to the card that tinkerglass shows. The font is read here a second time, independently."""
import fcntl
import os
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).parent.parent
FONTS = ROOT / "native" / "fonts"


def unpack(data, want):
    """The font's compression: GIF's, in words of 32 bits."""
    at, out = 0, bytearray()
    raw = np.unpackbits(np.frombuffer(data, np.uint8), bitorder="little")
    table, width, before = {}, 9, None
    while len(out) < want:
        code = int(raw[at:at + width] @ (1 << np.arange(width)))
        at += width
        if code == 0x101:
            break
        if code == 0x100:
            table, width, before = {i: bytes([i]) for i in range(256)}, 9, None
            free = 0x102
            continue
        text = table[code] if code in table else before + before[:1]
        out += text
        if before is not None and free < 4096:
            table[free] = before + text[:1]
            free += 1
            if free == 1 << width and width < 12:
                width += 1
        before = text
    return bytes(out)


def sheet(file, name):
    b = (FONTS / file).read_bytes()
    count = struct.unpack_from("<H", b, 6)[0]
    heads = [struct.unpack_from("<32s6HI", b, 8 + 64 * i) for i in range(count)]
    ends = [h[7] for h in heads[1:]] + [len(b)]
    h, end = next((h, e) for h, e in zip(heads, ends) if h[0].rstrip(b"\0").decode() == name)
    return np.frombuffer(unpack(b[h[7]:end], h[3] * h[4] * 4), np.uint8).reshape(h[4], h[3], 4), h[1], h[2]


def glyph(name, code):
    """As it has to be in the card: blue, green, red, alpha, premultiplied"""
    text = 0x20 <= code < 0x60
    pixels, w, h = sheet("osd-text.dpf" if text else "osd-icons.dpf", name)
    n = code - 0x20 if text else code
    p = pixels[n // 16 * h:(n // 16 + 1) * h, n % 16 * w:(n % 16 + 1) * w].astype(int)
    p = np.concatenate([(p[..., 2::-1] * p[..., 3:] + 127) // 255, p[..., 3:]], axis=2)
    return p.astype(np.uint8)


class Osd(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.program = Path(cls.dir.name) / "osdtest"
        subprocess.run([ROOT / "native" / "build.sh", cls.program, "osdtest", "-g", "-fsanitize=address,undefined"], check=True)

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = Path(d.name)
        (self.root / "display").mkdir()
        self.card = self.root / "display" / "overlay"

    def run_osd(self, *screens, fonts=FONTS, **env):
        """Each screen: rows, cols and {(row, col): code}. Returns the lines told, and the card at the end."""
        data = b""
        for rows, cols, cells in screens:
            grid = np.zeros((rows, cols), "<u2")
            for at, code in cells.items():
                grid[at] = code
            data += struct.pack("<2i", rows, cols) + grid.tobytes()
        p = subprocess.Popen([self.program, fonts], env=dict(os.environ, TG_RUN_ROOT=str(self.root), **env),
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(lambda: [f.close() for f in (p.stdin, p.stdout, p.stderr)])
        lines = []
        try:
            p.stdin.write(data)
            p.stdin.flush()
            lines = [p.stdout.readline().decode().strip() for _ in screens]
        except BrokenPipeError:
            pass
        card = None
        if self.card.exists():
            raw = self.card.read_bytes()
            if len(raw) > 40:
                head = struct.unpack_from("<2I8i", raw)
                card = np.frombuffer(raw, np.uint8, offset=40).reshape(head[5], head[4], 4)
        p.stdin.close()
        self.code, self.err = p.wait(timeout=20), p.stderr.read().decode()
        return lines, card

    def test_pixels(self):
        for rows, cols, name in ((18, 50, "MxDisplayPortBFHDFont"), (16, 30, "MxDisplayPortBFAutoFont")):
            with self.subTest(name):
                lines, card = self.run_osd((rows, cols, {(3, 7): ord("A"), (rows - 1, cols - 1): 0x91}))
                a, battery = glyph(name, ord("A")), glyph(name, 0x91)
                h, w = a.shape[:2]
                self.assertEqual(lines, [f"0 seq=2 at {(1920 - w * cols) // 2},{(1080 - h * rows) // 2} {w * cols}x{h * rows} "
                                         f"changed {7 * w},{3 * h}-{cols * w},{rows * h}"])
                want = np.zeros_like(card)
                want[3 * h:4 * h, 7 * w:8 * w] = a
                want[-h:, -w:] = battery
                self.assertTrue(a.any() and battery.any() and np.array_equal(card, want))
        self.assertEqual((self.code, self.card.exists()), (0, False))

    def test_only_what_changes_is_drawn(self):
        lines, card = self.run_osd((18, 50, {(1, 1): 65, (2, 2): 66}), (18, 50, {(1, 1): 65, (2, 2): 66}),
                                   (18, 50, {(1, 1): 65, (2, 2): 32}))
        self.assertRegex(lines[1], "seq=2 ")
        self.assertRegex(lines[2], "seq=4 .* changed 72,108-108,162$")
        self.assertFalse(card[108:162].any())
        self.assertTrue(card[54:108].any())

    def test_colours_and_unknown_characters(self):
        _, card = self.run_osd((18, 50, {(1, 1): 0x341, (2, 2): 0xFF}))
        self.assertTrue(np.array_equal(card[54:108, 36:72], glyph("MxDisplayPortBFHDFont", 65)))
        self.assertFalse(card[108:].any())

    def test_a_larger_screen_is_made_to_fit(self):
        lines, card = self.run_osd((18, 50, {(0, 0): 65}), (22, 60, {(21, 59): 65}))
        self.assertIn("at 0,12 1920x1056", lines[1])
        self.assertFalse(card[:-48].any())
        self.assertGreater(card[-48:, -32:, 3].max(), 200)

    def test_rec(self):
        """Where nothing is, at the right if possible; and it stays there"""
        def shown(card, row, col):
            h, w = card.shape[0] // 18, card.shape[1] // 50
            return bool(card[row * h:(row + 1) * h, col * w:(col + 1) * w].any())
        full = {(0, c): 65 for c in range(50)}
        _, card = self.run_osd((18, 50, {}), REC="1")
        self.assertEqual([shown(card, 0, c) for c in range(44, 50)], [False, False, True, True, True, False])
        _, card = self.run_osd((18, 50, full), REC="1")
        self.assertEqual([shown(card, 1, c) for c in range(44, 50)], [False, False, True, True, True, False])
        _, card = self.run_osd((18, 50, full), (18, 50, {}), REC="1")
        self.assertEqual((shown(card, 0, 47), shown(card, 1, 47)), (False, True))
        everywhere = {(r, c): 65 for r in range(18) for c in range(50)}
        self.run_osd((18, 50, everywhere), (3, 3, {}), REC="1")
        self.assertEqual(self.code, 0) # no place: left out

    def test_impossible_size(self):
        lines, _ = self.run_osd((200, 200, {}), (0, 5, {}))
        self.assertEqual([x[:2] for x in lines], ["-1", "-1"])

    def test_no_fonts(self):
        self.run_osd(fonts=self.root)
        self.assertEqual(self.code, 1)
        self.assertIn("no usable font", self.err)

    def test_another_mod_has_the_card(self):
        self.card.write_text("theirs")
        with open(self.root / "display" / "overlay.lock", "w") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            self.run_osd()
        self.assertEqual((self.code, self.card.read_text()), (1, "theirs"))

    def test_a_card_left_by_a_crash_is_replaced(self):
        self.run_osd((18, 50, {(0, 0): 65}), CRASH="1")
        self.assertTrue(self.card.exists())
        lines, _ = self.run_osd((18, 50, {(0, 0): 66}))
        self.assertIn("seq=2", lines[0])
        self.assertFalse(self.card.exists())


if __name__ == "__main__":
    unittest.main()
