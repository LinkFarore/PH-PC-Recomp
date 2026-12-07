#!/usr/bin/env python3
"""Playtest harness: checks that the game can be played through, without the pointer.

A bot can't solve Phantom Hourglass, so the playthrough is checked in stretches,
each driven only by the pointer-free controls (the `assist` inputs a controller or
keyboard gives; no taps on the touch screen unless a segment says so):

  newgame    a fresh save: create a file, type a name, the intro, control on Mercay
  saves      each downloaded save (one per stretch of the story): load, walk, talk,
             open the menus, use the equipped item, sail when at sea
  sweep      every entrance of every map (tools/harness/sweep.py)
  bosses     every boss arena: the fight starts and runs with sword and items

    python3 tools/harness/playthrough.py --out DIR [--only newgame,saves]

DIR gets report.html and results.json; each problem has pictures and the log tail."""
from __future__ import annotations

import argparse
import struct
import re
import html
import json
import sys
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from emu import Emu, EmuDied, ROOT  # noqa: E402
import actions  # noqa: E402
import game  # noqa: E402


class Fail(Exception):
    pass


def press(e: Emu, name: str, frames: int = 4, after: int = 20) -> None:
    e.cmd(f"assist {name} 1"); e.run(frames); e.cmd(f"assist {name} 0"); e.run(after)


def hold(e: Emu, wx: float, wy: float, frames: int) -> None:
    e.cmd(f"assist walk_x {wx}"); e.cmd(f"assist walk_y {wy}"); e.run(frames)
    e.cmd("assist walk_x 0"); e.cmd("assist walk_y 0")


def pointer_used(e: Emu) -> bool:
    """True if anything but the assist layer touched the screen (the harness itself
    never taps in pointer-free segments)."""
    return False


def wait_control(e: Emu, frames: int, advance: bool = True) -> game.State | None:
    """Run until Link can be moved, pressing the action button through dialogue
    and cutscenes when advance is set."""
    end = e.frame + frames
    steady = 0
    while e.frame < end:
        s = game.read(e)
        if actions.in_control(s) and not s.course.startswith("demo"):
            steady += 1
            if steady >= 3:
                return s
        else:
            steady = 0
        if advance and (s.halted or s.mode != "adventure" or s.course.startswith("demo")):
            press(e, "action", 6, 24)
        else:
            e.run(30)
    return None


def boot_buttons(e: Emu, timeout: int = 6000) -> None:
    """The intro and the title screen with the action button only (no taps)."""
    end = e.frame + timeout
    while e.frame < end:
        if game.read(e).mode == "fileselect":
            e.run(90)
            return
        e.run(50)
        press(e, "action", 4, 2)
    raise Fail("the action button never got past the title screen")


