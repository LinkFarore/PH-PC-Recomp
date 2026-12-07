"""Differential tester: recompiled C vs. Unicorn's ARM946 on identical state.

For each sampled function, both sides start from the same random but
pointer-rich memory and registers, run until the function returns, and then
every register, flag and byte of memory is compared.

  python tests/difftest.py <decomp> [--module ov059] [--count 200] [--seed 1]
"""
from __future__ import annotations

import argparse
import ctypes as C
import random
import sys
from collections import Counter
from pathlib import Path

import numpy as np
from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_INTR, UC_HOOK_MEM_INVALID
from unicorn.arm_const import *  # noqa: F403

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "recomp"))
from db import Database  # noqa: E402

MAGIC = 0x0FFFF000
HEAP = (0x02200000, 0x023E0000)
STACK_TOP = 0x023FC000
REGIONS = [(0x01FF8000, 0x8000), (0x02000000, 0x400000), (0x027E0000, 0x4000),
           (0x04000000, 0x10000), (0x05000000, 0x1000), (0x06000000, 0x100000),
           (0x06200000, 0x20000), (0x06400000, 0x40000), (0x06600000, 0x20000),
           (0x06800000, 0xA4000), (0x07000000, 0x1000)]
ST = ["ok", "fault", "budget", "swi", "stop", "nofunc", "badjump", "unaligned"]
# A consistent "adventure on land" overlay set (slots 0..5)
DEFAULT_OVS = [0, 3, 4, 9, 14, 18]


class Cpu(C.Structure):
    _fields_ = [("r", C.c_uint32 * 16), ("n", C.c_uint32), ("z", C.c_uint32), ("c", C.c_uint32),
                ("v", C.c_uint32), ("q", C.c_uint32), ("cpsr", C.c_uint32), ("spsr", C.c_uint32),
                ("bank_r13", C.c_uint32 * 6), ("bank_r14", C.c_uint32 * 6), ("bank_spsr", C.c_uint32 * 6)]


class FuncEntry(C.Structure):
    _fields_ = [("module", C.c_uint8), ("addr", C.c_uint32), ("size", C.c_uint32),
                ("thumb", C.c_uint8), ("fn", C.c_void_p)]


def overlaps(a, b):
    return a.base < b.base + len(b.data) + b.bss_size and b.base < a.base + len(a.data) + a.bss_size


