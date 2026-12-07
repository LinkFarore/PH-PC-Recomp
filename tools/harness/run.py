#!/usr/bin/env python3
"""Run playtest scenarios on the port and on the melonDS reference, compare them,
and write a report.

  tools/harness/run.py [--saves a,b] [--slots 1,2] [--scenarios explore,menus] [--out DIR]
                       [--port-only]

Saves are raw .sav files in build/saves/. Results go to build/harness/<run>/ with
report.html (side-by-side checkpoints, flagged differences) and results.json.
"""
from __future__ import annotations

import argparse
import html
import json
import threading
import time
import traceback
from dataclasses import asdict
from pathlib import Path

from PIL import Image, ImageChops, ImageStat

import actions
import game
import scenarios
from emu import ROOT, Emu, EmuDied


def play(kind: str, save: Path, slot: int, scen: str, outdir: Path, warp=None) -> dict:
    res = {"kind": kind, "checkpoints": [], "error": None, "fatal": None, "frames": 0, "seconds": 0}
    t0 = time.time()
    e = None
    try:
        e = Emu(kind, save=save)
        actions.load_file(e, slot, warp=warp, wait=scen != "tour")

        def ck(name: str):
            s = game.read(e)
            p = e.shot(outdir / f"{kind}_{len(res['checkpoints']):02d}_{name}.png")
            res["checkpoints"].append({"name": name, "img": p.name, "state": asdict(s)})

        scenarios.SCENARIOS[scen](e, ck)
    except EmuDied as d:
        res["error"] = "crash"
        res["fatal"] = d.fatal or d.log.strip().splitlines()[-1:]
        res["log_tail"] = d.log.strip().splitlines()[-12:]
    except actions.Stuck as s:
        res["error"] = "stuck"
        res["fatal"] = str(s)
        if e:
            try:
                p = e.shot(outdir / f"{kind}_stuck.png"); res["stuck_img"] = p.name
            except Exception:
                pass
    except Exception as x:
        res["error"] = "harness"
        res["fatal"] = "".join(traceback.format_exception_only(type(x), x)).strip()
        res["trace"] = traceback.format_exc()
    finally:
        if e:
            res["frames"] = e.frame
            res["events"] = [(ev.frame, ev.cmd) for ev in e.events]
            e.close()
    res["seconds"] = round(time.time() - t0, 1)
    return res


def img_diff(a: Path, b: Path) -> dict:
    A = Image.open(a).convert("RGB"); B = Image.open(b).convert("RGB")
    out = {}
    for name, box in (("top", (0, 0, 256, 192)), ("bottom", (0, 200, 256, 392))):
        x, y = A.crop(box), B.crop(box)
        d = ImageChops.difference(x, y).convert("L")
        hist = d.histogram()
        out[name] = {
            "mean": round(sum(ImageStat.Stat(d).mean), 2),
            "pct": round(100 * sum(hist[32:]) / (256 * 192), 2),
            "coarse": round(sum(ImageStat.Stat(ImageChops.difference(x.resize((32, 24)), y.resize((32, 24)))).mean) / 3, 2),
        }
    return out


def compare(port: dict, ref: dict) -> list[dict]:
    rows = []
    rc = {c["name"]: c for c in ref["checkpoints"]}
    for c in port["checkpoints"]:
        r = rc.get(c["name"])
        row = {"name": c["name"], "port": c, "ref": r, "flags": []}
        if r:
            ps, rs = c["state"], r["state"]
            for k in ("mode", "course", "map_xy", "health", "max_health"):
                if ps[k] != rs[k]:
                    row["flags"].append(f"{k}: port {ps[k]} / ref {rs[k]}")
            dpos = sum((a - b) ** 2 for a, b in zip(ps["pos"], rs["pos"])) ** 0.5
            row["dpos"] = round(dpos, 2)
            if dpos > 3:
                row["flags"].append(f"position differs by {dpos:.1f}")
        else:
            row["flags"].append("reference never reached this checkpoint")
        rows.append(row)
    return rows