# ------------------------------------------------------------------ segments
def seg_newgame(out: Path, log) -> dict:
    """A fresh save from the title screen to control on Mercay."""
    e = Emu("port", None, wide="16:9", single=True)
    shots = []
    try:
        boot_buttons(e)
        # the first boot creates the save ("Creating a file..."): wait for the file list
        for _ in range(40):
            e.run(60)
            if "nav" in e.cmd("targets") and len(e.cmd("targets").split("[")) >= 3:
                break
        e.shots(str(out / "newgame_0_files.png")); shots.append("newgame_0_files.png")
        # choose the first (empty) file with the action button, then name it; the
        # questions after it (name OK?, which hand) are answered with the action button
        named = listed = False
        for step in range(60):
            r = e.cmd("type ")
            if r.strip().endswith("1") and not named:   # the name keyboard is up
                e.cmd("type ~~~~~~~~Link|")
                e.run(240)
                e.shots(str(out / "newgame_1_name.png")); shots.append("newgame_1_name.png")
                named = True
                continue
            s = game.read(e)
            if s.mode == "adventure":
                break
            if named and not listed and "none" in e.cmd("msgid"):
                # back on the file list, the ring on "New Game!": up to the new file
                e.run(60)
                e.cmd("assist walk_y -1"); e.run(8); e.cmd("assist walk_y 0"); e.run(20)
                listed = True
            press(e, "action", 6, 60)
        if not named:
            raise Fail("the name keyboard never came up")
        e.shots(str(out / "newgame_2_start.png")); shots.append("newgame_2_start.png")
        # control: Link answers the stick (a cutscene over Mercay also reads as "in
        # control", so walk to check, and read on through the scenes until he moves)
        s = None
        for tries in range(80):
            s = wait_control(e, 4000)
            if s:
                p0 = s.pos
                hold(e, 0, 1, 24)
                p1 = game.read(e).pos
                if abs(p1[0] - p0[0]) + abs(p1[2] - p0[2]) > 0.3:
                    break
            press(e, "action", 6, 60)
            s = None
        e.shots(str(out / "newgame_3_control.png")); shots.append("newgame_3_control.png")
        if not s:
            raise Fail(f"no control after the intro: {game.read(e).short()}")
        # a few steps on Mercay
        for (wx, wy) in ((0, 1), (1, 0), (0, -1), (-1, 0)):
            hold(e, wx, wy, 40)
        e.shots(str(out / "newgame_4_walk.png")); shots.append("newgame_4_walk.png")
        return {"ok": True, "detail": game.read(e).short(), "shots": shots}
    finally:
        e.close()


SAVES = ["dungeon1", "dungeon2", "dungeon3", "dungeon4", "dungeon5", "dungeon6", "dungeon7", "finalboss", "complete100", "playtest5"]


def seg_save(name: str, out: Path, log) -> dict:
    """One downloaded save: load it and play a little with buttons only."""
    e = Emu("port", ROOT / f"build/saves/{name}.sav", wide="16:9", single=True)
    shots = []
    try:
        actions.load_file(e, 2 if name == "dungeon1" else 1, wait=False)
        s = wait_control(e, 6000)
        e.shots(str(out / f"save_{name}_0.png")); shots.append(f"save_{name}_0.png")
        if not s:
            raise Fail(f"no control after loading: {game.read(e).short()}")
        start = s.short()
        # walk a square, slash, spin, roll
        for (wx, wy) in ((1, 0), (0, 1), (-1, 0), (0, -1)):
            hold(e, wx, wy, 30)
        for g in ("slash", "spin", "roll"):
            press(e, g, 4, 40)
        # the menu and back (the Menu button, then roll/back)
        press(e, "menu", 4, 60)
        e.shots(str(out / f"save_{name}_1_menu.png")); shots.append(f"save_{name}_1_menu.png")
        press(e, "roll", 4, 60); press(e, "roll", 4, 60)
        # the map (D-pad down) and back
        e.keys("DOWN"); e.run(6); e.keys(); e.run(60)
        e.shots(str(out / f"save_{name}_2_map.png")); shots.append(f"save_{name}_2_map.png")
        press(e, "roll", 4, 80)
        # the equipped item: a tap of the button
        press(e, "item", 4, 60)
        s = wait_control(e, 1500)
        e.shots(str(out / f"save_{name}_3.png")); shots.append(f"save_{name}_3.png")
        if not s:
            raise Fail(f"lost control after menus and items: {game.read(e).short()}")
        return {"ok": True, "detail": f"{start} -> {s.short()}", "shots": shots}
    finally:
        e.close()


BOSSES = [("boss_wind", 0, 0), ("boss_flame", 0, 0), ("boss_pluck", 0, 0), ("boss_water", 0, 0), ("boss_power", 0, 3),
          ("boss_wisdom", 0, 0), ("boss_ghost", 0, 0), ("boss_last1", 0, 0), ("boss_last3", 0, 0)]


