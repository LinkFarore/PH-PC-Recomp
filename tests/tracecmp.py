"""Find the first instruction where recompiled C and Unicorn diverge.

  python tests/tracecmp.py <decomp> --func f_ov011_02118628 [--seed 4] [--trial 0]
Uses build/trace/libtrace.so (built with -DRECOMP_TRACE).
"""
from __future__ import annotations

import argparse
import ctypes as C
import sys
from pathlib import Path

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR

sys.path.insert(0, str(Path(__file__).parent))
import difftest as D  # noqa: E402


class TraceEnt(C.Structure):
    _fields_ = [("pc", C.c_uint32), ("r", C.c_uint32 * 15), ("flags", C.c_uint32)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("decomp", type=Path)
    ap.add_argument("--func", required=True)
    ap.add_argument("--seed", type=int, default=2)
    ap.add_argument("--trials", type=int, default=30)
    ap.add_argument("--lib", type=Path, default=D.ROOT / "build/trace/libtrace.so")
    args = ap.parse_args()
    db = D.Database(args.decomp)
    hz = D.Harness(db, args.lib, args.seed)
    L = hz.lib
    L.t_trace_buf.restype = C.POINTER(TraceEnt)
    f = next(f for f in db.all_functions() if f.cname == args.func or f.name == args.func)
    mods = hz.loaded_set(f.module)
    hz.reseed(args.seed * 7 + hash(tuple(m.name for m in mods)) % 100000)
    img = hz.build_image(mods)

    utrace = []

    def hook(uc, addr, size, data):
        regs = [uc.reg_read(UC_ARM_REG_R0 + i) for i in range(13)]
        regs += [uc.reg_read(UC_ARM_REG_SP), uc.reg_read(UC_ARM_REG_LR)]
        cp = uc.reg_read(UC_ARM_REG_CPSR)
        utrace.append((addr, regs, (cp >> 28) & 0xF))

    hz.uc.hook_add(UC_HOOK_CODE, hook)
    for trial in range(args.trials):
        hz.reseed(args.seed * 1000003 + f.addr * 31 + trial)
        utrace.clear()
        L.t_trace_alloc(2_000_000)
        res, info = hz.run_one(f, img, mods)
        if res != "MISMATCH":
            continue
        print(f"trial {trial}: {info}")
        n = L.t_trace_count()
        buf = L.t_trace_buf()
        ct = [(buf[i].pc, list(buf[i].r), buf[i].flags) for i in range(n)]
        # Unicorn reports Thumb BL pairs as one instruction; C traces at instruction starts too.
        ui = 0
        for ci, (pc, regs, fl) in enumerate(ct):
            if ui >= len(utrace):
                print(f"unicorn trace ended at C step {ci} pc={pc:08x}")
                return
            upc, uregs, ufl = utrace[ui]
            if upc != pc or uregs != regs or ufl != fl:
                prev = ct[ci - 1][0] if ci else 0
                print(f"divergence at step {ci}: C pc={pc:08x} uc pc={upc:08x} (previous instruction {prev:08x})")
                for r in range(15):
                    if regs[r] != uregs[r]:
                        print(f"   r{r}: C={regs[r]:08x} uc={uregs[r]:08x}")
                if fl != ufl:
                    print(f"   flags NZCV: C={fl:04b} uc={ufl:04b}")
                for k in range(max(0, ci - 6), ci + 1):
                    print(f"   step {k}: C {ct[k][0]:08x}   uc {utrace[k][0]:08x}" if k < len(utrace) else "")
                return
            ui += 1
        print("traces identical; difference is in memory only (store semantics)")
        return
    print("no mismatch reproduced")


if __name__ == "__main__":
    main()
