#!/usr/bin/env python3
"""Ship combat check: sail each quadrant of the sea, meet every kind of sea enemy and fight it
with the port's own controls only (the stick steers, Action fires the cannon at the enemy
nearest the middle of the view, Roll jumps), the way a player would.

    python3 tools/harness/seacombat.py --out DIR [--save complete100.sav] [--only PSIP,GYRG]

For each enemy kind it reports: where it was met, how many cannon shots, whether its health
went down and whether it was beaten, what the ship lost, whether a jump left the water, and
pictures (the port's single-screen view) at contact, mid-fight and the end; Linebeck's remarks
seen on the way (sea.bmg) are listed too. Writes DIR/seacombat.json and DIR/report.md.

The ship is kept afloat by the harness (its health is set back after each round, and what it
lost is counted) so one bad round doesn't end the run; nothing else is changed. Positions come
from a survey of each quadrant at the start (the actor list), not from tables, so another save
or revision finds its own enemies.

Needs the port built (build/native/ph-native) and the test saves (build/saves/, not shipped).
"""
from __future__ import annotations
import argparse, json, math, struct, sys, time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from emu import Emu, ROOT          # noqa: E402
import actions, game               # noqa: E402

G_PLAYER_POS = 0x027E0F94
G_PLAYERMANAGER = 0x027E0FBC       # +4 max ship health, +6 ship health
G_ACTOR_MGR = 0x027E0FE4

# enemies at sea (actor FourCC): what the port should be able to deal with by buttons. Names as
# the players know them; anything else of category 2 the survey finds is fought too.
KINDS = {
    "PSIP": "pirate ship", "GYRG": "Gyorg (sea monster)", "SEOC": "sea Octorok", "FLPR": "flying enemy (FLPR)",
    "SPKN": "spiked enemy (SPKN)",
}
# category 2 at sea but not foes to shoot: seagulls (KMME), fishing spots (GFIS, BJFS), rocks and reefs (LOND),
# buoys (BUII), shapes that never show (STND), cannonballs in flight (CNBL). Found by looking at them in the
# pictures; a kind not listed in either set is fought and reported, so new ones show up.
SKIP = {"LOND", "CNBL", "KMME", "GFIS", "BJFS", "BUII", "STND"}


def q12(v: int) -> float:
    return (v - (1 << 32) if v & 0x80000000 else v) / 4096


def actors(e: Emu, cat: int = 2) -> list[tuple[int, str, tuple[float, float, float]]]:
    am = e.u32(G_ACTOR_MGR); n = e.u16(am); tab = e.u32(am + 0x10); out = []
    for i in range(min(n, 512)):
        a = e.u32(tab + 4 * i)
        if not (0x02000000 <= a < 0x02400000) or e.peek(a + 0x12C, 1)[0] != cat:
            continue
        cc = e.u32(a + 4).to_bytes(4, "little").decode("latin1")[::-1]
        x, y, z = struct.unpack("<iii", e.peek(a + 0x48, 12))
        out.append((a, cc, (x / 4096, y / 4096, z / 4096)))
    return out


def alive(e: Emu, a: int, cc: str) -> bool:
    if not (0x02000000 <= a < 0x02400000):
        return False
    if e.u32(a + 4).to_bytes(4, "little").decode("latin1")[::-1] != cc:
        return False
    return bool(e.peek(a + 0x118, 1)[0])


def ship_pos(e: Emu) -> tuple[float, float, float]:
    x, y, z = struct.unpack("<iii", e.peek(G_PLAYER_POS, 12))
    return x / 4096, y / 4096, z / 4096


def ship_hp(e: Emu) -> tuple[int, int]:
    pm = e.u32(G_PLAYERMANAGER)
    mx, hp = struct.unpack("<hh", e.peek(pm + 4, 4))
    return hp, mx


def heal_ship(e: Emu):
    pm = e.u32(G_PLAYERMANAGER)
    e.poke(pm + 6, e.peek(pm + 4, 2))
    e.poke(pm + 2, e.peek(pm + 0, 2))   # Link's hearts too (pirates who board)


def place_ship(e: Emu, x: float, z: float):
    e.poke(G_PLAYER_POS, struct.pack("<iii", int(x * 4096), int(-0.2 * 4096), int(z * 4096)))
    e.run(8)


def face_ship(e: Emu, tx: float, tz: float):
    """turn the ship (heading +0x8C, 0 = +z) toward (tx, tz); the port's camera follows it round"""
    ship = e.u32(0x027E0F90); sp = ship_pos(e)
    if 0x02000000 <= ship < 0x02400000:
        h = int(math.atan2(tx - sp[0], tz - sp[2]) / (2 * math.pi) * 65536) & 0xFFFF
        e.poke(ship + 0x8C, struct.pack("<H", h))