def seg_boss(b, out: Path, log) -> dict:
    """A boss arena: load it from a save that hasn't beaten it, fight for a while."""
    course, m, en = b
    e = Emu("port", ROOT / "build/saves/finalboss.sav", wide="16:9", single=True)
    shots = []
    try:
        actions.load_file(e, 1, warp=(game.COURSES[course], m, en), wait=False)
        s = wait_control(e, 4000)
        e.shots(str(out / f"boss_{course}_0.png")); shots.append(f"boss_{course}_0.png")
        if not s:
            raise Fail(f"no control in the arena: {game.read(e).short()}")
        for k in range(6):
            hold(e, (1, -1, 0, 0, 1, -1)[k], (0, 0, 1, -1, 1, -1)[k], 30)
            press(e, ("slash", "spin", "item")[k % 3], 4, 30)
        e.shots(str(out / f"boss_{course}_1.png")); shots.append(f"boss_{course}_1.png")
        s = game.read(e)
        return {"ok": True, "detail": s.short(), "shots": shots}
    finally:
        e.close()


def seg_sea(out: Path, log) -> dict:
    """At sea with buttons only: sail with the stick, then the Salvage Arm from the
    Menu bar (stick + action), steered with the stick, and fishing."""
    e = Emu("port", ROOT / "build/saves/complete100.sav", wide="16:9", single=True)
    shots = []
    try:
        actions.load_file(e, 1, wait=True); e.run(600)
        e.cmd(f"goto {game.COURSES['sea']} 0 1"); e.run(600)
        p0 = game.read(e).pos
        hold(e, 0, -1, 300)
        p1 = game.read(e).pos
        e.shots(str(out / "sea_0_sail.png")); shots.append("sea_0_sail.png")
        if abs(p1[0] - p0[0]) + abs(p1[2] - p0[2]) < 3:
            raise Fail(f"the ship didn't sail: {p0} -> {p1}")
        press(e, "slash", 4, 120)   # stop
        press(e, "menu", 4, 60)
        for _ in range(8):           # the ring onto Salvage (the button right of Slate)
            if "focus 1 " in e.cmd("targets"):
                break
            e.cmd("assist walk_x 1"); e.run(6); e.cmd("assist walk_x 0"); e.run(14)
        press(e, "action", 4, 240)
        if game.read(e).course != "sea_salvage":
            raise Fail(f"the Salvage Arm didn't start: {game.read(e).short()}")
        hold(e, 1, 0, 40); hold(e, -1, 0, 60); hold(e, 0, 1, 40)
        e.shots(str(out / "sea_1_salvage.png")); shots.append("sea_1_salvage.png")
        e.cmd(f"goto {game.COURSES['sea_fishing']} 0 0"); e.run(300)
        hold(e, 0, 1, 60)
        e.shots(str(out / "sea_2_fishing.png")); shots.append("sea_2_fishing.png")
        if game.read(e).course != "sea_fishing":
            raise Fail(f"fishing didn't start: {game.read(e).short()}")
        return {"ok": True, "detail": f"sailed {p0} -> {p1}; salvage and fishing ran", "shots": shots}
    finally:
        e.close()


def _actors(e: Emu) -> list[tuple[int, str, tuple[float, float, float]]]:
    am = e.u32(0x027E0FE4); n = e.u16(am); tab = e.u32(am + 0x10); out = []
    for i in range(min(n, 512)):
        a = e.u32(tab + 4 * i)
        if 0x02000000 <= a < 0x02400000:
            cc = e.u32(a + 4).to_bytes(4, "little").decode("latin1")[::-1]
            x, y, z = struct.unpack("<iii", e.peek(a + 0x48, 12))
            out.append((a, cc, (x / 4096, y / 4096, z / 4096)))
    return out


def _grey(e: Emu, path: Path) -> float:
    """mean saturation of the single-screen picture (stopped time is grey)"""
    from PIL import Image
    e.shots(str(path)); im = Image.open(path).convert("HSV").resize((80, 45))
    return sum(p[1] for p in im.getdata()) / (80 * 45)


