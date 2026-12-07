#!/usr/bin/env python3
"""The program's icon from YOUR ROM: the DS menu icon in the ROM's banner (32 x 32, 16 colours),
written as a Windows .ico (32, 64, 128 and 256 pixels, enlarged with hard edges) for the
exe's resources. Pure Python, no packages.

    python3 tools/make_icon.py game.nds out.ico

The icon is the game's own picture, so the .ico is made at build time and never committed.
"""
import struct
import sys
import zlib


def banner_icon(rom: bytes) -> list[list[tuple[int, int, int, int]]]:
    off = struct.unpack_from("<I", rom, 0x68)[0]
    if not off or off + 0x240 > len(rom):
        raise SystemExit("no banner in this ROM")
    bits = rom[off + 0x20: off + 0x220]
    pal = struct.unpack_from("<16H", rom, off + 0x220)
    cols = []
    for i, c in enumerate(pal):
        r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
        cols.append(((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2), 0 if i == 0 else 255))
    px = [[cols[0]] * 32 for _ in range(32)]
    for t in range(16):                       # 4 x 4 tiles of 8 x 8, 4 bits a pixel
        tx, ty = t % 4, t // 4
        for i in range(32):
            v = bits[t * 32 + i]
            y, x = i // 4, (i % 4) * 2
            px[ty * 8 + y][tx * 8 + x] = cols[v & 15]
            px[ty * 8 + y][tx * 8 + x + 1] = cols[v >> 4]
    return px


def png(px, n: int) -> bytes:
    s = n // 32
    raw = b"".join(b"\0" + b"".join(bytes(px[y // s][x // s]) for x in range(n)) for y in range(n))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def ico(px) -> bytes:
    sizes = [32, 64, 128, 256]
    imgs = [png(px, n) for n in sizes]
    out = struct.pack("<HHH", 0, 1, len(sizes))
    at = 6 + 16 * len(sizes)
    for n, im in zip(sizes, imgs):
        out += struct.pack("<BBBBHHII", n % 256, n % 256, 0, 0, 1, 32, len(im), at)
        at += len(im)
    return out + b"".join(imgs)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    rom = open(sys.argv[1], "rb").read()
    open(sys.argv[2], "wb").write(ico(banner_icon(rom)))
    print("wrote", sys.argv[2])
