"""The ARM7 code a run executed (PH_A7PROF=FILE, runtime/src/arm7.c) -> the list of blocks the ARM7 is compiled from.

    python3 tools/arm7prof.py PROFILE ARM7BIN LAYOUT OUT [--add OLD_LIST]

PROFILE: one byte per halfword of the ARM7's code areas (1 an ARM instruction starts here, 2 a Thumb one, 4 reached by a
jump); several runs add to one file. ARM7BIN: the ROM's ARM7 program (extract/<version>/arm7/arm7.bin), read here only to
find where blocks end. LAYOUT: where the ARM7 program sits in memory (recomp/arm7_layout_<game>.txt). OUT: one line per
block, "ADDRESS a|t STEPS": its start, ARM or Thumb, and how many instructions (a Thumb BL's two halves are one step).

A block runs from a place a jump reached (or the first instruction after code that didn't run) up to and including the
first instruction that may change the PC (branches, BX, loads into the PC, data processing into the PC, SWI, POP {pc}), at most
48 instructions, and only over instructions the run executed. Only addresses and counts are written: no code.
"""
from __future__ import annotations

import sys
from pathlib import Path

BIOS, MAIN, WRAM = 0x4000, 0x80000, 0x18000
MAXLEN = 48


def areas():
    return [(0x02380000, BIOS, MAIN), (0x037F8000, BIOS + MAIN, WRAM)]   # (the BIOS is the player's: never compiled)


def load_layout(path: Path):
    out = []
    for line in path.read_text().splitlines():
        line = line.split("#")[0].split()
        if len(line) == 3:
            out.append((int(line[0], 16), int(line[1], 16), int(line[2], 16)))
    return out


class Code:
    def __init__(self, binary: bytes, layout):
        self.b, self.lay = binary, layout

    def off(self, a: int) -> int | None:
        for dst, src, n in self.lay:
            if dst <= a < dst + n:
                return src + a - dst
        return None

    def u16(self, a):
        o = self.off(a)
        return None if o is None or o + 2 > len(self.b) else int.from_bytes(self.b[o:o + 2], "little")

    def u32(self, a):
        o = self.off(a)
        return None if o is None or o + 4 > len(self.b) else int.from_bytes(self.b[o:o + 4], "little")


def arm_ends(i: int) -> bool:
    """an ARM instruction that may write the PC (or leave for the BIOS)"""
    cond, bits = i >> 28, (i >> 25) & 7
    if cond == 0xF:
        return True
    if bits == 5 or bits == 7:                          # B / BL; SWI and coprocessor
        return True
    if (i & 0x0FFFFFF0) == 0x012FFF10:                  # BX
        return True
    if bits == 4:                                       # LDM / STM: LDM with the PC
        return bool(i & (1 << 20)) and bool(i & 0x8000)
    if bits in (2, 3):                                  # LDR / STR
        return bool(i & (1 << 20)) and ((i >> 12) & 15) == 15
    if bits in (0, 1):
        if bits == 0 and (i & 0x90) == 0x90 and (i & 0x60):   # halfword / signed loads
            return bool(i & (1 << 20)) and ((i >> 12) & 15) == 15
        if bits == 0 and (i & 0xF0) == 0x90:            # multiplies, SWP: rd fields could be 15
            return ((i >> 12) & 15) == 15 or ((i >> 16) & 15) == 15
        if (i & 0x01900000) == 0x01000000:              # MRS / MSR (no PC)
            return ((i >> 12) & 15) == 15 and (i & 0x0FBF0FFF) == 0x010F0000
        op = (i >> 21) & 15
        return op not in (8, 9, 10, 11) and ((i >> 12) & 15) == 15
    return True


def thumb_ends(i: int, nx: int | None) -> tuple[bool, int]:
    """(may write the PC, its size in bytes)"""
    if (i & 0xF800) == 0xF000 and nx is not None and (nx & 0xF800) == 0xF800:
        return True, 4                                  # BL pair: one step
    if (i & 0xF000) == 0xD000 or (i & 0xF800) == 0xE000 or (i & 0xF000) == 0xF000:
        return True, 2                                  # Bcond / SWI, B, lone BL halves
    if (i & 0xFF00) == 0x4700:                          # BX / BLX
        return True, 2
    if (i & 0xFC00) == 0x4400 and (i & 0x0300) != 0x0300:   # ADD / CMP / MOV with high registers: into the PC?
        rd = (i & 7) | ((i >> 4) & 8)
        return rd == 15 and (i & 0x0300) != 0x0100, 2
    if (i & 0xFF00) == 0xBD00:                          # POP {..., pc}
        return True, 2
    return False, 2


def build(prof: bytes, code: Code):
    blocks = []
    for base, start, size in areas():
        flags = prof[start // 2:(start + size) // 2]
        def fl(a):
            k = (a - base) // 2
            return flags[k] if 0 <= k < len(flags) else 0
        a, end = base, base + size
        after = set()                                   # (just after a block's last instruction: a branch not taken
                                                        # goes on there, so a block starts there too)
        while a < end:
            f = fl(a)
            if not f & 3:
                a += 2; continue
            thumb = bool(f & 2) and not f & 1
            n, p, ends = 0, a, False
            while n < MAXLEN:
                if n and not fl(p) & (2 if thumb else 1):
                    break                               # (this wasn't run; another block may start inside this one:
                                                        # blocks overlap, each runs on to the next jump)
                if thumb:
                    i = code.u16(p)
                    if i is None:
                        break
                    ends, sz = thumb_ends(i, code.u16(p + 2))
                else:
                    i = code.u32(p)
                    if i is None:
                        break
                    ends, sz = arm_ends(i), 4
                n += 1; p += sz
                if ends:
                    break
            if n:
                blocks.append((a, thumb, n))
                if ends or n == MAXLEN:
                    after.add(p)
            a += 2
            while a < end and not (fl(a) & 3 and (fl(a) & 4 or a in after or not fl(a - (2 if thumb else 4)) & 3)):
                a += 2                                  # (on to the next place a block starts: a jump's target, or code
                                                        # after code that didn't run)
    return blocks


def main():
    args = sys.argv[1:]
    old = None
    if "--add" in args:
        k = args.index("--add"); old = args[k + 1]; del args[k:k + 2]
    prof_p, bin_p, lay_p, out_p = map(Path, args)
    prof = prof_p.read_bytes()
    assert prof[:4] == b"A7P1", "not an ARM7 profile"
    prof = bytearray(prof[4:])
    code = Code(bin_p.read_bytes(), load_layout(lay_p))
    if old:   # (keep what an earlier list had: runs add up)
        def mark(a, v):
            for base, start, size in areas():
                if base <= a < base + size:
                    prof[(start + a - base) // 2] |= v
        for line in Path(old).read_text().splitlines():
            w = line.split("#")[0].split()
            if len(w) != 3:
                continue
            a, th, n = int(w[0], 16), w[1] == "t", int(w[2])
            mark(a, 4)
            for _ in range(n):
                mark(a, 2 if th else 1)
                a += thumb_ends(code.u16(a) or 0, code.u16(a + 2))[1] if th else 4
    blocks = build(bytes(prof), code)
    n = sum(b[2] for b in blocks)
    with open(out_p, "w") as f:
        f.write("# The ARM7's compiled blocks (tools/arm7prof.py from PH_A7PROF runs): ADDRESS a|t STEPS. Addresses only.\n")
        for a, th, k in blocks:
            f.write(f"{a:08x} {'t' if th else 'a'} {k}\n")
    print(f"{len(blocks)} blocks, {n} instructions")


if __name__ == "__main__":
    main()