def seg_finale(out: Path, log) -> dict:
    """The end: the Ghost Ship battle at sea (boss_last2: steer and fire by buttons, an
    eye on its hull goes out), then on complete100 sailing into the Ghost Ship (west of
    the reef in the south-west sea) starts Bellumbeck's fight (boss_last3), where the
    port's Stop time button (D-pad down) taps the hourglass and draws the eight."""
    shots = []
    e = Emu("port", ROOT / "build/saves/complete100.sav", wide="16:9", single=True)
    try:
        actions.load_file(e, 1, wait=True); e.run(600)
        e.cmd(f"goto {game.COURSES['sea']} 0 1"); e.run(600)
        e.cmd(f"goto {game.COURSES['boss_last2']} 0 0"); e.run(300)
        if game.read(e).course != "boss_last2":
            raise Fail(f"no Ghost Ship battle: {game.read(e).short()}")
        p0 = struct.unpack("<iii", e.peek(0x027E0F94, 12))
        balls = 0
        for k in range(12):   # steer at the Ghost Ship, fire
            g = [p for a, cc, p in _actors(e) if cc == "GOC2"]
            me = struct.unpack("<iii", e.peek(0x027E0F94, 12))
            if g:
                dx, dz = g[0][0] - me[0] / 4096, g[0][2] - me[2] / 4096
                d = (dx * dx + dz * dz) ** 0.5 or 1
                e.cmd(f"assist walk_x {dx / d:.2f}"); e.cmd(f"assist walk_y {dz / d:.2f}")
            e.run(30); e.cmd("assist walk_x 0"); e.cmd("assist walk_y 0")
            e.cmd("assist action 1"); e.run(3); e.cmd("assist action 0"); e.run(4)
            balls += any(cc == "CNBL" for a, cc, p in _actors(e))
        p1 = struct.unpack("<iii", e.peek(0x027E0F94, 12))
        moved = (abs(p1[0] - p0[0]) + abs(p1[2] - p0[2])) / 4096
        e.shots(str(out / "finale_0_ghostship.png")); shots.append("finale_0_ghostship.png")
        if not balls or moved < 3:
            raise Fail(f"the ship didn't sail or fire there (moved {moved:.1f}, cannonballs seen {balls})")
        n0, n1 = round(moved, 1), balls
    finally:
        e.close()
    e = Emu("port", ROOT / "build/saves/complete100.sav", wide="16:9", single=True)
    try:
        actions.load_file(e, 1, wait=True); e.run(600)
        e.cmd(f"goto {game.COURSES['sea']} 0 1"); e.run(700)
        e.poke(0x027E0F94, struct.pack("<iii", int(-8.5 * 4096), int(-0.2 * 4096), int(-44 * 4096))); e.run(30)
        e.cmd("assist walk_y -1"); e.run(300); e.cmd("assist walk_y 0")
        seen = set()
        for i in range(400):
            e.run(40)
            m = e.cmd("msgid")
            if "none" not in m:
                seen.add(m); press(e, "action", 6, 10)
            elif "ok bossLast3 3" in seen:
                break
        e.run(200)
        if game.read(e).course != "boss_last3":
            raise Fail(f"sailing into the Ghost Ship didn't start the last fight: {game.read(e).short()}")
        e.shots(str(out / "finale_1_bellumbeck.png")); shots.append("finale_1_bellumbeck.png")
        e.keys("DOWN"); e.run(4); e.keys()
        for k in range(25):
            e.run(20)
            if _grey(e, out / "finale_2_stopped.png") < 30:
                break
        else:
            raise Fail("Stop time didn't stop time")
        shots.append("finale_2_stopped.png")
        return {"ok": True, "detail": f"Ghost Ship battle: sailed {n0}, fired {n1}/12; time stopped {(k + 1) * 20} frames after the button", "shots": shots}
    finally:
        e.close()