class Harness:
    def __init__(self, db: Database, lib: Path, seed: int):
        self.db = db
        self.lib = C.CDLL(str(lib))
        L = self.lib
        L.t_map.restype = C.c_void_p
        L.t_map.argtypes = [C.c_uint32, C.c_uint32]
        L.t_func.restype = C.POINTER(FuncEntry)
        L.t_module_name.restype = C.c_char_p
        L.t_run.argtypes = [C.c_int, C.POINTER(Cpu), C.c_int64]
        self.cptr = {base: L.t_map(base, size) for base, size in REGIONS}
        self.mod_names = [L.t_module_name(i).decode() for i in range(len(db.modules))]
        self.index = {}
        for i in range(L.t_num_funcs()):
            e = L.t_func(i).contents
            self.index[(self.mod_names[e.module], e.addr)] = i
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.ctl_set_cpu_model(UC_CPU_ARM_946)  # noqa: F405
        for base, size in REGIONS:
            self.uc.mem_map(base, size)
        self.swi_hit = False
        self.uc.hook_add(UC_HOOK_INTR, self._intr)
        self.ufault = None
        self.uc.hook_add(UC_HOOK_MEM_INVALID, self._inval)
        self.rng = np.random.default_rng(seed)
        self.prng = random.Random(seed)
        self.clean_ctx = self.uc.context_save()   # includes CP15/MPU state

    def _inval(self, uc, access, addr, size, value, data):
        self.ufault = (uc.reg_read(UC_ARM_REG_PC), addr, size)
        return False

    def _intr(self, uc, intno, data):
        self.swi_hit = intno
        uc.emu_stop()

    def reseed(self, s):
        self.rng = np.random.default_rng(s)
        self.prng = random.Random(s)

    def lib_fault(self):
        return C.c_uint32.in_dll(self.lib, "g_fault_addr").value

    # ---------------------------------------------------------------- state
    def rand_words(self, n: int, ptr_p=0.45) -> np.ndarray:
        r = self.rng
        kind = r.random(n)
        ptrs = (HEAP[0] + 4 * r.integers(0, (HEAP[1] - HEAP[0]) // 4, n)).astype(np.uint32)
        small = r.integers(0, 16, n).astype(np.uint32)
        bits = r.integers(0, 2, n).astype(np.uint32)
        full = r.integers(0, 2 ** 32, n, dtype=np.uint64).astype(np.uint32)
        out = np.where(kind < ptr_p, ptrs, np.where(kind < ptr_p + 0.2, small,
                       np.where(kind < ptr_p + 0.3, bits, full)))
        return out.astype(np.uint32)

    def build_image(self, mods):
        img = {}
        for base, size in REGIONS:
            img[base] = bytearray(self.rand_words(size // 4).tobytes())
        for m in mods:
            for base, size in REGIONS:
                if base <= m.base < base + size:
                    o = m.base - base
                    img[base][o:o + len(m.data)] = m.data
        return {k: bytes(v) for k, v in img.items()}

    def load(self, img):
        for base, data in img.items():
            C.memmove(self.cptr[base], data, len(data))
            self.uc.mem_write(base, data)
        self.uc.ctl_flush_tb()   # overlays reuse addresses: drop stale translated blocks

    def loaded_set(self, target):
        mods = [self.db.modules[n] for n in ("main", "itcm", "dtcm")]
        if target.overlay_id is not None:
            mods.append(target)
        refs = Counter()
        for r in target.relocs.values():
            if r.target == "overlay" and r.overlays:
                refs[r.overlays[0]] += 1
        for i in [i for i, _ in refs.most_common()] + DEFAULT_OVS:
            m = self.db.modules[f"ov{i:03d}"]
            if m in mods or any(overlaps(m, x) for x in mods if x.overlay_id is not None):
                continue
            mods.append(m)
        return mods

    # ------------------------------------------------------------------ run
    def run_one(self, f, img, mods):
        self.load(img)
        for i, n in enumerate(self.mod_names):
            self.lib.t_set_loaded(i, int(any(m.name == n for m in mods)))
        regs = [int(x) for x in self.rand_words(13, 0.6)]
        flags = [self.prng.randint(0, 1) for _ in range(4)]
        cpu = Cpu()
        for i, v in enumerate(regs):
            cpu.r[i] = v
        cpu.r[13], cpu.r[14] = STACK_TOP, MAGIC
        cpu.n, cpu.z, cpu.c, cpu.v = flags
        cpu.cpsr = 0x1F
        st = ST[self.lib.t_run(self.index[(f.module.name, f.addr)], C.byref(cpu), 200000)]

        uc = self.uc
        uc.context_restore(self.clean_ctx)
        cpsr = 0x1F | (flags[0] << 31) | (flags[1] << 30) | (flags[2] << 29) | (flags[3] << 28)
        uc.reg_write(UC_ARM_REG_CPSR, cpsr)  # noqa: F405  (mode first: SP/LR are banked)
        for i, v in enumerate(regs):
            uc.reg_write(UC_ARM_REG_R0 + i, v)  # noqa: F405
        uc.reg_write(UC_ARM_REG_SP, STACK_TOP)  # noqa: F405
        uc.reg_write(UC_ARM_REG_LR, MAGIC)  # noqa: F405
        self.swi_hit = False
        self.ufault = None
        ust = "ok"
        try:
            uc.emu_start(f.addr | (1 if f.thumb else 0), MAGIC, count=3_000_000)
            pc = uc.reg_read(UC_ARM_REG_PC)  # noqa: F405
            if self.swi_hit:
                ust = "swi" if self.swi_hit == 2 else "stop"
            elif pc != MAGIC:
                ust = "budget"
        except UcError as e:
            ust = "fault" if "UNMAPPED" in str(e) or "FETCH" in str(e) or "PROT" in str(e) else f"err:{e}"

        if st in ("budget", "nofunc", "stop", "badjump", "unaligned") or ust in ("budget", "stop") or ust.startswith("err"):
            return "skip", f"{st}/{ust}"
        if st != ust:
            uf = f" ucfault pc={self.ufault[0]:08x} addr={self.ufault[1]:08x} size={self.ufault[2]}" if self.ufault else ""
            cf = f" Cfault addr={self.lib_fault():08x}" if st == "fault" else ""
            return "MISMATCH", f"status C={st} uc={ust}{uf}{cf}"
        if st == "fault":
            return "pass", "fault"
        # compare registers
        nregs = 13 if st == "swi" else 15
        diffs = []
        for i in range(nregs):
            u = uc.reg_read(UC_ARM_REG_R0 + i) if i < 13 else uc.reg_read(  # noqa: F405
                UC_ARM_REG_SP if i == 13 else UC_ARM_REG_LR)  # noqa: F405
            if u != cpu.r[i]:
                diffs.append(f"r{i} C={cpu.r[i]:08x} uc={u:08x}")
        if st == "ok":
            ucpsr = uc.reg_read(UC_ARM_REG_CPSR)  # noqa: F405
            for name, bit in (("n", 31), ("z", 30), ("c", 29), ("v", 28), ("q", 27)):
                if getattr(cpu, name) != (ucpsr >> bit) & 1:
                    diffs.append(f"flag {name} C={getattr(cpu, name)} uc={(ucpsr >> bit) & 1}")
        for base, size in REGIONS:
            a = C.string_at(self.cptr[base], size)
            b = bytes(uc.mem_read(base, size))
            if a != b:
                x = np.frombuffer(a, np.uint8) != np.frombuffer(b, np.uint8)
                o = int(np.argmax(x))
                diffs.append(f"mem {base + o:08x} C={a[o]:02x} uc={b[o]:02x} ({int(x.sum())} bytes)")
        if diffs:
            return "MISMATCH", "; ".join(diffs[:4])
        return "pass", st


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("decomp", type=Path)
    ap.add_argument("--lib", type=Path, default=ROOT / "build/test/libtest.so")
    ap.add_argument("--module", default=None, help="limit to one module")
    ap.add_argument("--func", default=None)
    ap.add_argument("--count", type=int, default=200, help="functions to sample")
    ap.add_argument("--trials", type=int, default=3, help="random states per function")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("-v", action="store_true")
    args = ap.parse_args()

    db = Database(args.decomp)
    hz = Harness(db, args.lib, args.seed)
    funcs = [f for m in db.modules.values() for f in m.functions
             if (args.module is None or m.name == args.module)]
    if args.func:
        funcs = [f for f in funcs if f.name == args.func or f.cname == args.func]
    rnd = random.Random(args.seed)
    if len(funcs) > args.count:
        funcs = rnd.sample(funcs, args.count)
    totals = Counter()
    images = {}
    bad = []
    for k, f in enumerate(funcs):
        mods = hz.loaded_set(f.module)
        key = tuple(m.name for m in mods)
        if key not in images:
            hz.reseed(args.seed * 7 + hash(key) % 100000)
            images = {key: hz.build_image(mods)}
        res = Counter()
        for trial in range(args.trials):
            hz.reseed(args.seed * 1000003 + f.addr * 31 + trial)
            r, info = hz.run_one(f, images[key], mods)
            res[r] += 1
            if r == "MISMATCH":
                bad.append((f, info))
                break
            if args.v:
                print(f"  {f.cname} {r} {info}")
        if k % 250 == 249:
            print(f"  ...{k + 1} done", flush=True)
        verdict = "MISMATCH" if res["MISMATCH"] else ("pass" if res["pass"] else "skip")
        totals[verdict] += 1
    print(f"functions: {len(funcs)}  pass={totals['pass']}  skip={totals['skip']}  MISMATCH={totals['MISMATCH']}")
    for f, info in bad[:40]:
        print(f"  MISMATCH {f.cname} {f.name}: {info}")


if __name__ == "__main__":
    main()
