"""Recompiler driver.

  python recomp.py <decomp> --func NAME|ADDR      print C for one function
  python recomp.py <decomp> --out gen/ [--modules main,ov059]   emit C files
"""
from __future__ import annotations

import argparse
import zlib
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from db import Database, Function  # noqa: E402
from translate import Translator  # noqa: E402

CHUNK = 400  # functions per generated .c file


def find(db: Database, key: str):
    if key in db.by_name:
        return db.by_name[key]
    mod, _, addr = key.partition(":")
    if addr:
        m = db.modules[mod]
        return db.function_at(m, int(addr, 16))
    a = int(key, 16)
    for m in db.modules.values():
        f = db.function_at(m, a)
        if f:
            return f
    raise SystemExit(f"no function {key}")


def load_hle(path: Path) -> dict:
    hle = {}
    if path.exists():
        for line in path.read_text().splitlines():
            line = line.split("#")[0].strip()
            if not line:
                continue
            loc, mode, fn = line.split()
            mod, addr = loc.split(":")
            hle[(mod, int(addr, 16))] = (mode, fn)
    return hle


def emit(db: Database, out: Path, modules: list[str]):
    # one hook list per game and revision: hle.txt is Phantom Hourglass; Spirit Tracks (game code BKI*) uses
    # hle_st.txt for the decomp's "usa" (Rev 0) and hle_st_usa1.txt for the tools/rev1 config (Rev 1)
    if db.game_code.startswith("BKI"):
        name = "hle_st_usa1.txt" if db.version == "usa1" else "hle_st.txt"
    else:   # Phantom Hourglass: hle.txt for USA, hle_ph_<version>.txt for another release (the same hooks moved; tools
            # and checks in TECHNICAL.md, "Other releases")
        name = f"hle_ph_{db.version}.txt" if db.version != "usa" else "hle.txt"
    hle = load_hle(Path(__file__).parent / name)
    out.mkdir(parents=True, exist_ok=True)
    stats = Counter()

    def tr(f):
        t = Translator(db, f)
        if f.dsprot:
            # DS Protect: the ROM holds this function RC4-encrypted; the game decrypts it
            # in place, runs it and encrypts it again, and its code hides pointers behind
            # offsets. A translation of the stored bytes is meaningless, so it always runs
            # on the interpreter from whatever is in RAM, exactly as the DS would.
            return (f"void {f.cname}(Cpu *c) {{ rt_interp_fn(c, 0x{f.addr | int(f.thumb):08x}u); }}", set(), t)
        hl = hle.get((f.module.name, f.addr))
        if hl and hl[0] == "replace":
            return f"void {hl[1]}(Cpu *c);\nvoid {f.cname}(Cpu *c) {{ {hl[1]}(c); }}", set(), t
        if hl:
            body = t.translate().replace(f"void {f.cname}(Cpu *c) {{", f"void {f.cname}_orig(Cpu *c) {{", 1)
            # also reachable by the hook's own name (<hook>_orig), so runtime code doesn't
            # depend on the address, which can differ between revisions
            return (body + f"\nvoid {hl[1]}(Cpu *c);\nvoid {f.cname}(Cpu *c) {{ {hl[1]}(c); }}"
                    + f"\nvoid {hl[1]}_orig(Cpu *c) {{ {f.cname}_orig(c); }}"), t.externs, t
        return t.translate(), t.externs, t

    # Pass 1: translate everything. Branches into the middle of another function
    # (shared tails in the compiler runtime library) get an extra entry point,
    # translated as its own function; callers are retranslated to call it directly.
    results = {}   # (module, addr) -> (body, externs, translator); Function is unhashable
    fobj = {}
    key = lambda f: (f.module.name, f.addr)
    for mname in modules:
        for f in db.modules[mname].functions:
            results[key(f)] = tr(f); fobj[key(f)] = f
    extra: dict[str, list] = {}
    while True:
        want = set()
        for r in results.values():
            want |= r[2].mid_targets
        new = [k for k in want if k not in db.mid_entries and k[0] in modules]
        if not new:
            break
        for mname, a in sorted(new):
            parent = db.function_at(db.modules[mname], a)
            fn = Function(f"{parent.name}_at_{a:08x}", a, parent.end - a, parent.thumb, parent.module)
            db.mid_entries[(mname, a)] = fn
            extra.setdefault(mname, []).append(fn)
            results[key(fn)] = None; fobj[key(fn)] = fn
        for k in list(results):
            if results[k] is None or results[k][2].mid_targets:
                results[k] = tr(fobj[k])
    if db.mid_entries:
        print(f"{len(db.mid_entries)} extra entry points: " +
              ", ".join(f"{m}:{a:08x}" for m, a in sorted(db.mid_entries)))

    warns = []
    table = []
    for mname in modules:
        m = db.modules[mname]
        funcs = m.functions
        groups = [funcs[ci:ci + CHUNK] for ci in range(0, len(funcs), CHUNK)]
        names = [f"{mname}_{k:03d}.c" for k in range(len(groups))]
        if extra.get(mname):
            groups.append(extra[mname]); names.append(f"{mname}_mid.c")
        for chunk, fname in zip(groups, names):
            bodies, externs = [], set()
            for f in chunk:
                body, ex, t = results[key(f)]
                bodies.append(body)
                externs |= ex
                stats["funcs"] += 1
                stats["switch"] += t.need_switch
                warns += [f"{f.cname}: {w}" for w in t.warnings]
                table.append(f)
            defined = {f.cname for f in chunk}
            protos = [f"void {e}(Cpu *c);" for e in sorted(externs - defined)]
            protos += [f"void {f.cname}(Cpu *c);" for f in chunk]
            src = "#include \"arm.h\"\n\n" + "\n".join(protos) + "\n\n" + "\n\n".join(bodies) + "\n"
            path = out / fname
            if not path.exists() or path.read_text() != src:
                path.write_text(src)
    # function table: (module id, address, size, thumb, fn)
    mods = list(db.modules)
    lines = ["#include \"arm.h\"", "#include \"functable.h\"", ""]
    lines += [f"void {f.cname}(Cpu *c);" for f in table]
    lines.append("const FuncEntry g_funcs[] = {")
    for f in table:
        o = f.addr - f.module.base
        sig = [int.from_bytes(f.module.data[o + 4 * k:o + 4 * k + 4].ljust(4, b"\0"), "little") for k in range(4)]
        crc = zlib.crc32(f.module.data[o:o + f.size])
        lines.append(f"    {{{mods.index(f.module.name)}, 0x{f.addr:08x}u, 0x{f.size:x}u, {int(f.thumb)}, {f.cname}, "
                     f"{{0x{sig[0]:08x}u, 0x{sig[1]:08x}u, 0x{sig[2]:08x}u, 0x{sig[3]:08x}u}}, 0x{crc:08x}u}},")
    lines.append("};")
    lines.append(f"const unsigned g_num_funcs = {len(table)};")
    ip = [f for f in table if getattr(f, "dsprot", False)]
    lines.append("const u32 g_interp_funcs[] = {" + ", ".join(f"0x{f.addr:08x}u" for f in ip) + (", " if ip else "") + "0};")
    lines.append(f"const unsigned g_num_interp_funcs = {len(ip)};")
    # per-module fingerprints: first word of 8 functions spread across the module's
    # code, used to tell which overlay of a slot is resident
    fpa, fpv = [], []
    for n in mods:
        m = db.modules[n]
        fs = [f for f in m.functions if f.size >= 8]
        pick = [fs[(k * len(fs)) // 8] for k in range(8)] if len(fs) >= 8 else fs
        a = [f.addr for f in pick] + [0] * (8 - len(pick))
        v = [m.u32(f.addr) for f in pick] + [0] * (8 - len(pick))
        fpa.append("{" + ", ".join(f"0x{x:08x}u" for x in a) + "}")
        fpv.append("{" + ", ".join(f"0x{x:08x}u" for x in v) + "}")
    lines.append(f"const u32 g_module_fp_addr[][8] = {{{', '.join(fpa)}}};")
    lines.append(f"const u32 g_module_fp_val[][8] = {{{', '.join(fpv)}}};")
    lines.append(f"const unsigned g_num_modules = {len(mods)};")
    lines.append("const char *const g_module_names[] = {" + ", ".join(f'"{n}"' for n in mods) + "};")
    # which ROM this code was made from: the runtime refuses any other game or revision
    lines.append(f'const char g_gen_game_code[5] = "{db.game_code[:4]}";')
    lines.append(f"const int g_gen_rom_version = {db.rom_version};")
    (out / "functable.c").write_text("\n".join(lines) + "\n")
    (out / "warnings.txt").write_text("\n".join(warns) + "\n")
    print(f"emitted {stats['funcs']} functions ({stats['switch']} with computed jumps), {len(warns)} warnings")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("decomp", type=Path)
    ap.add_argument("--func")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--modules", default="all")
    ap.add_argument("--version", help="the decomp's release to read (default: usa, or ST's usa1 when present); eur for PH Europe")
    args = ap.parse_args()
    db = Database(args.decomp, args.version)
    if args.func:
        t = Translator(db, find(db, args.func))
        print(t.translate())
        for w in t.warnings:
            print("// WARN", w)
        return
    mods = list(db.modules) if args.modules == "all" else args.modules.split(",")
    emit(db, args.out, mods)
    from arm7gen import generate   # the ARM7's compiled blocks (an empty table for a game without a block list)
    generate(db.root, db.version, db.game_code, args.out)


if __name__ == "__main__":
    main()