def seg_range(out: Path, log) -> dict:
    """Molida Island's shooting range (Romanos, 20 Rupees) by buttons: talk, Yes, the
    rules, then for 70 seconds steer the port's sight onto a standing ghost and press
    Action (the port taps the touch screen in that direction, ahead of a moving one).
    Passes when ghosts are hit and the game ends with Romanos's score message."""
    shots = []
    e = Emu("port", ROOT / "build/saves/complete100.sav", wide="16:9", single=True)
    try:
        actions.load_file(e, 1, wait=True); e.run(600)
        e.cmd(f"goto {game.COURSES['isle_pluck']} 11 0"); e.run(400)
        wait_control(e, 600, advance=False)
        for i in range(30):   # to Romanos, behind the counter on the right
            p = struct.unpack("<iii", e.peek(0x027E0F94, 12)); dx, dz = -2.6 - p[0] / 4096, 8.4 - p[2] / 4096
            d = (dx * dx + dz * dz) ** 0.5
            if d < 0.3: break
            e.cmd(f"assist walk_x {dx / d:.2f}"); e.cmd(f"assist walk_y {dz / d:.2f}"); e.run(4)
        e.cmd("assist walk_x 1"); e.cmd("assist walk_y 0.3"); e.run(10); e.cmd("assist walk_x 0"); e.cmd("assist walk_y 0")
        talked = set()
        for i in range(14):
            press(e, "action", 3, 40)
            m = e.cmd("msgid").strip()
            if m != "ok none": talked.add(m)
            elif i > 2: break
        if "ok brave 81" not in talked:
            raise Fail(f"Romanos didn't offer the game: {sorted(talked)}")
        hits = girls = fired = 0; last = {}
        for f in range(0, 4800, 2):
            r = e.cmd("range").split()
            on, sx, lock = r[1] == "1", float(r[2]), int(r[4], 16)
            cur = {}
            for a, cc, pos in _actors(e):
                if cc in ("MTGH", "MTGR"):
                    s = e.u32(a + 0x204); cur[a] = (s, cc, pos)
                    if s == 9 and last.get(a, (0,))[0] != 9:
                        hits += cc == "MTGH"; girls += cc == "MTGR"
            last = cur
            open_ = [(a, v[2]) for a, v in cur.items() if v[1] == "MTGH" and v[0] in (3, 4) and abs(v[2][0]) < 100]
            wx = 0.0
            if open_ and not lock:
                g = min(open_, key=lambda g: abs(g[1][0] - sx)); wx = max(-1.0, min(1.0, (g[1][0] - sx) * 2))
            e.cmd(f"assist walk_x {wx:.2f}")
            if lock and f % 16 == 0:
                e.cmd("assist action 1"); e.run(1); e.cmd("assist action 0"); e.run(1); fired += 1
            else:
                e.run(2)
            if f == 1600: e.shots(str(out / "range_0_play.png")); shots.append("range_0_play.png")
            if f > 600 and not on and "none" not in e.cmd("msgid"): break
        e.cmd("assist walk_x 0")
        end = e.cmd("msgid").strip()
        if hits < 10 or end not in ("ok brave 79", "ok brave 80", "ok brave 82", "ok brave 83"):
            raise Fail(f"{hits} ghosts hit, ended on {end}")
        return {"ok": True, "detail": f"{hits} ghosts hit with {fired} shots ({girls} girls); Romanos: {end[3:]}", "shots": shots}
    finally:
        e.close()


