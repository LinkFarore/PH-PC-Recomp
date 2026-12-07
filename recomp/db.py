"""Module database: binaries, functions, relocations and symbols for every
ARM9 module of Phantom Hourglass, read from a built zeldaret/ph checkout."""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from pathlib import Path

import yaml

# the kind's arguments can nest parentheses (ST: dsprot=(size,key)), so match up to " addr:"
SYM_RE = re.compile(r"^(\S+) kind:(\w+)(?:\((.*)\))? addr:0x([0-9a-f]+)")
REL_RE = re.compile(r"^from:0x([0-9a-f]+) kind:(\w+) to:0x([0-9a-f]+) module:(\w+)(?:\(([\d,]*)\))?")


@dataclass
class Function:
    name: str
    addr: int
    size: int
    thumb: bool
    module: "Module"
    dsprot: bool = False   # DS Protect: stored encrypted, decrypted in RAM only while it runs

    @property
    def end(self) -> int:
        return self.addr + self.size

    @property
    def cname(self) -> str:
        return f"f_{self.module.name}_{self.addr:08x}"


@dataclass
class Reloc:
    src: int
    kind: str          # arm_call, thumb_call, arm_call_thumb, thumb_call_arm, load, ...
    dst: int
    target: str        # main | itcm | dtcm | overlay | overlays
    overlays: tuple[int, ...] = ()


@dataclass
class Module:
    name: str          # main, itcm, dtcm, ov000 ...
    base: int
    data: bytes
    bss_size: int = 0
    overlay_id: int | None = None
    functions: list[Function] = field(default_factory=list)
    relocs: dict[int, Reloc] = field(default_factory=dict)
    symbols: dict[int, str] = field(default_factory=dict)
    labels: dict[int, bool] = field(default_factory=dict)   # addr -> thumb (code labels)
    data_syms: set[int] = field(default_factory=set)        # addrs of data symbols

    @property
    def end(self) -> int:
        return self.base + len(self.data)

    def contains(self, addr: int) -> bool:
        return self.base <= addr < self.end

    def u16(self, addr: int) -> int:
        o = addr - self.base
        return self.data[o] | self.data[o + 1] << 8

    def u32(self, addr: int) -> int:
        o = addr - self.base
        return int.from_bytes(self.data[o:o + 4], "little")


class Database:
    def __init__(self, decomp: Path, version: str | None = None):
        self.root = Path(decomp)
        # "usa" is the decomp's USA build (PH, and ST Rev 0); "usa1" is ST Rev 1 built by tools/rev1.
        if version is None:
            version = "usa1" if (self.root / "config" / "usa1").is_dir() else "usa"
        self.version = version
        ext = self.root / "extract" / version
        hdr = yaml.safe_load((ext / "header.yaml").read_text()) if (ext / "header.yaml").exists() else {}
        self.game_code = str(hdr.get("gamecode", ""))   # AZE* Phantom Hourglass, BKI* Spirit Tracks
        self.rom_version = int(hdr.get("rom_version", 0))
        cfg = self.root / "config" / version / "arm9"
        self.modules: dict[str, Module] = {}
        # extra entry points inside functions that other code branches into
        self.mid_entries: dict[tuple[str, int], Function] = {}

        arm9 = yaml.safe_load((ext / "arm9/arm9.yaml").read_text())
        self.entry = arm9["entry_function"]
        self.main_bss = (arm9["bss_start"], arm9["bss_end"])
        self._add(Module("main", arm9["base_address"], (ext / "arm9/arm9.bin").read_bytes()), cfg)
        for name in ("itcm", "dtcm"):
            y = yaml.safe_load((ext / f"arm9/{name}.yaml").read_text())
            m = Module(name, y["base_address"], (ext / f"arm9/{name}.bin").read_bytes(), y.get("bss_size", 0))
            self._add(m, cfg / name)
        ovs = yaml.safe_load((ext / "arm9_overlays/overlays.yaml").read_text())["overlays"]
        self.overlay_info = {o["id"]: o for o in ovs}
        for o in ovs:
            name = f"ov{o['id']:03d}"
            m = Module(name, o["base_address"], (ext / "arm9_overlays" / o["file_name"]).read_bytes(),
                       o["bss_size"], o["id"])
            self._add(m, cfg / "overlays" / name)

        self.by_name = {}
        for m in self.modules.values():
            for f in m.functions:
                self.by_name.setdefault(f.name, f)

    def _add(self, m: Module, d: Path):
        for line in (d / "symbols.txt").read_text().splitlines():
            s = SYM_RE.match(line)
            if not s:
                continue
            name, kind, args, addr = s.group(1), s.group(2), s.group(3) or "", int(s.group(4), 16)
            if kind == "function":
                size = int(re.search(r"size=0x([0-9a-f]+)", args).group(1), 16)
                m.functions.append(Function(name, addr, size, args.startswith("thumb"), m, "dsprot" in args))
            elif kind == "label":
                m.labels[addr] = args.startswith("thumb")
            elif kind in ("data", "bss"):
                m.data_syms.add(addr)
            m.symbols.setdefault(addr, name)
        m.functions.sort(key=lambda f: f.addr)
        for line in (d / "relocs.txt").read_text().splitlines():
            r = REL_RE.match(line)
            if r:
                ovl = tuple(int(x) for x in r.group(5).split(",")) if r.group(5) else ()
                m.relocs[int(r.group(1), 16)] = Reloc(int(r.group(1), 16), r.group(2), int(r.group(3), 16),
                                                     r.group(4), ovl)
        self.modules[m.name] = m

    # ---- lookup helpers -------------------------------------------------
    def module_for(self, reloc: Reloc, src_module: Module) -> list[Module]:
        """Candidate modules a relocation's target can live in."""
        if reloc.target in ("main", "itcm", "dtcm"):
            return [self.modules[reloc.target]]
        if reloc.target == "overlay":
            return [self.modules[f"ov{reloc.overlays[0]:03d}"]] if reloc.overlays else [src_module]
        if reloc.target == "overlays":
            return [self.modules[f"ov{i:03d}"] for i in reloc.overlays]
        return []

    def shared_start(self, addr: int, module: Module) -> bool:
        """Does another overlay than `module` also start a function at addr?"""
        if not hasattr(self, "_ov_starts"):
            self._ov_starts: dict[int, set[str]] = {}
            for m in self.modules.values():
                if m.name.startswith("ov"):
                    for f in m.functions:
                        self._ov_starts.setdefault(f.addr, set()).add(m.name)
        return bool(self._ov_starts.get(addr & ~1, set()) - {module.name})

    def function_at(self, module: Module, addr: int) -> Function | None:
        lo, hi = 0, len(module.functions)
        while lo < hi:
            mid = (lo + hi) // 2
            f = module.functions[mid]
            if f.addr <= addr < f.end:
                return f
            if addr < f.addr:
                hi = mid
            else:
                lo = mid + 1
        return None

    def all_functions(self):
        for m in self.modules.values():
            yield from m.functions


if __name__ == "__main__":
    import sys
    db = Database(Path(sys.argv[1]))
    n = sum(len(m.functions) for m in db.modules.values())
    print(f"{len(db.modules)} modules, {n} functions, entry 0x{db.entry:08x}")
    for m in list(db.modules.values())[:5]:
        print(f"  {m.name:6} base 0x{m.base:08x} size 0x{len(m.data):x} funcs {len(m.functions)} relocs {len(m.relocs)}")
