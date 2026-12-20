#!/usr/bin/env python3
"""Checks runtime/data/dialogue.txt against your ROM.

  tools/dialogue/dlgtool.py check [--rom build/rom.nds] [--st-rom build/rom_st.nds] [--fill] [--show OUT]

Rules named "st:<file>" are Spirit Tracks pages, checked against --st-rom (its font is
LZ10-compressed; the box is as wide); the others are Phantom Hourglass pages (--rom).
A ROM that isn't there skips its game's rules.

For every rule: the named page(s) must exist and match the CRC (--fill writes the
CRC into rules that still have 00000000), the replacement must keep the page's
message codes (events, pauses, answer choices) in order, and every line must fit
the message box for each control scheme (keyboard and mouse, Xbox and PlayStation
button names). --show writes original and replacement side by side for review (it
contains game text: keep it out of the repository).
"""
from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import bmg  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
RULES = ROOT / "runtime/data/dialogue.txt"
LIMIT = 182          # px: the widest lines the game's own text uses in dialogue
NAME_W = 80          # px: a long player name

COLORS = {"c0": "08ff00000000", "c1": "08ff00000100", "c2": "08ff00000200", "c3": "08ff00000300"}
PADS = {
    "xbox": {"A": "A", "B": "B", "X": "X", "Y": "Y", "LB": "LB", "RB": "RB", "LT": "LT", "RT": "RT",
             "BACK": "Back", "START": "Start", "L3": "L3", "R3": "R3", "PARTNER": "D-pad Up"},
    "ps": {"A": "×", "B": "○", "X": "□", "Y": "△", "LB": "L1", "RB": "R1", "LT": "L2", "RT": "R2",
           "BACK": "Create", "START": "Options", "L3": "L3", "R3": "R3", "PARTNER": "D-pad Up"},
}


def lz10(s: bytes) -> bytes:
    n = s[1] | s[2] << 8 | s[3] << 16; o = bytearray(); i = 4
    while len(o) < n:
        f = s[i]; i += 1
        for b in range(8):
            if len(o) >= n:
                break
            if f & (0x80 >> b):
                x = s[i] << 8 | s[i + 1]; i += 2
                for _ in range((x >> 12) + 3):
                    o.append(o[-((x & 0xFFF) + 1)])
            else:
                o.append(s[i]); i += 1
    return bytes(o)


def parse_rules(text: str):
    rules, cur = [], None
    for n, line in enumerate(text.split("\n"), 1):
        if line.startswith("#"):
            continue
        if line.startswith("@"):
            f, msg, pg, crc, *flags = line[1:].split()
            a, _, b = pg.partition("-")
            cur = {"line": n, "file": f, "msg": int(msg), "p0": int(a), "p1": int(b or a), "crc": crc,
                   "kbm": [], "pad": None, "flags": flags}
            rules.append(cur)
            continue
        if cur is None:
            continue
        if line == "--pad":
            cur["pad"] = []
            continue
        (cur["pad"] if cur["pad"] is not None else cur["kbm"]).append(line)
    for r in rules:
        for k in ("kbm", "pad"):
            if r[k] is not None:
                while r[k] and r[k][-1] == "":
                    r[k].pop()
    return rules


# keyboard keys, as the player has them bound (runtime/src/keybind.c); checked here
# with the default keys: {K:slash} "F", {KU:action} "SPACE" (upper case)
KEYS = {"up": "Up", "down": "Down", "left": "Left", "right": "Right", "action": "Space", "roll": "Shift",
        "slash": "F", "spin": "G", "item": "E", "menu": "Tab", "blow": "B", "lid": "C", "map_peek": "M",
        "fast_forward": "`", "ds_a": "X", "ds_b": "Z", "ds_x": "S", "ds_y": "A", "ds_l": "Q", "ds_r": "W",
        "ds_start": "Enter", "ds_select": "Right Shift",
        "camera_left": "J", "camera_right": "L", "camera_up": "I", "camera_down": "K", "partner": "R",
        "movekeys": "arrow keys", "movekey": "arrow key", "downkey": "Down arrow key"}


