#!/usr/bin/env python3
"""Keep the save states' memory, and the program core's constants, at the same addresses from build to build.

A save state copies the runtime's memory between snap_begin.c and snap_end.c (state.c). It only loads where that
memory sits at the same address, but the linker puts it after the code and constants: a build that only changes the
button layer still grows them and pushes the memory along. The copied memory also holds pointers to the core's
constants (tables of function pointers such as the ARM7's bus, strings), so the section holding the constants must not
move either. So the build links pin.o last, with padding at the end of the code, of the constants and of the
initialised data, and this script sizes the padding until three places land on the addresses tools/layout_pins.txt
fixes for this program:

  Linux (sections .text, .rodata, .data, .bss):   the start of .rodata, snap_data_begin, snap_bss_begin
  Windows (sections .text, .data, .rdata, .bss): snap_data_begin, the start of .rdata, snap_bss_begin

  pin_layout.py <build dir> <exe name> <nm|map>

nm: read the addresses with nm / readelf (Linux); map: from the linker's map file link.map (Windows, the exe is
stripped). The first run for a program with no pins writes them (its addresses plus room to grow). When a build has
grown past the room left, it says so and links without padding: that build's states are its own (say so in its notes).

A line with two addresses (program, snap_data_begin, snap_bss_begin: the format up to 2026-12-15) keeps working as it
did, pinning those two only; its constants can move (a state from an earlier build can then crash on load when the
button layer's constants or data grew past a page). Delete the line to re-pin in the three-address format (that build
breaks carry-over once).
"""
import os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PINS = os.path.join(HERE, "layout_pins.txt")
ROOM_TEXT, ROOM_MID, ROOM_LAST = 0x400000, 0x40000, 0x40000   # room to grow: code 4 MiB (the ARM7's compiled blocks
                                        # may grow as more test runs add to their list); the two data sections 256 KiB each


def read_pins():
    pins = {}
    if os.path.exists(PINS):
        for ln in open(PINS):
            f = ln.split("#")[0].split()
            if len(f) in (3, 4): pins[f[0]] = tuple(int(x, 16) for x in f[1:])
    return pins


def write_pin_c(d, t, m, l, win, legacy):
    """t: code padding; m / l: the padding in the section after the code and in the one before .bss
    (Linux: .rodata then .data; Windows: .data then .rdata). Legacy (two pins): no middle padding."""
    ro, dat = (l, m) if win else (m, l)
    with open(os.path.join(d, "pin.c"), "w") as f:
        f.write("/* made by tools/pin_layout.py: padding that keeps the save states' memory and the core's constants in place */\n")
        f.write(f'__asm__(".text\\n.globl layout_pad_text\\nlayout_pad_text:\\n.skip {t}, 0xCC\\n");\n')
        if legacy:
            if win: f.write(f"__attribute__((used)) const unsigned char layout_pad_b[{l + 1}] = {{1}};\n")
            else:   f.write(f"__attribute__((used)) unsigned char layout_pad_b[{l + 1}] = {{1}};\n")
            return
        f.write(f"__attribute__((used)) const unsigned char layout_pad_ro[{ro + 1}] = {{1}};\n")
        f.write(f"__attribute__((used)) unsigned char layout_pad_data[{dat + 1}] = {{1}};\n")


def addrs(d, exe, how):
    """(first, second, third) places in section order: Linux (.rodata start, snap_data_begin, snap_bss_begin),
    Windows (snap_data_begin, .rdata start, snap_bss_begin)"""
    if how == "nm":
        p = os.path.join(d, exe)
        out = subprocess.run(["nm", p], capture_output=True, text=True).stdout
        get = lambda s: int(re.search(rf"^([0-9a-f]+) \w {s}$", out, re.M).group(1), 16)
        sec = subprocess.run(["readelf", "-SW", p], capture_output=True, text=True).stdout
        ro = int(re.search(r"\s\.rodata\s+\S+\s+([0-9a-f]+)", sec).group(1), 16)
        return ro, get("snap_data_begin"), get("snap_bss_begin")
    out = open(os.path.join(d, "link.map")).read()
    get = lambda s: int(re.search(rf"^\s+0x([0-9a-f]+)\s+_?{s}\s*$", out, re.M).group(1), 16)
    rd = int(re.search(r"^\.rdata\s+0x([0-9a-f]+)", out, re.M).group(1), 16)
    return get("snap_data_begin"), rd, get("snap_bss_begin")


