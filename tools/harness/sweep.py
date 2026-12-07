#!/usr/bin/env python3
"""World sweep: every entrance of every map of every course, in a running game.

Each worker loads a save (complete100 by default: every item, every flag), then
for each (course, map, entrance) asks the game for a door-style course change
(the control command `goto`), waits for control, and exercises the area a little
(walks four ways, presses the action button). It records where the game ended up,
how long it took, and a single-screen picture, and flags:

  crash     the port stopped (FATAL or signal); the worker restarts and goes on
  stuck     no control after the wait (loading, a fade or a cutscene that never ends)
  black     the picture stayed (almost) black with control
  moved     the game went somewhere else (an event or cutscene redirected it)

    python3 tools/harness/sweep.py --out DIR [--jobs 2] [--save complete100]
                                   [--courses dngn_wind,isle_main] [--skip battle,player_dngn]

DIR gets results.json and index.html (a contact sheet; problems first)."""
from __future__ import annotations

import argparse
import html
import json
import os
import struct
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from emu import Emu, EmuDied, ROOT  # noqa: E402
import actions  # noqa: E402
import game  # noqa: E402

MAPDIR = Path(os.environ.get("PH_MAPDIR", ROOT.parent / "ph/extract/usa/files/Map"))
SKIP_DEFAULT = ("battle", "player_dngn", "demo_")   # multiplayer arenas, test maps, title/ending scenes


def _bpam(path: Path) -> dict:
    """Sections of the BPAM file in an LZ10 NARC map file."""
    raw = path.read_bytes()
    data = _lz10(raw) if raw[:1] == b"\x10" else raw
    # NARC: BTAF at 0x10, then BTNF, then GMIF with the files; first member is the BPAM
    gm = data.find(b"GMIF")
    fat = data.find(b"BTAF")
    n = struct.unpack_from("<H", data, fat + 8)[0]
    secs: dict[bytes, list[bytes]] = {}
    for i in range(n):
        s, e = struct.unpack_from("<II", data, fat + 12 + 8 * i)
        f = data[gm + 8 + s: gm + 8 + e]
        if f[:4] != b"BPAM":
            continue
        p = 0x20
        while p + 8 <= len(f):
            tag, sz = f[p:p + 4][::-1], struct.unpack_from("<I", f, p + 4)[0]
            secs.setdefault(tag, []).append(f[p:p + sz])
            if sz < 8:
                break
            p += sz
        break
    return secs


def _lz10(src: bytes) -> bytes:
    size = int.from_bytes(src[1:4], "little")
    out = bytearray()
    i = 4
    while len(out) < size:
        flags = src[i]; i += 1
        for b in range(8):
            if len(out) >= size:
                break
            if flags & (0x80 >> b):
                d = (src[i] << 8) | src[i + 1]; i += 2
                ln, off = (d >> 12) + 3, (d & 0xFFF) + 1
                for _ in range(ln):
                    out.append(out[-off])
            else:
                out.append(src[i]); i += 1
    return bytes(out)


def entries(courses: list[str] | None, skip: tuple[str, ...]) -> list[tuple[str, int, int]]:
    out = []
    for c in sorted(os.listdir(MAPDIR)):
        if c not in game.COURSES or (courses and c not in courses) or any(c.startswith(s) for s in skip):
            continue
        for f in sorted(os.listdir(MAPDIR / c)):
            if not (f.startswith("map") and f.endswith(".bin")):
                continue
            try:
                secs = _bpam(MAPDIR / c / f)
            except Exception:
                continue
            p = secs.get(b"RYLP") or secs.get(b"PLYR")
            if not p:
                continue
            p = p[0]
            k = struct.unpack_from("<H", p, 8)[0]
            for j in range(k):
                ent = p[12 + 16 * j + 14] if 12 + 16 * j + 15 <= len(p) else j
                out.append((c, int(f[3:5]), ent))
    return out


def luminance(png: Path) -> float:
    try:
        from PIL import Image
        h = Image.open(png).convert("L").resize((64, 36)).histogram()
        return sum(i * n for i, n in enumerate(h)) / (64 * 36)
    except Exception:
        return -1.0