# key and button names in French and Spanish (as dialogue.c dlg_loc puts them in those languages' pages)
LOC = {"French": {"Space": "Espace", "Shift": "Maj", "Right Shift": "Maj droite", "Backspace": "Retour arrière",
                  "Enter": "Entrée", "Up": "Haut", "Down": "Bas", "Left": "Gauche", "Right": "Droite",
                  "arrow keys": "flèches", "arrow key": "flèche", "Down arrow key": "flèche du bas",
                  "D-pad Up": "croix haut"},
       "Spanish": {"Space": "Espacio", "Shift": "Mayús", "Right Shift": "Mayús der.", "Backspace": "Retroceso",
                   "Enter": "Intro", "Up": "Arriba", "Down": "Abajo", "Left": "Izquierda", "Right": "Derecha",
                   "arrow keys": "flechas", "arrow key": "flecha", "Down arrow key": "flecha abajo",
                   "D-pad Up": "cruceta arriba"}}


def expand(lines: list[str], scheme: str, lang: str = "English") -> list[str]:
    out = []
    loc = LOC.get(lang, {})
    for ln in lines:
        def key(m):
            if scheme != "kbm":
                raise ValueError(f"keyboard token {m.group(0)} in the controller text")
            if m.group(2) not in KEYS:
                raise ValueError(f"unknown key {m.group(0)}")
            k = KEYS[m.group(2)]
            return k.upper() if m.group(1) == "KU" else loc.get(k, k)
        ln = re.sub(r"\{(KU?):([a-z_]+)\}", key, ln)
        def sub(m):
            t = m.group(1)
            if t in COLORS:
                return "{" + COLORS[t] + "}"
            if t == "NAME":
                return "{06fe0000}"
            if re.fullmatch(r"[0-9a-f]+", t):
                return m.group(0)
            if scheme == "kbm":
                raise ValueError(f"controller token {{{t}}} in the keyboard text")
            return loc.get(PADS[scheme][t], PADS[scheme][t])
        out.append(re.sub(r"\{([A-Za-z0-9]+)\}", sub, ln))
    return out


def apply(rules, file: str, msgs: list[str], scheme: str, drawn: bool = False) -> list[str]:
    """The messages of one file as the port shows them (same as dialogue.c); drawn: Phantom Zelda's Default move"""
    rules = [r for r in rules if not ("drawn" in r["flags"] and not drawn) and not ("free" in r["flags"] and drawn)]
    out = []
    for m, text in enumerate(msgs):
        pages = bmg.pages(text)
        lines, pg = [], 0
        while pg < len(pages):
            r = next((r for r in rules if r["file"] == file and r["msg"] == m and r["p0"] == pg and r["p1"] < len(pages)
                      and bmg.crc("\n".join(pages[pg:r["p1"] + 1])) == r["crc"]), None)   # (the rule whose page this is: one per language)
            if r:
                src = r["kbm"] if scheme == "kbm" or r["pad"] is None else r["pad"]
                new = expand(src, scheme)
                if r["p1"] < len(pages) - 1:
                    new += [""] * (-len(new) % 3)
                lines += new
                pg = r["p1"] + 1
                continue
            lines += pages[pg].split("\n")
            pg += 1
        out.append("\n".join(lines))
    return out