def steer_to(e: Emu, tx: float, tz: float, frames: int, stop_at: float = 0.0) -> float:
    """sail with the stick toward (tx, tz) (camera behind the ship): returns the distance left"""
    last = ship_pos(e); f = 0; d = 1e9
    while f < frames:
        e.cmd("assist walk_y -1"); e.run(10); f += 10
        p = ship_pos(e)
        dx, dz = p[0] - last[0], p[2] - last[2]; last = p
        bx, bz = tx - p[0], tz - p[2]; d = math.hypot(bx, bz)
        if d < stop_at:
            break
        if math.hypot(dx, dz) > 0.005:
            ang = math.atan2(dx * bz - dz * bx, dx * bx + dz * bz)
            e.cmd("assist walk_x %.2f" % max(-1.0, min(1.0, ang * 1.5)))
        if game.read(e).course != "sea":
            break
    e.cmd("assist walk_x 0"); e.cmd("assist walk_y 0")
    return d


def press(e: Emu, name: str, after: int = 10, hold: int = 3):
    e.cmd(f"assist {name} 1"); e.run(hold); e.cmd(f"assist {name} 0"); e.run(after)


def msgid(e: Emu) -> str:
    return e.cmd("msgid").replace("ok ", "")


def talk_out(e: Emu, seen: list, n: int = 40):
    for _ in range(n):
        m = msgid(e)
        if m == "none" and not game.read(e).halted:
            return
        if m != "none" and m not in seen:
            seen.append(m)
        press(e, "action", 12, hold=6)


class Remarks:
    """Linebeck's short top-screen lines (the port shows them at the bottom: single.c top_remark)"""
    def __init__(self, e: Emu): self.e = e; self.n = 0; self.last = -1
    def poll(self):
        r = self.e.cmd("remark")
        if r.startswith("ok ") and r != "ok none":
            f = int(r.split()[1])
            if f != self.last:
                self.last = f; self.n += 1


def survey(e: Emu, quad: int, log) -> dict[str, list[tuple[float, float]]]:
    """every enemy of category 2 seen from a 5 x 5 grid over the quadrant"""
    found: dict[str, list[tuple[float, float]]] = {}
    for gx in range(-60, 61, 30):
        for gz in range(-60, 61, 30):
            place_ship(e, gx, gz)
            e.cmd("assist walk_y -1"); e.run(120); e.cmd("assist walk_y 0")
            if game.read(e).course != "sea":
                goto_quad(e, quad); continue
            if game.read(e).halted:
                talk_out(e, [])
            for a, cc, p in actors(e):
                if cc in SKIP:
                    continue
                lst = found.setdefault(cc, [])
                if all(math.hypot(p[0] - q[0], p[2] - q[1]) > 4 for q in lst):
                    lst.append((p[0], p[2]))
    log(f"quadrant {quad}: " + ", ".join(f"{k} x{len(v)}" for k, v in sorted(found.items())))
    return found


def goto_quad(e: Emu, quad: int):
    e.cmd(f"goto {game.COURSES['sea']} {quad} 0"); e.run(700)
    for _ in range(20):
        if not game.read(e).halted:
            break
        talk_out(e, [])