def write_report(out: Path, cases: list[dict]):
    h = ["<!doctype html><meta charset=utf-8><title>Playtest report</title>",
         "<style>body{font:14px system-ui;background:#111;color:#ddd;margin:16px}"
         "img{image-rendering:pixelated;width:256px;border:1px solid #333}"
         ".case{margin:24px 0;padding:12px;background:#1b1b1b;border-radius:6px}"
         ".bad{color:#f77}.ok{color:#7d7}.flag{color:#fc6}td{vertical-align:top;padding:4px 8px}"
         "summary{cursor:pointer}</style><h1>Playtest report</h1>"]
    h.append("<table><tr><th>case</th><th>port</th><th>ref</th><th>flagged</th></tr>")
    for c in cases:
        p, r = c["port"], c["ref"]
        st = lambda x: "<span class=bad>" + html.escape(str(x["error"])) + "</span>" if x and x["error"] else "<span class=ok>ok</span>"
        nflag = sum(1 for row in c.get("rows", []) if row["flags"])
        h.append(f"<tr><td><a href='#{c['id']}'>{c['id']}</a></td><td>{st(p)}</td><td>{st(r)}</td><td>{nflag}</td></tr>")
    h.append("</table>")
    for c in cases:
        p, r = c["port"], c["ref"]
        h.append(f"<div class=case id='{c['id']}'><h2>{c['id']}</h2>")
        for k, x in (("port", p), ("ref", r)):
            if x and x["error"]:
                h.append(f"<p class=bad><b>{k}: {x['error']}</b> {html.escape(str(x['fatal']))}</p>")
                if x.get("log_tail"):
                    h.append("<pre>" + html.escape("\n".join(x["log_tail"])) + "</pre>")
                if x.get("stuck_img"):
                    h.append(f"<img src='{c['id']}/{x['stuck_img']}'>")
        for row in c.get("rows", []):
            cls = "flag" if row["flags"] else ""
            h.append(f"<details {'open' if row['flags'] else ''}><summary class={cls}>{row['name']} "
                     f"{html.escape('; '.join(row['flags']))} {row.get('diff', '')}</summary>")
            h.append(f"<img src='{c['id']}/{row['port']['img']}'>")
            if row["ref"]:
                h.append(f"<img src='{c['id']}/{row['ref']['img']}'>")
            h.append("<br><small>port: " + html.escape(game.State(**{**row['port']['state'], 'map_xy': tuple(row['port']['state']['map_xy']), 'pos': tuple(row['port']['state']['pos'])}).short()) + "</small>")
            h.append("</details>")
        h.append("</div>")
    (out / "report.html").write_text("\n".join(h))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--saves", default="")
    ap.add_argument("--slots", default="1")
    ap.add_argument("--scenarios", default="explore")
    ap.add_argument("--out", default="")
    ap.add_argument("--port-only", action="store_true")
    ap.add_argument("--warp", default="", help="comma list of course names (or name:map:entrance) to warp to")
    a = ap.parse_args()
    savedir = ROOT / "build/saves"
    saves = [savedir / f"{n}.sav" for n in a.saves.split(",")] if a.saves else sorted(savedir.glob("*.sav"))
    saves = [s for s in saves if s.name != "goldship.sav"]
    out = Path(a.out) if a.out else ROOT / "build/harness" / time.strftime("%Y%m%d-%H%M%S")
    out.mkdir(parents=True, exist_ok=True)
    cases = []
    warps = [None]
    if a.warp:
        warps = []
        for w in a.warp.split(","):
            p = w.split(":")
            warps.append((p[0], game.COURSES[p[0]], int(p[1]) if len(p) > 1 else 0, int(p[2]) if len(p) > 2 else 0))
    for save in saves:
        for slot in [int(x) for x in a.slots.split(",")]:
          for wp in warps:
            for scen in a.scenarios.split(","):
                cid = f"{save.stem}-f{slot}-{scen}" + (f"-{wp[0]}" if wp else "")
                warp = wp[1:] if wp else None
                cdir = out / cid
                cdir.mkdir(exist_ok=True)
                results = {}
                kinds = ["port"] if a.port_only else ["port", "ref"]
                th = [threading.Thread(target=lambda k=k: results.__setitem__(k, play(k, save, slot, scen, cdir, warp))) for k in kinds]
                for t in th: t.start()
                for t in th: t.join()
                case = {"id": cid, "port": results["port"], "ref": results.get("ref")}
                if case["ref"]:
                    case["rows"] = compare(case["port"], case["ref"])
                    for row in case["rows"]:
                        if row["ref"]:
                            d = img_diff(cdir / row["port"]["img"], cdir / row["ref"]["img"])
                            row["img"] = d
                            row["diff"] = f"[top {d['top']['coarse']} / bottom {d['bottom']['coarse']}]"
                else:
                    case["rows"] = [{"name": c["name"], "port": c, "ref": None, "flags": []} for c in case["port"]["checkpoints"]]
                cases.append(case)
                p = case["port"]
                print(f"{cid}: port {p['error'] or 'ok'} ({p['frames']} frames, {p['seconds']}s)"
                      + (f", ref {case['ref']['error'] or 'ok'}" if case["ref"] else "")
                      + (f" -- {p['fatal']}" if p["error"] else ""), flush=True)
                (out / "results.json").write_text(json.dumps(cases, indent=1, default=str))
                write_report(out, cases)
    print(f"report: {out / 'report.html'}")


if __name__ == "__main__":
    main()