def main():
    d, exe, how = sys.argv[1], sys.argv[2], sys.argv[3]
    win = how == "map"
    key = exe
    pins = read_pins()
    legacy = key in pins and len(pins[key]) == 2
    state = os.path.join(d, "pin.txt")   # (the last sizes, so a rebuild starts close)
    pads = [0, 0, 0]
    if os.path.exists(state):
        v = [int(x) for x in open(state).read().split()]
        if len(v) == 3 and not legacy: pads = v
        elif len(v) == 2 and legacy: pads = [v[0], 0, v[1]]
    make = lambda: subprocess.run(["make", "-C", d, "-s", exe], check=True)
    for it in range(10):
        write_pin_c(d, pads[0], pads[1], pads[2], win, legacy); make()
        p = addrs(d, exe, how)
        if legacy:
            dat, bss = (p[0], p[2]) if win else (p[1], p[2])
            td, tb = pins[key]
            if dat == td and bss == tb:
                open(state, "w").write(f"{pads[0]} {pads[2]}")
                print(f"pin_layout: {exe}: states' memory in place ({td:x} / {tb:x}; padding {pads[0]:#x} + {pads[2]:#x}; "
                      f"old two-address pin: the core's constants may move, delete its line to re-pin)")
                return 0
            na, nb = pads[0] + (td - dat), pads[2] + (tb - bss) - (td - dat)
            if na < 0 or nb < 0: break
            pads = [na, 0, nb]
            continue
        if key not in pins:   # (first build: fix the addresses this one has, plus room)
            if any(pads):
                pads = [0, 0, 0]; continue
            pins[key] = (p[0] + ROOM_TEXT, p[1] + ROOM_TEXT + ROOM_MID, p[2] + ROOM_TEXT + ROOM_MID + ROOM_LAST)
            new = not os.path.exists(PINS) or os.path.getsize(PINS) == 0
            with open(PINS, "a") as f:
                if new:
                    f.write("# where each program keeps the save states' memory and its constants (tools/pin_layout.py): program, then\n"
                            "# Linux: .rodata start, snap_data_begin, snap_bss_begin; Windows: snap_data_begin, .rdata start, snap_bss_begin\n")
                f.write(f"{key} {pins[key][0]:x} {pins[key][1]:x} {pins[key][2]:x}\n")
            print(f"pin_layout: {exe}: pinned at {pins[key][0]:x} / {pins[key][1]:x} / {pins[key][2]:x}")
            continue
        t = pins[key]
        if tuple(p) == t:
            open(state, "w").write(" ".join(str(x) for x in pads))
            print(f"pin_layout: {exe}: states' memory and constants in place ({t[0]:x} / {t[1]:x} / {t[2]:x}; "
                  f"padding {pads[0]:#x} + {pads[1]:#x} + {pads[2]:#x})")
            return 0
        if os.environ.get("PIN_DEBUG"): print("pin it", it, [hex(x) for x in p], [hex(x) for x in t], [hex(x) for x in pads])
        e0, e1, e2 = t[0] - p[0], t[1] - p[1], t[2] - p[2]   # each padding moves its own place and the ones after it
        pads = [pads[0] + e0, pads[1] + e1 - e0, pads[2] + e2 - e1]
        if min(pads) < 0: break
    write_pin_c(d, 0, 0, 0, win, legacy); make(); open(state, "w").write("")
    print(f"pin_layout: WARNING {exe} has outgrown the room in tools/layout_pins.txt (or couldn't be placed): states "
          f"saved by earlier builds won't load in this one (re-pin and say so in the build's notes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