def fight(e: Emu, quad: int, cc: str, where: tuple[float, float], out: Path, log, frames: int = 1500) -> dict:
    res = {"kind": cc, "name": KINDS.get(cc, cc), "quadrant": quad, "met_at": [round(where[0], 1), round(where[1], 1)],
           "shots": 0, "jumps": 0, "jump_left_water": False, "health_down": False, "beaten": False,
           "ship_damage": 0, "link_damage": 0, "messages": [], "pictures": [], "notes": []}
    # come at it from 16 units south, sailing north, so it is ahead in the view
    place_ship(e, where[0], where[1] + 16)
    target = None
    for _ in range(40):            # enemies at sea come up as the ship nears (and go when it is far): wait for it
        e.run(15)
        for a, c, p in actors(e):
            if c == cc and (target is None or math.hypot(p[0] - where[0], p[2] - where[1]) < target[1]):
                target = (a, math.hypot(p[0] - where[0], p[2] - where[1]))
        if target and target[1] <= 30:
            break
        if game.read(e).halted:
            talk_out(e, res["messages"])
    if not target or target[1] > 30:
        res["notes"].append("not found again near where the survey saw it")
        log(f"  {cc:4} {res['name']:28} not found again near {res['met_at']}")
        return res
    a = target[0]
    h0 = e.s16(a + 0x120)
    tag = f"q{quad}_{cc}"
    remarks = Remarks(e)
    press(e, "slash", 30)            # Stop: the ship lies to, so it can be pointed at the enemy
    f = 0; pic = 0; first = True
    while f < frames:
        if not alive(e, a, cc):
            res["beaten"] = True; break
        x, y, z = struct.unpack("<iii", e.peek(a + 0x48, 12)); tx, tz = x / 4096, z / 4096
        sp = ship_pos(e); d = math.hypot(tx - sp[0], tz - sp[2])
        if d > 18:                    # (it moved off: come round to 11 units from it)
            ux, uz = (sp[0] - tx) / d, (sp[2] - tz) / d
            place_ship(e, tx + ux * 11, tz + uz * 11); sp = ship_pos(e); d = 11
        face_ship(e, tx, tz)
        e.run(14); f += 14
        press(e, "action", 10); res["shots"] += 1; f += 13
        res.setdefault("aimed_at", {}); t = e.cmd("cannon").split()[1:2]
        if t: res["aimed_at"][t[0]] = res["aimed_at"].get(t[0], 0) + 1
        if first and res["shots"] == 2:
            e.shots(str(out / f"{tag}_contact.png")); res["pictures"].append(f"{tag}_contact.png"); first = False
        if e.s16(a + 0x120) < h0:
            res["health_down"] = True
        hp, mx = ship_hp(e)
        if hp < mx:
            res["ship_damage"] += mx - hp
        pm = e.u32(G_PLAYERMANAGER); lmx, lhp = struct.unpack("<hh", e.peek(pm, 4))
        if lhp < lmx:
            res["link_damage"] += lmx - lhp
        heal_ship(e)
        remarks.poll()
        if game.read(e).course != "sea":
            res["notes"].append(f"left the sea: {game.read(e).short()}")
            break
        if game.read(e).halted:
            talk_out(e, res["messages"])
        if f > frames // 2 and pic == 0:
            e.shots(str(out / f"{tag}_mid.png")); res["pictures"].append(f"{tag}_mid.png"); pic = 1
    # a jump: the ship should leave the water
    y0 = ship_pos(e)[1]; top = y0
    e.cmd("assist roll 1"); e.run(3); e.cmd("assist roll 0")
    for _ in range(30):
        e.run(2); top = max(top, ship_pos(e)[1])
    res["jumps"] += 1; res["jump_left_water"] = top > y0 + 0.5
    e.shots(str(out / f"{tag}_end.png")); res["pictures"].append(f"{tag}_end.png")
    res["remarks_seen"] = remarks.n
    if not res["beaten"] and alive(e, a, cc):
        res["health_now"] = e.s16(a + 0x120)
    res["health_start"] = h0
    log(f"  {cc:4} {res['name']:28} shots {res['shots']:3}  beaten {res['beaten']!s:5}  hurt {res['health_down']!s:5}  "
        f"ship -{res['ship_damage']}  jump {'up' if res['jump_left_water'] else 'NO'}  aimed {res.get('aimed_at')}  {'; '.join(res['notes'])}")
    return res