def run_chunk(args) -> list[dict]:
    chunk, save, out, wid = args
    res: list[dict] = []
    e = None

    def start():
        em = Emu("port", ROOT / f"build/saves/{save}.sav", wide="16:9", single=True)
        actions.load_file(em, 1, wait=False)
        em.run(600)
        return em

    for (c, m, en) in chunk:
        rec = {"course": c, "map": m, "entrance": en, "worker": wid}
        t0 = time.time()
        try:
            if e is None:
                e = start()
            # a settled game first (the last area may have sent Link through an exit)
            for t in range(12):
                s = game.read(e)
                if s.mode == "adventure" and s.has_player and not s.bright:
                    break
                e.run(50)
            else:
                e.close(); e = start()
            f0 = e.frame
            e.cmd(f"goto {game.COURSES[c]} {m} {en}")
            got = None
            for t in range(24):          # up to 1200 frames for control
                e.run(50)
                s = game.read(e)
                if t >= 3 and s.mode == "adventure" and s.has_player and not s.bright and not s.halted:
                    got = s
                    break
                if t >= 6 and s.halted:  # a message on arrival: read on with the action button
                    actions.assist_press(e, "action", 20)
            s = game.read(e)
            rec.update(arrived=s.course, arrived_map=list(s.map_xy), frames=e.frame - f0, control=got is not None)
            rec["arrived_ok"] = s.course == c
            shot = out / f"{c}_{m:02d}_{en}.png"
            ctx = e.shots(str(shot))      # the arrival, before Link moves (a warp tile there would take him away)
            rec["context"] = ctx.strip() if isinstance(ctx, str) else str(ctx)
            rec["luma"] = round(luminance(shot), 1)
            if got and 0 <= rec["luma"] < 4:   # dark: give a slow fade-in a little longer
                e.run(240)
                e.shots(str(shot))
                rec["luma"] = round(luminance(shot), 1)
            if got:
                for (wx, wy) in ((1, 0), (0, 1), (-1, 0), (0, -1)):
                    e.cmd(f"assist walk_x {wx}"); e.cmd(f"assist walk_y {wy}")
                    e.run(30)
                e.cmd("assist walk_x 0"); e.cmd("assist walk_y 0")
                actions.assist_press(e, "action", 20)
                e.run(30)
            s = game.read(e)
            rec["after"] = s.short()
            flags = []
            if not got:
                flags.append("stuck")
            if got and not rec["arrived_ok"]:
                flags.append("moved")
            if got and 0 <= rec["luma"] < 4:
                flags.append("black")
            rec["flags"] = flags
            # a game over or a cutscene left running would spoil the next entry: start over
            if not got or s.health == 0:
                try:
                    e.close()
                except Exception:
                    pass
                e = None
        except EmuDied as d:
            rec["flags"] = ["crash"]
            rec["fatal"] = d.fatal or d.log.strip().splitlines()[-1:] and d.log.strip().splitlines()[-1]
            rec["log"] = "\n".join(d.log.strip().splitlines()[-12:])
            e = None
        except Exception as ex:   # harness trouble: note it, start over
            rec["flags"] = ["harness"]
            rec["fatal"] = repr(ex)
            try:
                e and e.close()
            except Exception:
                pass
            e = None
        rec["secs"] = round(time.time() - t0, 1)
        res.append(rec)
        print(f"[w{wid}] {c} map{m} ent{en}: {','.join(rec['flags']) or 'ok'} -> {rec.get('arrived')} ({rec['secs']}s)", flush=True)
    if e:
        try:
            e.close()
        except Exception:
            pass
    return res


def report(out: Path, res: list[dict]) -> None:
    (out / "results.json").write_text(json.dumps(res, indent=1))
    bad = [r for r in res if r["flags"] and r["flags"] != ["moved"]]
    rows = sorted(res, key=lambda r: (not r["flags"] or r["flags"] == ["moved"], r["course"], r["map"], r["entrance"]))
    h = ["<!doctype html><meta charset=utf-8><title>World sweep</title><style>body{font:13px system-ui;background:#111;color:#ddd}"
         ".g{display:flex;flex-wrap:wrap;gap:8px}.c{width:256px}.c img{width:256px}.bad{outline:2px solid #e44}"
         ".mv{outline:2px solid #ea4}pre{white-space:pre-wrap;font-size:11px}</style>",
         f"<h1>World sweep: {len(res)} entrances, {len(bad)} problems</h1><div class=g>"]
    for r in rows:
        cls = "bad" if r["flags"] and r["flags"] != ["moved"] else ("mv" if r["flags"] else "")
        name = f"{r['course']}_{r['map']:02d}_{r['entrance']}.png"
        h.append(f"<div class='c {cls}'><img src='{name}' loading=lazy><br><b>{r['course']} map {r['map']} ent {r['entrance']}</b> "
                 f"{html.escape(','.join(r['flags']) or 'ok')}<br>{html.escape(str(r.get('after', '')))}"
                 + (f"<pre>{html.escape(str(r.get('fatal', '')))}</pre>" if r.get("fatal") else "") + "</div>")
    h.append("</div>")
    (out / "index.html").write_text("\n".join(h))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--save", default="complete100")
    ap.add_argument("--courses", default="")
    ap.add_argument("--skip", default=",".join(SKIP_DEFAULT))
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--recheck", default="", help="results.json of an earlier sweep: only its flagged entries")
    a = ap.parse_args()
    out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
    ents = entries([c for c in a.courses.split(",") if c] or None, tuple(s for s in a.skip.split(",") if s))
    if a.recheck:
        old = json.loads(Path(a.recheck).read_text())
        bad = {(r["course"], r["map"], r["entrance"]) for r in old if r["flags"]}
        ents = [x for x in ents if x in bad]
    if a.limit:
        ents = ents[:a.limit]
    print(f"{len(ents)} entrances", flush=True)
    chunks = [ents[i::a.jobs] for i in range(a.jobs)]
    res: list[dict] = []
    with ProcessPoolExecutor(a.jobs) as ex:
        for part in ex.map(run_chunk, [(ch, a.save, out, i) for i, ch in enumerate(chunks)]):
            res.extend(part)
    report(out, res)
    bad = [r for r in res if r["flags"] and r["flags"] != ["moved"]]
    print(f"done: {len(res)} entrances, {len(bad)} problems; report {out / 'index.html'}")


if __name__ == "__main__":
    main()
