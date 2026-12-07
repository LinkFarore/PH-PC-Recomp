#!/usr/bin/env python3
"""Single-screen visual tour: plays every save (and every boss fight) on the port
with --single and saves the composed picture at each checkpoint, labelled with the
layout the compositor chose. Produces one contact sheet per case plus an index.

  tools/harness/single_tour.py [--cases name,...] [--jobs 2] [--out DIR]

Menus are opened through canvas taps (the port's own input mapping), so the
tour also checks that clicks land where the picture shows the buttons.
"""
from __future__ import annotations

import argparse
import html
import json
import math
import random
import sys
import time
import traceback
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).parent))
import actions  # noqa: E402
import game  # noqa: E402
from emu import Emu, ROOT  # noqa: E402

SAVES = ROOT / "build/saves"

# (case id, save, slot, warp course or None, plan)
CASES = [
    ("complete100", "complete100", 1, None, "field"),
    ("dungeon1", "dungeon1", 2, None, "field"),
    ("dungeon2", "dungeon2", 1, None, "field"),
    ("dungeon3", "dungeon3", 1, None, "field"),
    ("dungeon4", "dungeon4", 1, None, "field"),
    ("dungeon5", "dungeon5", 1, None, "field"),
    ("dungeon6", "dungeon6", 1, None, "field"),
    ("dungeon7", "dungeon7", 1, None, "field"),
    ("finalboss", "finalboss", 1, None, "field"),
    ("sea", "complete100", 1, ("sea", 0, -1), "field"),
    ("boss_flame", "dungeon1", 2, ("boss_flame", 0, 0), "boss"),
    ("boss_wind", "dungeon2", 1, ("boss_wind", 0, 0), "boss"),
    ("boss_pluck", "dungeon3", 1, ("boss_pluck", 0, 0), "boss"),
    ("boss_ghost", "dungeon4", 1, ("boss_ghost", 0, 0), "boss"),
    ("boss_power", "dungeon5", 1, ("boss_power", 0, 3), "boss"),
    ("boss_water", "dungeon6", 1, ("boss_water", 0, 0), "boss"),
    ("boss_wisdom", "dungeon7", 1, ("boss_wisdom", 0, 0), "boss"),
    ("boss_last1", "finalboss", 1, ("boss_last1", 0, 0), "boss"),
    ("boss_last3", "finalboss", 1, ("boss_last3", 0, 0), "boss"),
]


class Tour:
    def __init__(self, cid: str, out: Path):
        self.cid, self.dir = cid, out / cid
        self.dir.mkdir(parents=True, exist_ok=True)
        self.shots: list[dict] = []

    def ck(self, e: Emu, name: str):
        p = self.dir / f"{len(self.shots):02d}-{name}.png"
        ctx = e.shots(p)
        s = game.read(e)
        self.shots.append({"name": name, "img": p.name, "ctx": ctx, "frame": e.frame, "state": s.short()})


def field_plan(e: Emu, t: Tour):
    t.ck(e, "arrive")
    for i, (dx, dy) in enumerate([(0, -1), (1, 0), (0, 1), (-1, 0)]):
        actions.walk(e, dx, dy, frames=45)
        if not actions.in_control(game.read(e)):
            try:
                actions.wait_for_control(e, timeout=600)
            except actions.Stuck:
                pass
        t.ck(e, f"walk{i}")
    # Menu, via the picture: the HUD button at the bottom-left corner
    hit = e.ctap(30, 560, after=70)
    t.ck(e, f"menu{'' if hit else '-miss'}")
    e.tap(128, 178, after=90); t.ck(e, "collection")
    e.tap(14, 182, after=90)          # back to the field
    e.ctap(30, 560, after=70)         # the menu again, then its Map
    e.tap(215, 178, after=90); t.ck(e, "map")
    e.tap(14, 182, after=90)
    try:
        actions.wait_for_control(e, timeout=300)
    except actions.Stuck:
        pass
    # Items (bottom-right corner); dismissed by touching the field
    hit = e.ctap(996, 560, after=40)
    t.ck(e, f"items{'' if hit else '-miss'}")
    e.tap(128, 60, after=40)
    try:
        actions.wait_for_control(e, timeout=600)
    except actions.Stuck:
        pass
    t.ck(e, "end")
    # by buttons only: the pause screen, the item bar, the map peek
    e.cmd("keys START"); e.run(4); e.cmd("keys"); e.run(60); t.ck(e, "pause")
    t.shots[-1]["state"] += " flags %d %d %s" % (e.peek(0x02060B9E, 1)[0], e.peek(0x02058EFC, 1)[0], e.cmd("targets")[:40])
    e.cmd("assist roll 1"); e.run(4); e.cmd("assist roll 0"); e.run(60)
    e.cmd("keys A"); e.run(4); e.cmd("keys"); e.run(60); t.ck(e, "itembar-btn")
    e.cmd("assist roll 1"); e.run(4); e.cmd("assist roll 0"); e.run(60)
    e.cmd("mappeek 1"); e.run(40); t.ck(e, "mappeek")
    e.cmd("mappeek 0"); e.run(40)
    try:
        actions.wait_for_control(e, timeout=300)
    except actions.Stuck:
        pass
    t.ck(e, "back")


