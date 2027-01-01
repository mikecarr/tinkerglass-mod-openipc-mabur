#!/usr/bin/env python3
"""Takes one size out of mabur's display font: stats_font.py gs_osd.gfont OUTPUT [SIZE]
The font (JetBrains Mono with Material Design icons) belongs to mabur-ground, where tools/msp/gen_gsfont.py describes the format. It is taken from there
when building, and is not in this project."""
import struct, sys


def one_size(font, size):
    magic, version, sizes = struct.unpack_from("<3I", font)
    if (magic, version) != (0x544E4647, 1):
        raise SystemExit("not a font of mabur's")
    for i in range(sizes):
        *head, at = struct.unpack_from("<7IQ", font, 32 + 36 * i)
        if head[0] == size:
            length = head[5] * (4 + 2 * head[1] * head[2])
            return font[:8] + struct.pack("<6I", 1, *[0] * 5) + struct.pack("<7IQ", *head, 32 + 36) + font[at:at + length]
    raise SystemExit(f"the font does not have size {size}")


if __name__ == "__main__":
    with open(sys.argv[1], "rb") as f:
        small = one_size(f.read(), int(sys.argv[3]) if len(sys.argv) > 3 else 32)
    with open(sys.argv[2], "wb") as f:
        f.write(small)