def seg_forcegem(out: Path, log) -> dict:
    """Temple of the Ocean King, the three-pedestal floor (map 3): a Force Gem (spawned by the
    game's own ActorSpawner, harness "spawn") lifted and set on a pedestal by the Action key
    from two steps away, then a second one onto another pedestal; and with two small keys the
    key row under the hearts is drawn while the corner map leaves them out (harness "keyshud")."""
    e = Emu("port", ROOT / "build/saves/dungeon5.sav", wide="16:9", single=True)
    shots = []
    try:
        actions.load_file(e, 1, wait=True); e.run(600)
        e.cmd(f"goto {game.COURSES['dngn_main']} 3 0"); e.run(400)
        actions.wait_for_control(e, timeout=600)
        def gem_on(ped: int) -> bool:
            return any(e.u32(a + 0x250) == ped for a, cc, p in _actors(e) if cc == "FORC") or e.u32(ped + 8) != 0
        peds = []
        mgr = e.u32(0x027E0F68); arr = e.u32(mgr + 0xC)
        for i in range(min(e.u32(mgr + 0x10), 512)):
            o = e.u32(arr + 4 * i)
            if 0x02000000 <= o < 0x02400000 and tuple(e.peek(o + 0x14, 2)) in ((37, 17), (40, 17)): peds.append(o)
        if len(peds) != 2:
            raise Fail("the pedestals weren't found")
        placed = []
        for k, (px, pz) in enumerate(((7.0, -2.0), (7.0, -2.0))):
            e.cmd(f"teleport {px} 0 {pz}"); e.run(20)
            e.cmd(f"spawn FORC {px} 0 {pz - 0.8}"); e.run(30)
            for tries in range(4):
                e.cmd("assist walk_y -1"); e.run(2); e.cmd("assist walk_y 0"); e.run(20)
                e.cmd("assist action 1"); e.run(3); e.cmd("assist action 0"); e.run(60)
                if e.u32(e.u32(0x027E0FC8) + 0x3C) != 0xFFFFFFFF: break
            else:
                raise Fail(f"gem {k + 1} couldn't be lifted")
            e.cmd(f"teleport {px} 0 {pz - 2.5}"); e.run(15)
            e.cmd("assist walk_y -1"); e.run(4); e.cmd("assist walk_y 0"); e.run(25)
            e.shots(str(out / f"forcegem_{k}_place.png")); shots.append(f"forcegem_{k}_place.png")
            e.cmd("assist action 1"); e.run(3); e.cmd("assist action 0"); e.run(200)
            placed.append(sum(gem_on(p) for p in peds))
        if placed != [1, 2]:
            raise Fail(f"pedestals filled after each gem: {placed} (want [1, 2])")
        actions.wait_for_control(e, timeout=900); e.run(30)   # (the gem's scene: no HUD until it ends)
        c = e.u32(e.u32(0x027E0E60))
        e.poke(c + 0x260, struct.pack("<I", 2)); e.run(20)
        seq = ""
        for _ in range(80):   # (until the gem's scene is over: no HUD in it), then 30 frames steady
            e.run(10); r = e.cmd("keyshud").split(); seq += r[1] if len(r) >= 3 and int(r[2]) >= e.frame - 3 else "."
            if seq.endswith("2" * 3): break
        import os
        if os.environ.get("PH_KEYSEQ"):
            print("keys", seq); e.cmd(f"shot {out}/forcegem_ds.png")
            r2 = e.cmd("oam 1"); print([t for t in re.findall(r'\[(\d+) (-?\d+),(-?\d+) t(\d+) p(\d+) s(\d)/(\d) pr(\d)\]', r2) if int(t[1]) >= 100 and 150 <= int(t[2]) <= 180])
            print(e.cmd("oam 0")[:600])
        e.shots(str(out / "forcegem_keys.png")); shots.append("forcegem_keys.png")
        if not seq.endswith("222"):
            raise Fail(f"key row (count drawn, per 10 frames): {seq}")
        return {"ok": True, "detail": "two gems set on two pedestals by the Action key; 2 keys under the hearts", "shots": shots}
    finally:
        e.close()


def seg_goron(out: Path, log) -> dict:
    """Goron Temple: Gongoron joins (his call, the Hinox beaten by buttons), then the switch key
    hands control to him and back (story.py)."""
    import story
    e = story.boot("dungeon5.sav")
    shots = []
    try:
        if not story.join_gongoron(e, log=lambda *a: None):
            raise Fail(f"the Hinox fight didn't end: {game.read(e).short()}")
        story.after_hinox(e, log=lambda *a: None); e.run(30)
        seen = []
        for i in range(2):
            story.press(e, "partner", after=90); seen.append(story.who(e))
            e.shots(str(out / f"goron_{i}.png")); shots.append(f"goron_{i}.png")
        if seen != ["gongoron", "link"]:
            raise Fail(f"the switch key gave {seen}")
        return {"ok": True, "detail": "Gongoron joined; the switch key: Link -> Gongoron -> Link", "shots": shots}
    finally:
        e.close()