def boss_plan(e: Emu, t: Tour, frames: int = 1500):
    rnd = random.Random(3)
    t.ck(e, "arrive")
    actions.walk(e, 0, -1, frames=90)
    t.ck(e, "walked-in")
    end = e.frame + frames
    k = 0
    while e.frame < end:
        s = game.read(e)
        if s.halted:
            e.tap(128, 170, hold=3, after=20)
        elif not actions.in_control(s):
            e.run(20)
        else:
            a = rnd.uniform(0, 2 * math.pi)
            actions.walk(e, math.cos(a), math.sin(a), frames=rnd.randint(20, 50))
            ti = game.touch_info(e)
            lx, ly = ti.link_screen if ti else (128, 96)
            e.tap(lx + rnd.choice((-24, 24)), ly + rnd.choice((-16, 0, 16)), hold=2, after=10)
        if e.frame // 150 > k:
            k = e.frame // 150
            t.ck(e, f"t{k}")
    t.ck(e, "end")


def run_case(case, out: Path) -> dict:
    cid, save, slot, warp, plan = case
    t = Tour(cid, out)
    res = {"id": cid, "error": None, "shots": t.shots}
    t0 = time.time()
    e = None
    try:
        e = Emu("port", SAVES / f"{save}.sav", wide="16:9", single=True)
        if cid == "complete100":   # the front end once
            actions.wait_until(e, lambda s: s.mode != "load", 2000, what="boot")
            e.run(600); t.ck(e, "title")
            actions.boot_to_file_select(e); e.run(40); t.ck(e, "fileselect")
        w = (game.COURSES[warp[0]], warp[1], warp[2]) if warp else None
        actions.load_file(e, slot, warp=w)
        (boss_plan if plan == "boss" else field_plan)(e, t)
    except Exception as ex:   # noqa: BLE001
        res["error"] = f"{type(ex).__name__}: {ex}"
        res["trace"] = traceback.format_exc()
        if e:
            try:
                t.ck(e, "error")
            except Exception:  # noqa: BLE001
                pass
    finally:
        if e:
            e.close()
    res["seconds"] = round(time.time() - t0, 1)
    sheet(t, res)
    return res


def sheet(t: Tour, res: dict):
    """One image with every checkpoint, labelled: what I review."""
    n = len(t.shots)
    if not n:
        return
    cols, tw, th = 3, 513, 288
    rows = (n + cols - 1) // cols
    im = Image.new("RGB", (cols * tw, rows * (th + 18)), (20, 20, 20))
    d = ImageDraw.Draw(im)
    for i, s in enumerate(t.shots):
        x, y = (i % cols) * tw, (i // cols) * (th + 18)
        im.paste(Image.open(t.dir / s["img"]).convert("RGB").resize((tw, th)), (x, y + 18))
        d.text((x + 4, y + 3), f"{s['name']}  [{s['ctx']}]  f{s['frame']}", fill=(230, 230, 230))
    im.save(t.dir / "sheet.png")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", default="")
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--out", default="")
    a = ap.parse_args()
    out = Path(a.out) if a.out else ROOT / "build/harness" / ("single-" + time.strftime("%Y%m%d-%H%M%S"))
    out.mkdir(parents=True, exist_ok=True)
    cases = [c for c in CASES if not a.cases or c[0] in a.cases.split(",")]
    results = []
    with ThreadPoolExecutor(a.jobs) as ex:
        for r in ex.map(lambda c: run_case(c, out), cases):
            print(f"{r['id']}: {r['error'] or 'ok'} ({r['seconds']}s, {len(r['shots'])} shots)", flush=True)
            results.append(r)
    (out / "results.json").write_text(json.dumps(results, indent=1))
    h = ["<!doctype html><meta charset=utf-8><title>Single-screen tour</title>",
         "<style>body{font:14px system-ui;background:#111;color:#ddd;margin:16px}img{max-width:100%}"
         ".bad{color:#f77}</style><h1>Single-screen tour</h1>"]
    for r in results:
        h.append(f"<h2>{r['id']}</h2>" + (f"<p class=bad>{html.escape(r['error'])}</p>" if r["error"] else ""))
        h.append(f"<img src='{r['id']}/sheet.png'>")
    (out / "index.html").write_text("\n".join(h))
    print(f"report: {out / 'index.html'}")


if __name__ == "__main__":
    main()
