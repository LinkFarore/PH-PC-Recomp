"""High-level actions: load a file, wait for control, walk, open menus.

Everything here works from game state, not frame counts, so the same script runs
on the port and on the reference even though loads take different times.
"""
from __future__ import annotations

import math
import struct

import game
from emu import Emu


class Stuck(Exception):
    pass


def wait_until(e: Emu, pred, timeout: int, step: int = 4, what: str = "condition"):
    end = e.frame + timeout
    while e.frame < end:
        s = game.read(e)
        if pred(s):
            return s
        e.run(step)
    raise Stuck(f"timed out after {timeout} frames waiting for {what} ({game.read(e).short()})")


def boot_to_file_select(e: Emu, timeout: int = 6000) -> game.State:
    """Tap through the intro and title until the file list is up."""
    end = e.frame + timeout
    while e.frame < end:
        s = game.read(e)
        if s.mode == "fileselect":
            e.run(90)   # let the list slide in
            return game.read(e)
        e.run(56)
        e.tap(128, 96, hold=4, after=0)
    raise Stuck("never reached the file select screen")


SLOT_Y = {1: 63, 2: 121}


def load_file(e: Emu, slot: int = 1, warp: tuple[int, int, int] | None = None, wait: bool = True) -> game.State:
    """Load a save file. With warp=(course, map, entrance) the file's load goes there
    instead of where the file was saved (course numbers: game.COURSES)."""
    boot_to_file_select(e)
    if warp:
        e.cmd("warp " + " ".join(str(v) for v in warp))
    e.tap(128, SLOT_Y[slot], after=90)
    e.tap(210, 170, after=140)   # Start
    e.tap(128, 81, after=10)     # Adventure
    if not wait:                 # cutscenes and set pieces may never hand over control
        e.run(400)
        return game.read(e)
    return wait_for_control(e, timeout=2400)


def in_control(s: game.State) -> bool:
    return (s.mode == "adventure" and s.has_player and not s.halted and bool(s.course)
            and s.bright == 0 and s.pos != (0.0, 0.0, 0.0))


def wait_for_control(e: Emu, timeout: int = 1200) -> game.State:
    """Wait until Link can be moved: adventure mode, a player, nothing halting actors.
    Taps through dialogue (bottom-centre) while waiting."""
    end = e.frame + timeout
    stable = 0
    while e.frame < end:
        s = game.read(e)
        if in_control(s):
            stable += 1
            if stable >= 8:
                return s
            e.run(8)
            continue
        stable = 0
        if s.halted:
            e.tap(128, 170, hold=3, after=12)
        else:
            e.run(8)
    raise Stuck(f"no control after {timeout} frames ({game.read(e).short()})")


def walk(e: Emu, dx: float, dy: float, frames: int, radius: int = 60):
    """Hold the stylus at an offset from Link in screen direction (dx, dy)."""
    n = math.hypot(dx, dy) or 1
    end = e.frame + frames
    lx, ly = 128.0, 96.0
    while e.frame < end:
        t = game.touch_info(e)
        if t and e._touch is not None and t.dist > 1:
            lx, ly = t.link_screen
        e.touch(lx + dx / n * radius, ly + dy / n * radius)
        e.run(4)
    e.untouch()
    e.run(10)


def walk_to(e: Emu, x: float, z: float, timeout: int = 600, near: float = 4.0) -> bool:
    """Walk to world (x, z). Returns True when within `near` units."""
    end = e.frame + timeout
    lx, ly = 128.0, 96.0
    while e.frame < end:
        s = game.read(e)
        ddx, ddz = x - s.pos[0], z - s.pos[2]
        d = math.hypot(ddx, ddz)
        if d < near:
            e.untouch(); e.run(6)
            return True
        t = game.touch_info(e)
        if t and e._touch is not None and t.dist > 1:
            lx, ly = t.link_screen
        r = min(70.0, 20 + d * 6)
        e.touch(lx + ddx / d * r, ly + ddz / d * r)
        e.run(4)
    e.untouch(); e.run(6)
    return False


def open_menu(e: Emu):
    """Tap Menu and wait for the bar to finish sliding in."""
    e.tap(24, 184, after=70)


def close_menu(e: Emu):
    """Close the menu bar with its arrow (far left) and wait for control."""
    for _ in range(3):
        e.tap(6, 184, after=40)
        try:
            return wait_for_control(e, timeout=300)
        except Stuck:
            continue
    return wait_for_control(e, timeout=600)


def actors(e: Emu) -> list[tuple[str, float, float, int]]:
    """Live, visible actors with a hit cylinder: (type, x, z, address)."""
    am = e.u32(0x027E0FE4)
    if not game.in_ram(am):
        return []
    n = e.u16(am); tab = e.u32(am + 0x10)
    out = []
    for i in range(min(n, 256)):
        a = e.u32(tab + 4 * i)
        if not game.in_ram(a):
            continue
        raw = e.peek(a, 0x120)
        if len(raw) < 0x120 or not raw[0x118] or not raw[0x11a]:
            continue
        t = raw[4:8][::-1].decode("latin1")
        x, _, z = struct.unpack_from("<iii", raw, 0x48)
        out.append((t, x / 4096, z / 4096, a))
    return out


def assist_walk_to(e: Emu, x: float, z: float, timeout: int = 600, near: float = 1.2) -> bool:
    """Walk with the pointer-free stick input (assist.c) until within `near` of (x, z)."""
    end = e.frame + timeout
    while e.frame < end:
        s = game.read(e)
        dx, dz = x - s.pos[0], z - s.pos[2]
        d = math.hypot(dx, dz)
        if d < near:
            break
        m = min(1.0, 0.35 + d / 3)
        e.cmd(f"assist walk_x {dx / d * m:.3f}"); e.cmd(f"assist walk_y {dz / d * m:.3f}")
        e.run(4)
    e.cmd("assist walk_x 0"); e.cmd("assist walk_y 0"); e.run(8)
    s = game.read(e)
    return math.hypot(x - s.pos[0], z - s.pos[2]) < near


def assist_press(e: Emu, name: str, after: int = 30):
    e.cmd(f"assist {name} 1"); e.run(2); e.cmd(f"assist {name} 0"); e.run(after)