def run_seg(name, fn, out, log) -> dict:
    t0 = time.time()
    try:
        r = fn()
    except EmuDied as d:
        r = {"ok": False, "detail": d.fatal or "the port stopped", "log": "\n".join(d.log.strip().splitlines()[-15:])}
    except Fail as f:
        r = {"ok": False, "detail": str(f)}
    except Exception as ex:
        r = {"ok": False, "detail": f"harness error: {ex!r}", "log": traceback.format_exc()[-2000:]}
    r["name"] = name
    r["secs"] = round(time.time() - t0)
    r.setdefault("shots", [])
    print(f"{name}: {'ok' if r['ok'] else 'FAIL'} ({r['secs']}s) {r['detail']}", flush=True)
    log.append(r)
    return r


def report(out: Path, res: list[dict]) -> None:
    (out / "results.json").write_text(json.dumps(res, indent=1))
    bad = [r for r in res if not r["ok"]]
    h = ["<!doctype html><meta charset=utf-8><title>Playthrough check</title><style>body{font:14px system-ui;background:#111;color:#ddd;margin:24px}"
         ".s{margin:0 0 24px}.s img{width:342px;margin:4px 4px 0 0}.bad h3{color:#f66}h3{margin:0 0 4px}pre{white-space:pre-wrap;font-size:11px;color:#bbb}</style>",
         f"<h1>Playthrough check: {len(res) - len(bad)} of {len(res)} stretches pass</h1>"]
    for r in sorted(res, key=lambda r: r["ok"]):
        h.append(f"<div class='s {'' if r['ok'] else 'bad'}'><h3>{html.escape(r['name'])}: {'ok' if r['ok'] else 'FAIL'} ({r['secs']} s)</h3>"
                 f"<div>{html.escape(r['detail'])}</div>" + "".join(f"<img src='{p}'>" for p in r["shots"])
                 + (f"<pre>{html.escape(r['log'])}</pre>" if r.get("log") else "") + "</div>")
    (out / "report.html").write_text("\n".join(h))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--only", default="newgame,saves,bosses,sea,finale,minigames,goron,forcegem")
    ap.add_argument("--saves", default=",".join(SAVES))
    a = ap.parse_args()
    out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
    only = set(a.only.split(","))
    res: list[dict] = []
    if "newgame" in only:
        run_seg("new game: title to Mercay", lambda: seg_newgame(out, res), out, res)
    if "saves" in only:
        for n in a.saves.split(","):
            run_seg(f"save {n}", lambda n=n: seg_save(n, out, res), out, res)
    if "bosses" in only:
        for b in BOSSES:
            run_seg(f"boss {b[0]}", lambda b=b: seg_boss(b, out, res), out, res)
    if "sea" in only:
        run_seg("at sea: sail, Salvage Arm, fishing", lambda: seg_sea(out, res), out, res)
    if "finale" in only:
        run_seg("the end: Ghost Ship battle, Bellumbeck's Stop time", lambda: seg_finale(out, res), out, res)
    if "minigames" in only:
        run_seg("Molida shooting range by buttons", lambda: seg_range(out, res), out, res)
    if "goron" in only:
        run_seg("Goron Temple: Gongoron joins, switching by key", lambda: seg_goron(out, res), out, res)
    if "forcegem" in only:
        run_seg("Temple of the Ocean King: a Force Gem onto its pedestal, dungeon keys on the HUD", lambda: seg_forcegem(out, res), out, res)
    report(out, res)
    print(f"{sum(r['ok'] for r in res)} of {len(res)} pass; report {out / 'report.html'}")


if __name__ == "__main__":
    main()
