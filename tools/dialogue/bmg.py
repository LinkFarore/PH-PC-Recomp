"""BMG message files (Phantom Hourglass) and the NDS file system, read from the
user's ROM. Shared by dlgtool.py; nothing here contains game text."""
from __future__ import annotations

import re
import struct
import zlib
from pathlib import Path


def rom_files(rom: Path) -> dict[str, bytes]:
    """path -> bytes for every file in the ROM's NitroFS."""
    d = rom.read_bytes()
    fnt_off, fnt_len, fat_off, fat_len = struct.unpack_from("<IIII", d, 0x40)
    out: dict[str, bytes] = {}

    def walk(dir_id: int, prefix: str):
        ent = fnt_off + 8 * (dir_id & 0xFFF)
        sub_off, first_id = struct.unpack_from("<IH", d, ent)
        p, fid = fnt_off + sub_off, first_id
        while True:
            t = d[p]; p += 1
            if t == 0:
                break
            n = t & 0x7F
            name = d[p:p + n].decode("latin-1"); p += n
            if t & 0x80:
                sub = struct.unpack_from("<H", d, p)[0]; p += 2
                walk(sub, prefix + name + "/")
            else:
                a, b = struct.unpack_from("<II", d, fat_off + 8 * fid)
                out[prefix + name] = d[a:b]
                fid += 1

    walk(0xF000, "")
    return out


def parse(data: bytes) -> list[str]:
    """Messages as text; control codes become {hex} (the bytes after 0x1A, len)."""
    assert data[:8] == b"MESGbmg1"
    nsec = struct.unpack_from("<I", data, 0xC)[0]
    o, inf, dat = 0x20, None, None
    for _ in range(nsec):
        tag = data[o:o + 4]; sz = struct.unpack_from("<I", data, o + 4)[0]
        if tag == b"INF1": inf = o
        if tag == b"DAT1": dat = o
        o += sz
    n, esz = struct.unpack_from("<HH", data, inf + 8)
    msgs = []
    for i in range(n):
        off = struct.unpack_from("<I", data, inf + 0x10 + i * esz)[0] & ~1   # (Spirit Tracks: bit 0 is a flag)
        p, out = dat + 8 + off, []
        while True:
            c = struct.unpack_from("<H", data, p)[0]
            if c == 0:
                break
            if c == 0x1A:
                ln = data[p + 2]
                out.append("{" + data[p + 2:p + ln].hex() + "}")   # includes the length byte
                p += (max(ln, 4) + 1) & ~1
                continue
            out.append(chr(c)); p += 2
        msgs.append("".join(out))
    return msgs


def pages(msg: str) -> list[str]:
    """The message box shows three lines per page."""
    lines = msg.split("\n")
    return ["\n".join(lines[i:i + 3]) for i in range(0, len(lines), 3)]


def crc(text: str) -> str:
    return f"{zlib.crc32(text.encode('utf-16-le')) & 0xFFFFFFFF:08x}"


CODE = re.compile(r"\{([0-9a-f]+)\}")