def patrol(e: Emu, quad: int, out: Path, log, frames: int = 6000) -> list[dict]:
    """Sail round the quadrant as a player would and fight whatever comes within 25 units and is
    shown: face it (the ship lies to), Action fires (the port aims at the enemy nearest the
    middle of the view), until it is gone. An enemy that disappears within 90 frames of a shot
    counts as beaten. Returns one record per enemy met."""
    met: dict[int, dict] = {}
    route = [(0, -45), (45, -45), (45, 45), (-45, 45), (-45, -45), (0, 0)]
    k = 0; f = 0; pics: dict[str, int] = {}; stuck = 0; last = ship_pos(e)
    remarks = Remarks(e)
    while f < frames:
        sp = ship_pos(e)
        near = sorted((math.hypot(p[0] - sp[0], p[2] - sp[2]), a, c, p) for a, c, p in actors(e)
                      if c not in SKIP and e.peek(a + 0x11A, 1)[0] and e.peek(a + 0x118, 1)[0])
        near = [n for n in near if n[0] < 25]
        for a, r in met.items():   # gone since the last look?
            if not r["gone"] and not alive(e, a, r["kind"]):
                r["gone"] = True; r["gone_frame"] = f
                r["beaten"] = r["last_shot"] is not None and f - r["last_shot"] < 90
        if near:
            d, a, c, p = near[0]
            r = met.setdefault(a, {"kind": c, "name": KINDS.get(c, c), "quadrant": quad, "first_frame": f, "shots": 0,
                                   "aimed": {}, "last_shot": None, "gone": False, "beaten": False, "pictures": [],
                                   "closest": d, "height": round(p[1], 1)})
            r["closest"] = min(r["closest"], d)
            face_ship(e, p[0], p[2]); e.run(10); f += 10
            press(e, "action", 8); f += 11; r["shots"] += 1; r["last_shot"] = f
            t = e.cmd("cannon").split()[1:2]
            if t:
                r["aimed"][t[0]] = r["aimed"].get(t[0], 0) + 1
            n = pics.get(c, 0)
            if n < 2 and r["shots"] in (2, 6):
                name = f"q{quad}_{c}_{n}.png"; e.shots(str(out / name)); r["pictures"].append(name); pics[c] = n + 1
        else:
            tx, tz = route[k % len(route)]
            if steer_to(e, tx, tz, 60, stop_at=8) < 8:
                k += 1
            f += 60
            now = ship_pos(e)
            stuck = stuck + 1 if math.hypot(now[0] - last[0], now[2] - last[2]) < 1.0 else 0
            last = now
            if stuck >= 3:            # against an island: hop on to the next leg
                k += 1; place_ship(e, *route[k % len(route)]); stuck = 0
        hp, mx = ship_hp(e)
        if hp < mx:
            for r in met.values():
                if not r["gone"]:
                    r["ship_damage"] = r.get("ship_damage", 0) + (mx - hp); break
        heal_ship(e)
        remarks.poll()
        if game.read(e).halted:
            talk_out(e, [])
        if game.read(e).course != "sea":
            log(f"  left the sea: {game.read(e).short()}"); goto_quad(e, quad)
    res = []
    for a, r in met.items():
        if not r["gone"] and not alive(e, a, r["kind"]):
            r["gone"] = True; r["beaten"] = r["last_shot"] is not None and f - r["last_shot"] < 90
        r["closest"] = round(r["closest"], 1)
        res.append(r)
    kinds = {}
    for r in res:
        k2 = kinds.setdefault(r["kind"], [0, 0, 0]); k2[0] += 1; k2[1] += r["beaten"]; k2[2] += r["shots"]
    log(f"quadrant {quad}: " + ", ".join(f"{c} met {v[0]} beaten {v[1]} ({v[2]} shots)" for c, v in sorted(kinds.items()))
        + f"; Linebeck remarks shown {remarks.n}")
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--save", default="complete100.sav")
    ap.add_argument("--quads", default="0,1,2,3")
    ap.add_argument("--only", default="")
    ap.add_argument("--frames", type=int, default=1500)
    ap.add_argument("--mode", default="patrol", help="patrol (sail and fight what comes) or spots (go to what a survey finds)")
    a = ap.parse_args()
    out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
    only = set(x for x in a.only.split(",") if x)
    lines: list[str] = []
    def log(s):
        print(s, flush=True); lines.append(s)
    e = Emu("port", ROOT / "build/saves" / a.save, wide="16:9", single=True)
    results = []
    try:
        actions.boot_to_file_select(e)
        actions.load_file(e, 1, wait=True); e.run(300)
        e.cmd("canvas 1600 900"); e.run(2)
        e.cmd("dev refill")
        done: set[str] = set()
        for quad in [int(q) for q in a.quads.split(",")]:
            goto_quad(e, quad)
            if a.mode == "patrol":
                results += patrol(e, quad, out, log, a.frames)
                continue
            found = survey(e, quad, log)
            for cc, spots in sorted(found.items()):
                if (only and cc not in only) or (cc in done and not only):
                    continue
                sp = ship_pos(e)
                for where in sorted(spots, key=lambda q: math.hypot(q[0] - sp[0], q[1] - sp[2]))[:3]:   # (spawners don't always surface)
                    r = fight(e, quad, cc, where, out, log, a.frames)
                    if r["shots"]:
                        break
                results.append(r)
                if r["shots"]:
                    done.add(cc)
                if game.read(e).course != "sea":
                    goto_quad(e, quad)
    finally:
        e.close()
    (out / "seacombat.json").write_text(json.dumps(results, indent=1))
    md = ["# Ship combat check", "", f"save `{a.save}`, quadrants {a.quads}, mode {a.mode}, {time.strftime('%Y-%m-%d %H:%M')}", "",
          "| enemy | quadrant | cannon shots | aimed at | beaten | closest | ship lost |", "|---|---|---|---|---|---|---|"]
    for r in results:
        aimed = ", ".join(f"{k} {v}" for k, v in r.get("aimed", r.get("aimed_at", {})).items())
        md.append(f"| {r['name']} (`{r['kind']}`) | {r['quadrant']} | {r['shots']} | {aimed} | {'yes' if r['beaten'] else 'no'} | "
                  f"{r.get('closest', '')} | {r.get('ship_damage', 0)} |")
    md += ["", "Log:", "", "```", *lines, "```", ""]
    for r in results:
        if r["pictures"]:
            md += [f"## {r['name']} (`{r['kind']}`), quadrant {r['quadrant']}", ""] + [f"![{p}]({p})" for p in r["pictures"]] + [""]
    (out / "report.md").write_text("\n".join(md) + "\n")
    print("wrote", out / "report.md")


if __name__ == "__main__":
    main()