def codes(text: str) -> list[str]:
    return [c for c in bmg.CODE.findall(text) if not c.startswith("08ff0000") and c != "06fe0000"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["check"])
    ap.add_argument("--rom", default=str(ROOT / "build/rom.nds"))
    ap.add_argument("--st-rom", default=str(ROOT / "build/rom_st.nds"))
    ap.add_argument("--fill", action="store_true")
    ap.add_argument("--show", default="")
    ap.add_argument("--no-rom", action="store_true", help="no ROM at hand (CI): only the rules' syntax, tokens and duplicates")
    a = ap.parse_args()
    if a.no_rom:
        rules = parse_rules(RULES.read_text(encoding="utf-8"))
        errors, seen = 0, set()
        for r in rules:
            where = f"line {r['line']} ({r['file']} {r['msg']} {r['p0']}-{r['p1']})"
            key = (r["file"], r["msg"], r["p0"], r["crc"], "drawn" in r["flags"], "free" in r["flags"])
            if key in seen: print(f"{where}: duplicate rule"); errors += 1
            seen.add(key)
            if not re.fullmatch(r"[0-9a-f]{8}", r["crc"]) or r["crc"] == "00000000": print(f"{where}: no CRC"); errors += 1
            for scheme in ("kbm", "xbox", "ps"):
                src = r["kbm"] if scheme == "kbm" or r["pad"] is None else r["pad"]
                try:
                    expand(src, scheme)
                except (ValueError, KeyError) as ex:
                    print(f"{where} [{scheme}]: {ex}"); errors += 1
        print(f"{len(rules)} rules read (no ROM: their pages and widths not checked), {errors} problems")
        sys.exit(1 if errors else 0)
    import nftr  # noqa: E402  (font widths, read from the ROM)
    games = {}   # "ph" / "st" -> (files, glyph advances)
    if Path(a.rom).exists():
        f = bmg.rom_files(Path(a.rom)); games["ph"] = (f, nftr.load_bytes(f["Font/zeldaDS_15.nftr"]))
    if Path(a.st_rom).exists():
        f = bmg.rom_files(Path(a.st_rom)); games["st"] = (f, nftr.load_bytes(lz10(f["Font/DSZ2_msg.nftr"])))

    def width(s: str, adv) -> int:
        w = NAME_W * s.count("{06fe0000}")
        return w + sum(adv.get(ord(c), 10) for c in bmg.CODE.sub("", s))

    text = RULES.read_text(encoding="utf-8")
    rules = parse_rules(text)
    cache: dict[str, list[str]] = {}
    errors, show, fills = 0, [], {}
    seen, skipped = set(), 0
    for r in rules:
        where = f"line {r['line']} ({r['file']} {r['msg']} {r['p0']}-{r['p1']})"
        game = "st" if r["file"].startswith("st:") else "ph"
        if game not in games:
            skipped += 1; continue
        fs, adv = games[game]
        fname = r["file"][3:] if game == "st" else r["file"]
        key = (r["file"], r["msg"], r["p0"], r["crc"], "drawn" in r["flags"], "free" in r["flags"])   # (free / drawn: Phantom Zelda's two ways; the CRC: each language's page has its own rule)
        if key in seen:
            print(f"{where}: duplicate rule"); errors += 1
        seen.add(key)
        # the page in each language the cartridge carries (Spirit Tracks: English, French, Spanish); the rule is for the
        # one whose page has its CRC (English when none has, for the messages below)
        found = None
        for lang in (("English", "French", "Spanish") if game == "st" else ("English",)):
            ck = (r["file"], lang)
            if ck not in cache:
                path = f"{lang}/Message/{fname}.bmg"
                cache[ck] = bmg.parse(fs[path]) if path in fs else []
            msgs = cache[ck]
            if r["msg"] >= len(msgs): continue
            pages = bmg.pages(msgs[r["msg"]])
            if r["p1"] >= len(pages): continue
            if found is None or bmg.crc("\n".join(pages[r["p0"]:r["p1"] + 1])) == r["crc"]:
                found = (lang, pages)
                if bmg.crc("\n".join(pages[r["p0"]:r["p1"] + 1])) == r["crc"]: break
        if found is None:
            print(f"{where}: no such message or page"); errors += 1; continue
        lang, pages = found
        orig = "\n".join(pages[r["p0"]:r["p1"] + 1])
        c = bmg.crc(orig)
        if r["crc"] != c:
            if r["crc"] == "00000000" and a.fill:
                fills[r["line"]] = c
            else:
                print(f"{where}: CRC {r['crc']} doesn't match the ROM ({c})"); errors += 1
        last = r["p1"] == len(pages) - 1
        want = codes(orig)
        for scheme in ("kbm", "xbox", "ps"):
            src = r["kbm"] if scheme == "kbm" or r["pad"] is None else r["pad"]
            try:
                lines = expand(src, scheme, lang)
            except (ValueError, KeyError) as ex:
                print(f"{where} [{scheme}]: {ex}"); errors += 1; continue
            got = codes("\n".join(lines))
            if got != want:
                print(f"{where} [{scheme}]: codes {got} != original {want}"); errors += 1
            if not last and len(lines) % 3:
                pass   # padded to whole pages when applied
            for ln in lines:
                w = width(ln, adv)
                if w > LIMIT:
                    print(f"{where} [{scheme}]: {w}px > {LIMIT}: {ln!r}"); errors += 1
            if a.show and scheme != "ps":
                show.append(f"== {where} [{scheme}]\n--- original\n{orig}\n--- new\n" + "\n".join(lines) + "\n")
    if fills:
        out = text.split("\n")
        for ln, c in fills.items():
            out[ln - 1] = out[ln - 1].replace("00000000", c)
        RULES.write_text("\n".join(out), encoding="utf-8")
        print(f"filled {len(fills)} CRCs")
    if a.show:
        Path(a.show).write_text("\n".join(show), encoding="utf-8")
    print(f"{len(rules) - skipped} rules checked ({skipped} skipped: no ROM for their game), {errors} problems")
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
