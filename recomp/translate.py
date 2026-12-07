"""ARMv5TE / Thumb -> C translator for one function at a time.

Each guest function becomes `void f_<module>_<addr>(Cpu *c)`. Guest registers
live in c->r[], flags in c->n/z/c/v/q. Control flow inside a function becomes
labels and gotos; BL becomes a C call; returns become `return`.
"""
from __future__ import annotations

from dataclasses import dataclass, field

from db import Database, Function, Module

COND = ["C_EQ", "C_NE", "C_CS", "C_CC", "C_MI", "C_PL", "C_VS", "C_VC",
        "C_HI", "C_LS", "C_GE", "C_LT", "C_GT", "C_LE", None, None]
DP_NAMES = ["AND", "EOR", "SUB", "RSB", "ADD", "ADC", "SBC", "RSC",
            "TST", "TEQ", "CMP", "CMN", "ORR", "MOV", "BIC", "MVN"]
LOGICAL = {0, 1, 8, 9, 12, 13, 14, 15}


def sx(v: int, bits: int) -> int:
    m = 1 << (bits - 1)
    return (v & (m - 1)) - (v & m)


def ror(v: int, n: int) -> int:
    n &= 31
    return ((v >> n) | (v << (32 - n))) & 0xFFFFFFFF if n else v


def h(v: int) -> str:
    return f"0x{v & 0xFFFFFFFF:08x}u"


@dataclass
class Out:
    addr: int
    size: int
    code: str
    targets: list[int] = field(default_factory=list)   # local static branch targets


class Translator:
    def __init__(self, db: Database, func: Function):
        self.db = db
        self.f = func
        self.m: Module = func.module
        self.thumb = func.thumb
        self.labels: set[int] = set()
        self.need_switch = False
        self.externs: set[str] = set()
        self.warnings: list[str] = []
        self.literals: set[int] = set()
        self.local_call = False   # BL to an address inside this function
        self.local_lr = False   # function sets LR to an address inside itself (mov lr, pc ...)
        self.mid_targets: set[tuple[str, int]] = set()   # (module, addr) branched to mid-function

    # ------------------------------------------------------------------ util
    def rd(self, n: int, pcval: int) -> str:
        return h(pcval) if n == 15 else f"R[{n}]"

    def local(self, a: int) -> bool:
        return self.f.addr <= a < self.f.end

    def resolve(self, target: int, src: int) -> str | None:
        """C function name for a static call/branch target, or None for dynamic."""
        target &= ~1
        rel = self.m.relocs.get(src)
        cands: list[Module]
        if rel is not None and rel.kind.endswith(("call", "call_arm", "call_thumb")):
            cands = self.db.module_for(rel, self.m)
            if len(cands) != 1:
                return None
            target = rel.dst & ~1
            # a call from another module into an overlay, at an address where other
            # overlays (sharing the same load slot) also start a function: which one is
            # loaded is decided at run time, so dispatch on what's there. The decomp's
            # relocation names one overlay, and can name the wrong one (ST: ov024
            # 020c8520 calls the touch-screen UI overlay's start, recorded as ov002; for
            # the map view it is ov006, whose map screen then never existed)
            if cands[0] is not self.m and cands[0].name.startswith("ov") and self.db.shared_start(target, cands[0]):
                return None
        else:
            cands = [self.m] + [self.db.modules[n] for n in ("main", "itcm") if n != self.m.name]
        for mod in cands:
            if mod.contains(target):
                fn = self.db.function_at(mod, target)
                if fn is not None and fn.addr == target:
                    self.externs.add(fn.cname)
                    return fn.cname
                mid = self.db.mid_entries.get((mod.name, target))
                if mid is not None:
                    self.externs.add(mid.cname)
                    return mid.cname
                if fn is not None and fn is not self.f:
                    # branch into the middle of another function (shared tails in
                    # the runtime library, e.g. _dsub -> _dadd): needs an extra entry
                    self.mid_targets.add((mod.name, target))
                return None
        return None

    def call(self, target: int, src: int, ret: int) -> str:
        t = target & ~1
        rel = self.m.relocs.get(src)
        own = rel is None or self.db.module_for(rel, self.m) == [self.m]
        if t != self.f.addr and self.local(t) and bool(target & 1) == self.thumb and own:
            # BL to an address inside this function (Thumb compilers use it as a long
            # branch, or for an internal subroutine): jump there with LR set; a return
            # to the local LR goes through the switch
            self.labels.add(t)
            self.local_lr = True
            self.local_call = True
            return f"R[14] = {h(ret)}; {{ TICK({h(src)}); goto L_{t:08x}; }}"
        name = self.resolve(target, src)
        if name:
            return f"R[14] = {h(ret)}; {name}(c);"
        return f"R[14] = {h(ret)}; rt_call(c, {h(target)});"

    def branch(self, target: int, src: int) -> tuple[str, list[int]]:
        if self.local(target):
            self.labels.add(target)
            return f"{{ TICK({h(src)}); goto L_{target:08x}; }}", [target]
        name = self.resolve(target, src)
        if name:
            return f"{{ {name}(c); return; }}", []
        return f"{{ rt_jump_ext(c, {h(target)}, {h(src)}); return; }}", []

    def jump(self, expr: str, src: int, maybe_local: bool = True) -> str:
        """Computed write to PC.

        Returning (target == our return address) is the fast path. Otherwise the
        target runs, and when it returns the guest continues wherever LR pointed
        at the time of the jump: our caller (a tail call), somewhere inside this
        function (a call with a hand-made return address), or elsewhere."""
        local = "" if maybe_local else f"/*MAYBE_LOCAL:{src:08x}*/"
        if maybe_local:
            self.need_switch = True
            local = (f"if ((_t & ~1u) - {h(self.f.addr)} < {self.f.size}u) {{ _jt = _t & ~1u; _jfrom = {h(src)}; goto L_switch; }} ")
        return (f"{{ u32 _t = {expr}; if ((_t & ~1u) == (ret & ~1u)) return; {local}"
                f"u32 _lr = R[14]; rt_jump_ext(c, _t, {h(src)}); if (g_unwind) return; "
                f"if (((_lr ^ ret) & ~1u) == 0) return; /*LOCAL_LR:{src:08x}*/"
                f"rt_continue_ext(c, _lr, ret, {h(src)}); return; }}")

    def lit32(self, a: int) -> int | None:
        if self.m.contains(a) and self.m.contains(a + 3):
            return self.m.u32(a)
        return None

    # ------------------------------------------------------- control flow
    def literal_of(self, a: int, i: int) -> range | None:
        """Bytes a PC-relative load at `a` reads, if it is one."""
        if self.thumb:
            if (i & 0xF800) == 0x4800:
                ea = ((a + 4) & ~3) + (i & 0xFF) * 4
                return range(ea, ea + 4)
            return None
        cond = i >> 28
        if cond == 0xF:
            return None
        if (i & 0x0E000000) == 0x04000000 and (i >> 16) & 0xF == 15 and i & (1 << 20) and not i & (1 << 25):
            off = i & 0xFFF
            ea = a + 8 + (off if i & (1 << 23) else -off)
            return range(ea, ea + (1 if i & (1 << 22) else 4))
        if (i & 0x0E400090) == 0x00400090 and (i >> 16) & 0xF == 15 and (i >> 5) & 3:
            off = ((i >> 4) & 0xF0) | (i & 0xF)
            ea = a + 8 + (off if i & (1 << 23) else -off)
            sh = (i >> 5) & 3
            return range(ea, ea + (8 if (sh == 2 and not i & (1 << 20)) else 2))
        return None

    def flow_arm(self, a: int, i: int):
        """(falls_through, local_targets) for an ARM instruction."""
        cond = i >> 28
        cnd = cond not in (0xE, 0xF)
        if cond == 0xF:
            if (i & 0x0E000000) == 0x0A000000 or (i & 0x0D70F000) == 0x0550F000:
                return True, []
            return False, []
        bits = (i >> 25) & 7
        if bits == 5:
            t = a + 8 + (sx(i & 0xFFFFFF, 24) << 2)
            if i & (1 << 24):
                return True, [t] if self.local(t) else []
            return cnd, [t] if self.local(t) else []
        if (i & 0x0FFFFFF0) == 0x012FFF10:
            return cnd, []
        if bits == 4:
            return (cnd or not (i & (1 << 20) and i & 0x8000)), []
        if bits in (2, 3):
            if bits == 3 and i & 0x10:
                return False, []
            return (cnd or not (i & (1 << 20) and (i >> 12) & 0xF == 15)), []
        if bits == 6 or (bits == 7 and not i & (1 << 24) and not i & 0x10):
            return False, []
        if bits in (0, 1) and (i >> 12) & 0xF == 15:
            op = (i >> 21) & 0xF
            misc = bits == 0 and ((i & 0x0F900000) == 0x01000000 or (i & 0x0E000090) == 0x00000090)
            if not misc and op not in (8, 9, 10, 11):
                if (i & 0x0FFFF000) == 0x008FF000 or (i & 0x0FEFF000) == 0x008FF000:
                    # add pc, pc, rX, lsl #2: an inline table of instructions follows.
                    # Size it from the guarding 'cmp rX, #N' (N+1 entries); otherwise
                    # take entries while they are branches or returns.
                    tg = [a + 4, a + 8]
                    rx = i & 0xF
                    n = None
                    for back in (range(4, 24, 4) if (i >> 28) == 0x9 else ()):   # only 'addls'
                        if not self.local(a - back):
                            break
                        j = self.m.u32(a - back)
                        if (j & 0x0FFFF000) == (0x03500000 | (rx << 16)):   # cmp rX, #imm
                            n = ror(j & 0xFF, ((j >> 8) & 0xF) * 2) + 1
                            break
                    if n is not None:
                        tg += [a + 8 + 4 * e for e in range(n)]
                    else:
                        k = a + 8
                        while self.local(k + 4):
                            w = self.m.u32(k)
                            is_b = (w & 0x0F000000) == 0x0A000000 and w >> 28 == 0xE
                            is_ret = (w & 0x0FFF8000) == 0x08BD8000 or (w & 0x0FFFFFFF) == 0x012FFF1E
                            if not (is_b or is_ret):
                                break
                            k += 4
                            tg.append(k)
                    self.table_jump = True
                    return cnd, [t for t in tg if self.local(t)]
                return cnd, []
        return True, []

    def flow_thumb(self, a: int, i: int):
        """(size, falls_through, local_targets, data_ranges) for a Thumb instruction."""
        if (i & 0xF800) == 0xF000 and self.local(a + 2):
            j = self.m.u16(a + 2)
            if (j & 0xE800) == 0xE800:
                t = a + 4 + (sx(i & 0x7FF, 11) << 12) + ((j & 0x7FF) << 1)
                local_bl = (j & 0xF800) == 0xF800 and self.local(t)
                return 4, True, [t] if local_bl else [], []
        if (i >> 12) == 13:
            cond = (i >> 8) & 0xF
            if cond == 0xF:
                return 2, True, [], []
            if cond == 0xE:
                return 2, False, [], []
            t = a + 4 + (sx(i & 0xFF, 8) << 1)
            return 2, True, [t] if self.local(t) else [], []
        if (i >> 11) == 0x1C:
            t = a + 4 + (sx(i & 0x7FF, 11) << 1)
            return 2, False, [t] if self.local(t) else [], []
        if (i >> 10) == 0x11:
            op = (i >> 8) & 3
            rd = ((i >> 4) & 8) | (i & 7)
            if op == 3:
                return 2, bool(i & 0x80), [], []
            if op in (0, 2) and rd == 15:
                return (2, False) + self.thumb_switch(a, i)
            return 2, True, [], []
        if (i & 0xFF00) == 0xBD00:
            return 2, False, [], []
        if (i >> 8) == 0xBE:
            return 2, False, [], []
        return 2, True, [], []

    def thumb_switch(self, a: int, i: int):
        """MWCC Thumb switch: add r0, pc; ldrh r0, [r0, #k]; lsls; asrs; add pc, r0
        followed by a table of signed halfword offsets."""
        rs = (i >> 3) & 0xF
        if (i >> 8) & 3 != 0 or rs > 7:
            self.warnings.append(f"unrecognised computed jump at {a:08x}")
            return [], []
        # find 'add rX, pc' a few instructions back
        base = None
        for back in range(2, 14, 2):
            j = self.m.u16(a - back)
            if (j & 0xFF00) == 0x4400 and ((j >> 3) & 0xF) == 15 and (((j >> 4) & 8) | (j & 7)) == rs:
                base = a - back
                break
        if base is None:
            self.warnings.append(f"unrecognised thumb switch at {a:08x}")
            return [], []
        ldrh = self.m.u16(base + 2)
        k = ((ldrh >> 6) & 0x1F) * 2 if (ldrh >> 11) == 0x11 else 0
        tbl = base + 4 + k
        targets, pcv = [], a + 4
        # 1) exact bound: 'cmp rI, #N; bhi default' on the index register rI
        n = None
        prev = self.m.u16(base - 2)
        ri = None
        if (prev & 0xFE00) == 0x1800 and ((prev >> 6) & 7) == ((prev >> 3) & 7):   # adds rT, rI, rI
            ri = (prev >> 3) & 7
        elif (prev & 0xFFC0) == 0x0040:                                            # lsls rT, rI, #1
            ri = (prev >> 3) & 7
        if ri is not None:
            for back in range(4, 24, 2):
                if not self.local(base - back):
                    break
                j = self.m.u16(base - back)
                if (j & 0xFF00) == (0x2800 | (ri << 8)):
                    nxt = [self.m.u16(base - back + k) for k in (2, 4)]
                    if any((x & 0xFF00) in (0xD800, 0xD200) for x in nxt):   # bhi / bcs
                        n = (j & 0xFF) + 1
                    break
        if n is None:
            # 2) the table ends where code resumes: the nearest forward branch
            #    target of the guard code, or the nearest case target
            ends = []
            for back in range(2, 80, 2):
                if not self.local(a - back):
                    break
                j = self.m.u16(a - back)
                pcj = a - back + 4
                if (j >> 12) == 13 and ((j >> 8) & 0xF) < 0xE:
                    t = pcj + (sx(j & 0xFF, 8) << 1)
                elif (j >> 11) == 0x1C:
                    t = pcj + (sx(j & 0x7FF, 11) << 1)
                else:
                    continue
                if t >= tbl:
                    ends.append(t)
            end = min(ends) if ends else self.f.end
            ea = tbl
            while ea + 2 <= end and self.local(ea):
                t = pcv + sx(self.m.u16(ea), 16)
                if not self.local(t):
                    break
                if t >= tbl:
                    end = min(end, t)
                ea += 2
            n = (ea - tbl) // 2
            if not ends:
                self.warnings.append(f"thumb switch without bound at {a:08x} ({n} entries)")
        for e in range(n):
            t = pcv + sx(self.m.u16(tbl + 2 * e), 16)
            if self.local(t):
                targets.append(t)
        self.table_jump = True
        return targets, [range(tbl, tbl + 2 * n)]

    def scan(self):
        """Walk control flow from the entry point. Returns {addr: size} of code."""
        code: dict[int, int] = {}
        for _ in range(4):   # literals found later can block earlier guesses: iterate
            code = {}
            lits: set[int] = set()
            work = [self.f.addr] + [l for l in self.m.labels if self.local(l)]
            while work:
                a = work.pop()
                while self.local(a) and a not in code and a not in self.literals:
                    if self.thumb:
                        i = self.m.u16(a)
                        size, ft, tg, data = self.flow_thumb(a, i)
                        for d in data:
                            lits.update(d)
                    else:
                        i = self.m.u32(a)
                        size = 4
                        ft, tg = self.flow_arm(a, i)
                    lr = self.literal_of(a, i)
                    if lr is not None:
                        lits.update(lr)
                    code[a] = size
                    work.extend(tg)
                    if not ft:
                        break
                    a += size
            if lits <= self.literals:
                break
            self.literals |= lits
        return dict(sorted(code.items()))

    # ------------------------------------------------------------------ main
    def translate(self) -> str:
        self.table_jump = False
        code = self.scan()
        outs: list[Out] = []
        for a, size in code.items():
            if a in self.literals:
                continue
            if self.thumb:
                i = self.m.u16(a)
                if size == 4:
                    outs.append(Out(a, 4, self.t_bl_pair(a, i, self.m.u16(a + 2))))
                else:
                    outs.append(Out(a, 2, self.thumb_ins(a, i)))
            else:
                outs.append(Out(a, 4, self.arm_ins(a, self.m.u32(a))))

        if self.local_lr:
            self.need_switch = True
        import re as _re

        def _lr_fix(mm):
            if not self.local_lr:
                return ""
            return (f"if ((_lr & ~1u) - {h(self.f.addr)} < {self.f.size}u) {{ _jt = _lr & ~1u; "
                    f"_jfrom = 0x{mm.group(1)}u; goto L_switch; }} ")
        def _ml_fix(mm):
            if not self.local_call:
                return ""
            return (f"if ((_t & ~1u) - {h(self.f.addr)} < {self.f.size}u) {{ _jt = _t & ~1u; "
                    f"_jfrom = 0x{mm.group(1)}u; goto L_switch; }} ")
        for o in outs:
            o.code = _re.sub(r"/\*LOCAL_LR:([0-9a-f]{8})\*/", _lr_fix, o.code)
            o.code = _re.sub(r"/\*MAYBE_LOCAL:([0-9a-f]{8})\*/", _ml_fix, o.code)
        starts = {o.addr for o in outs}
        for t in sorted(self.labels):
            if t not in starts:
                self.warnings.append(f"branch into middle of instruction/literal at {t:08x}")
        body = []
        for k, o in enumerate(outs):
            if o.addr in self.labels or self.need_switch:
                body.append(f"L_{o.addr:08x}:;")
            body.append(f"    INS({h(o.addr)}); {o.code}")
            nxt = o.addr + o.size
            if k + 1 < len(outs) and outs[k + 1].addr == nxt:
                continue
            # next emitted instruction is not the fall-through address
            if nxt >= self.f.end:
                tail = self.resolve(nxt | (1 if self.thumb else 0), -1)
                body.append(f"    {{ {tail}(c); return; }}" if tail else
                            f"    {{ rt_jump_ext(c, {h(nxt)}, {h(o.addr)}); return; }}")
            else:
                body.append(f"    rt_bad_jump(c, {h(nxt)}, {h(o.addr)}); return;")
        if self.need_switch:
            sw = ["L_switch:", "    switch (_jt) {"]
            for o in outs:
                sw.append(f"    case {h(o.addr)}: goto L_{o.addr:08x};")
            sw.append("    default: rt_bad_jump(c, _jt, _jfrom); return;\n    }")
            body += sw
        head = [f"void {self.f.cname}(Cpu *c) {{ /* {self.f.name} */",
                "    const u32 ret = R[14];", f"    ENTRY({h(self.f.addr)});"]
        if self.need_switch:
            head.append("    u32 _jt, _jfrom;")
        else:
            head.append("    (void)ret;")
        return "\n".join(head + body + ["}"])

    # =================================================================== ARM
    def arm_ins(self, a: int, i: int) -> str:
        cond = i >> 28
        if cond == 0xF:
            if (i & 0x0E000000) == 0x0A000000:   # BLX imm
                t = (a + 8 + (sx(i & 0xFFFFFF, 24) << 2) + ((i >> 23) & 2)) | 1
                return self.call(t, a, a + 4)
            if (i & 0x0D70F000) == 0x0550F000:   # PLD
                return "/* pld */"
            return f"rt_undef(c, {h(a)}, {h(i)});"
        body = self.arm_body(a, i)
        if cond == 0xE:
            return body
        return f"if ({COND[cond]}) {{ {body} }}"

    def arm_body(self, a: int, i: int) -> str:
        bits = (i >> 25) & 7
        if bits == 0:
            if (i & 0x0FFFFFF0) == 0x012FFF10:  # BX
                rm = i & 0xF
                return self.jump(self.rd(rm, a + 8), a, maybe_local=False)
            if (i & 0x0FFFFFF0) == 0x012FFF30:  # BLX reg
                rm = i & 0xF
                return f"{{ u32 _t = {self.rd(rm, a + 8)}; R[14] = {h(a + 4)}; rt_call(c, _t); }}"
            if (i & 0x0FBF0FFF) == 0x010F0000:  # MRS
                return f"R[{(i >> 12) & 0xF}] = rt_mrs(c, {(i >> 22) & 1});"
            if (i & 0x0FB0FFF0) == 0x0120F000:  # MSR reg
                return f"rt_msr(c, R[{i & 0xF}], {(i >> 16) & 0xF}, {(i >> 22) & 1});"
            if (i & 0x0FFF0FF0) == 0x016F0F10:  # CLZ
                return f"R[{(i >> 12) & 0xF}] = clz32(R[{i & 0xF}]);"
            if (i & 0x0F900FF0) == 0x01000050:  # QADD family
                return self.arm_qadd(i)
            if (i & 0x0F900090) == 0x01000080:  # SMLAxy family
                return self.arm_smla(i)
            if (i & 0x0FC000F0) == 0x00000090:
                return self.arm_mul(i)
            if (i & 0x0F8000F0) == 0x00800090:
                return self.arm_mull(i)
            if (i & 0x0FB00FF0) == 0x01000090:  # SWP
                rn, rd, rm = (i >> 16) & 0xF, (i >> 12) & 0xF, i & 0xF
                if i & (1 << 22):
                    return f"{{ u32 _a = R[{rn}]; u32 _t = rd8(_a); wr8(_a, R[{rm}]); R[{rd}] = _t; }}"
                return f"{{ u32 _a = R[{rn}]; u32 _t = rd32_rot(_a); wr32(_a, R[{rm}]); R[{rd}] = _t; }}"
            if (i & 0x0E000090) == 0x00000090 and (i >> 5) & 3:
                return self.arm_half(a, i)
            if (i & 0x0F900000) == 0x01000000 and not i & (1 << 20):
                return f"rt_undef(c, {h(a)}, {h(i)});"
            return self.arm_dp(a, i)
        if bits == 1:
            if (i & 0x0FB0F000) == 0x0320F000:  # MSR imm
                v = ror(i & 0xFF, ((i >> 8) & 0xF) * 2)
                return f"rt_msr(c, {h(v)}, {(i >> 16) & 0xF}, {(i >> 22) & 1});"
            if (i & 0x0F900000) == 0x03000000:
                return f"rt_undef(c, {h(a)}, {h(i)});"
            return self.arm_dp(a, i)
        if bits in (2, 3):
            if bits == 3 and i & 0x10:
                return f"rt_undef(c, {h(a)}, {h(i)});"
            return self.arm_ldst(a, i)
        if bits == 4:
            return self.arm_ldm(a, i)
        if bits == 5:
            t = a + 8 + (sx(i & 0xFFFFFF, 24) << 2)
            if i & (1 << 24):
                return self.call(t, a, a + 4)
            code, _ = self.branch(t, a)
            return code
        if bits == 6:
            return f"rt_undef(c, {h(a)}, {h(i)});"
        # bits == 7
        if i & (1 << 24):
            return f"rt_swi(c, {(i >> 16) & 0xFF}, {h(a + 4)});"
        if i & 0x10:
            rd = (i >> 12) & 0xF
            if i & (1 << 20):
                return f"R[{rd}] = rt_mrc(c, {h(i)}, {h(a)});" if rd != 15 else f"(void)rt_mrc(c, {h(i)}, {h(a)});"
            return f"rt_mcr(c, {h(i)}, {self.rd(rd, a + 12)}, {h(a)});"
        return f"rt_undef(c, {h(a)}, {h(i)});"

    def shift_imm(self, rm_expr: str, typ: int, amt: int, carry: bool) -> tuple[str, str]:
        """value expr, carry statement (applied after value is computed)."""
        m = rm_expr
        if typ == 0:
            if amt == 0:
                return m, ""
            return f"({m} << {amt})", (f"c->c = ({m} >> {32 - amt}) & 1;" if carry else "")
        if typ == 1:
            if amt == 0:
                return "0u", (f"c->c = {m} >> 31;" if carry else "")
            return f"({m} >> {amt})", (f"c->c = ({m} >> {amt - 1}) & 1;" if carry else "")
        if typ == 2:
            if amt == 0:
                return f"(u32)((s32){m} >> 31)", (f"c->c = {m} >> 31;" if carry else "")
            return f"(u32)((s32){m} >> {amt})", (f"c->c = ({m} >> {amt - 1}) & 1;" if carry else "")
        if amt == 0:  # RRX
            return f"(({m} >> 1) | (c->c << 31))", (f"c->c = {m} & 1;" if carry else "")
        return f"ror32({m}, {amt})", (f"c->c = ({m} >> {amt - 1}) & 1;" if carry else "")

    def arm_op2(self, a: int, i: int, carry: bool) -> tuple[str, str, int]:
        """(value expr, carry stmt, pc value for Rn)."""
        if i & (1 << 25):
            rot = ((i >> 8) & 0xF) * 2
            v = ror(i & 0xFF, rot)
            cs = f"c->c = {v >> 31};" if (carry and rot) else ""
            return h(v), cs, a + 8
        rm = i & 0xF
        typ = (i >> 5) & 3
        if i & 0x10:  # register shift
            rs = (i >> 8) & 0xF
            fn = ["sh_lsl", "sh_lsr", "sh_asr", "sh_ror"][typ]
            return f"{fn}(c, {self.rd(rm, a + 12)}, R[{rs}], {1 if carry else 0})", "", a + 12
        v, cs = self.shift_imm(self.rd(rm, a + 8), typ, (i >> 7) & 0x1F, carry)
        return v, cs, a + 8

    def arm_dp(self, a: int, i: int) -> str:
        op = (i >> 21) & 0xF
        s = bool(i & (1 << 20))
        rn, rd = (i >> 16) & 0xF, (i >> 12) & 0xF
        logical = op in LOGICAL
        b, cs, pcv = self.arm_op2(a, i, s and logical)
        an = self.rd(rn, pcv)
        st = [f"u32 _b = {b};"]
        if cs:
            st.append(cs)
        if op not in (13, 15):
            st.insert(0, f"u32 _a = {an};")
        if s and not (rd == 15):
            exprs = {
                0: "_a & _b", 1: "_a ^ _b", 8: "_a & _b", 9: "_a ^ _b", 12: "_a | _b", 13: "_b",
                14: "_a & ~_b", 15: "~_b", 2: "op_subs(c, _a, _b)", 3: "op_subs(c, _b, _a)",
                4: "op_adds(c, _a, _b)", 5: "op_adcs(c, _a, _b)", 6: "op_sbcs(c, _a, _b)",
                7: "op_sbcs(c, _b, _a)", 10: "op_subs(c, _a, _b)", 11: "op_adds(c, _a, _b)"}
            st.append(f"u32 _r = {exprs[op]};")
            if logical:
                st.append("NZ(_r);")
            if op not in (8, 9, 10, 11):
                st.append(f"R[{rd}] = _r;")
            else:
                st.append("(void)_r;")
            return "{ " + " ".join(st) + " }"
        exprs = {0: "_a & _b", 1: "_a ^ _b", 2: "_a - _b", 3: "_b - _a", 4: "_a + _b",
                 5: "_a + _b + c->c", 6: "_a - _b - !c->c", 7: "_b - _a - !c->c",
                 12: "_a | _b", 13: "_b", 14: "_a & ~_b", 15: "~_b"}
        if op in (8, 9, 10, 11):
            return f"rt_undef(c, {h(a)}, {h(i)});"  # unreachable: handled as misc above
        st.append(f"u32 _r = {exprs[op]};")
        if rd == 14 and (rn == 15 or (not i & (1 << 25) and (i & 0xF) == 15)):
            self.local_lr = True
        if rd == 15:
            if s:
                st.append(f"rt_exc_return(c, _r, {h(a)}); return;")
            else:
                maybe_local = not (op == 13 and not i & (1 << 25) and (i & 0xFFF) == 14)
                st.append(self.jump("_r", a, maybe_local))
        else:
            st.append(f"R[{rd}] = _r;")
        return "{ " + " ".join(st) + " }"

    def arm_mul(self, i: int) -> str:
        rd, rn, rs, rm = (i >> 16) & 0xF, (i >> 12) & 0xF, (i >> 8) & 0xF, i & 0xF
        e = f"R[{rm}] * R[{rs}]" + (f" + R[{rn}]" if i & (1 << 21) else "")
        st = f"{{ u32 _r = {e}; R[{rd}] = _r;" + (" NZ(_r);" if i & (1 << 20) else "") + " }"
        return st

    def arm_mull(self, i: int) -> str:
        hi, lo, rs, rm = (i >> 16) & 0xF, (i >> 12) & 0xF, (i >> 8) & 0xF, i & 0xF
        signed, acc, s = i & (1 << 22), i & (1 << 21), i & (1 << 20)
        p = f"(u64)((s64)(s32)R[{rm}] * (s64)(s32)R[{rs}])" if signed else f"((u64)R[{rm}] * (u64)R[{rs}])"
        if acc:
            p += f" + (((u64)R[{hi}] << 32) | R[{lo}])"
        st = f"{{ u64 _r = {p}; R[{lo}] = (u32)_r; R[{hi}] = (u32)(_r >> 32);"
        if s:
            st += " c->n = (u32)(_r >> 63); c->z = _r == 0;"
        return st + " }"

    def arm_smla(self, i: int) -> str:
        op = (i >> 21) & 3
        rd, rn, rs, rm = (i >> 16) & 0xF, (i >> 12) & 0xF, (i >> 8) & 0xF, i & 0xF
        x, y = (i >> 5) & 1, (i >> 6) & 1
        hm = f"(s32)(s16)(R[{rm}] >> {16 * x})"
        hs = f"(s32)(s16)(R[{rs}] >> {16 * y})"
        if op == 0:   # SMLAxy
            return (f"{{ s64 _r = (s64)({hm} * {hs}) + (s32)R[{rn}]; "
                    f"if (_r != (s32)_r) c->q = 1; R[{rd}] = (u32)_r; }}")
        if op == 1:
            prod = f"(s32)(((s64)(s32)R[{rm}] * {hs}) >> 16)"
            if x:  # SMULWy
                return f"R[{rd}] = (u32){prod};"
            return (f"{{ s64 _r = (s64){prod} + (s32)R[{rn}]; "
                    f"if (_r != (s32)_r) c->q = 1; R[{rd}] = (u32)_r; }}")
        if op == 2:   # SMLALxy: rd=hi, rn=lo
            return (f"{{ s64 _r = (s64)((((u64)R[{rd}] << 32) | R[{rn}])) + (s64)({hm} * {hs}); "
                    f"R[{rn}] = (u32)_r; R[{rd}] = (u32)((u64)_r >> 32); }}")
        return f"R[{rd}] = (u32)({hm} * {hs});"  # SMULxy

    def arm_qadd(self, i: int) -> str:
        op = (i >> 21) & 3
        rn, rd, rm = (i >> 16) & 0xF, (i >> 12) & 0xF, i & 0xF
        if op == 0:
            return f"R[{rd}] = sat_add(c, R[{rm}], R[{rn}]);"
        if op == 1:
            return f"R[{rd}] = sat_sub(c, R[{rm}], R[{rn}]);"
        if op == 2:
            return f"R[{rd}] = sat_add(c, R[{rm}], sat_add(c, R[{rn}], R[{rn}]));"
        return f"R[{rd}] = sat_sub(c, R[{rm}], sat_add(c, R[{rn}], R[{rn}]));"

    def arm_addr(self, a: int, i: int, off: str) -> tuple[list[str], str | None]:
        """Address computation for single transfers. Returns statements and
        writeback statement (or None)."""
        rn = (i >> 16) & 0xF
        p, u, w = i & (1 << 24), i & (1 << 23), i & (1 << 21)
        base = self.rd(rn, a + 8)
        sign = "+" if u else "-"
        if p:
            st = [f"u32 _a = {base} {sign} {off};"]
            wb = f"R[{rn}] = _a;" if w else None
        else:
            st = [f"u32 _a = {base};"]
            wb = f"R[{rn}] = _a {sign} {off};"
        return st, wb

    def arm_ldst(self, a: int, i: int) -> str:
        rn, rd = (i >> 16) & 0xF, (i >> 12) & 0xF
        load, byte = i & (1 << 20), i & (1 << 22)
        p, u, w = i & (1 << 24), i & (1 << 23), i & (1 << 21)
        if i & (1 << 25):
            rm = i & 0xF
            off, _ = self.shift_imm(self.rd(rm, a + 8), (i >> 5) & 3, (i >> 7) & 0x1F, False)
            off = f"({off})"
        else:
            off = h(i & 0xFFF)
            if rn == 15 and p and not w and load:
                ea = a + 8 + ((i & 0xFFF) if u else -(i & 0xFFF))
                v = (self.m.data[ea - self.m.base] if self.m.contains(ea) else None) if byte else self.lit32(ea)
                if v is not None and (byte or ea % 4 == 0):
                    if rd == 15:
                        return self.jump(h(v), a)
                    if rd == 14 and self.local(v & ~1):
                        self.local_lr = True
                    return f"R[{rd}] = {h(v)};"
        st, wb = self.arm_addr(a, i, off)
        if load:
            st.append(f"u32 _v = {'rd8(_a)' if byte else 'rd32_rot(_a)'};")
            if wb and not (rn == rd):
                st.append(wb)
            if rd == 15:
                maybe_local = not (rn == 13 and not p)  # ldr pc, [sp], #4 is a return
                st.append(self.jump("_v", a, maybe_local))
            else:
                st.append(f"R[{rd}] = _v;")
        else:
            st.append(f"{'wr8' if byte else 'wr32'}(_a, {self.rd(rd, a + 12)});")
            if wb:
                st.append(wb)
        return "{ " + " ".join(st) + " }"

    def arm_half(self, a: int, i: int) -> str:
        rn, rd = (i >> 16) & 0xF, (i >> 12) & 0xF
        load, sh = i & (1 << 20), (i >> 5) & 3
        p, u, w = i & (1 << 24), i & (1 << 23), i & (1 << 21)
        if i & (1 << 22):
            imm = ((i >> 4) & 0xF0) | (i & 0xF)
            off = h(imm)
            if rn == 15 and p and not w and load:
                ea = a + 8 + (imm if u else -imm)
                if self.m.contains(ea + 1):
                    v = self.m.u16(ea & ~1)
                    if sh == 2:
                        v = sx(self.m.data[ea - self.m.base], 8)
                    elif sh == 3:
                        v = sx(v, 16)
                    return f"R[{rd}] = {h(v)};"
        else:
            off = f"R[{i & 0xF}]"
        st, wb = self.arm_addr(a, i, off)
        if load:
            fn = {1: "rd16_al", 2: "rds8", 3: "rds16"}[sh]
            st.append(f"u32 _v = {fn}(_a);")
            if wb and rn != rd:
                st.append(wb)
            st.append(f"R[{rd}] = _v;")
        else:
            if sh == 1:
                st.append(f"wr16(_a, {self.rd(rd, a + 12)});")
                if wb:
                    st.append(wb)
            elif sh == 2:   # LDRD
                st.append(f"u32 _v0 = rd32(_a); u32 _v1 = rd32(_a + 4);")
                if wb and rn not in (rd, rd + 1):
                    st.append(wb)
                st.append(f"R[{rd}] = _v0; R[{rd + 1}] = _v1;")
            else:           # STRD
                st.append(f"wr32(_a, R[{rd}]); wr32(_a + 4, R[{rd + 1}]);")
                if wb:
                    st.append(wb)
        return "{ " + " ".join(st) + " }"

    def arm_ldm(self, a: int, i: int) -> str:
        rn = (i >> 16) & 0xF
        p, u, s, w, load = (i >> 24) & 1, (i >> 23) & 1, (i >> 22) & 1, (i >> 21) & 1, (i >> 20) & 1
        rl = i & 0xFFFF
        regs = [r for r in range(16) if rl >> r & 1]
        n = len(regs)
        if n == 0:
            return f"rt_undef(c, {h(a)}, {h(i)});"
        if u:
            start = "_b + 4" if p else "_b"
            wbv = f"_b + {4 * n}"
        else:
            start = f"_b - {4 * n}" + (" + 0" if p else " + 4")
            wbv = f"_b - {4 * n}"
        st = [f"u32 _b = R[{rn}]; u32 _a = {start};"]
        user = bool(s) and not (load and 15 in regs)   # '^': user-bank registers
        if load:
            for r in regs:
                if r == 15:
                    st.append("u32 _pc = rd32(_a);")
                elif user and r >= 13:
                    st.append(f"usr_set(c, {r}, rd32(_a)); _a += 4;")
                else:
                    st.append(f"R[{r}] = rd32(_a); _a += 4;")
            if w:
                if rn not in regs:
                    st.append(f"R[{rn}] = {wbv};")
                elif (rl & ~(1 << rn)) == 0 or (rl & ~((2 << rn) - 1)):
                    st.append(f"R[{rn}] = {wbv};")
            if 15 in regs:
                if s:
                    st.append(f"rt_exc_return(c, _pc, {h(a)}); return;")
                else:
                    st.append(self.jump("_pc", a, maybe_local=not (rn == 13)))
        else:
            for r in regs:
                v = f"usr_get(c, {r})" if user and r in (13, 14) else self.rd(r, a + 12)
                st.append(f"wr32(_a, {v}); _a += 4;")
            if w:
                st.append(f"R[{rn}] = {wbv};")
        return "{ " + " ".join(st) + " }"

    # ================================================================= THUMB
    def t_bl_pair(self, a: int, i: int, j: int) -> str:
        hi = sx(i & 0x7FF, 11) << 12
        lo = (j & 0x7FF) << 1
        t = a + 4 + hi + lo
        if (j & 0xF800) == 0xE800:   # BLX -> ARM
            return self.call(t & ~3, a, (a + 4) | 1)
        return self.call(t | 1, a, (a + 4) | 1)

    def thumb_ins(self, a: int, i: int) -> str:
        top = i >> 13
        pc = a + 4
        if top == 0:
            op = (i >> 11) & 3
            rs, rd = (i >> 3) & 7, i & 7
            if op != 3:
                amt = (i >> 6) & 0x1F
                v, cs = self.shift_imm(f"R[{rs}]", op, amt, True)
                return f"{{ u32 _r = {v}; {cs} R[{rd}] = _r; NZ(_r); }}"
            rn = (i >> 6) & 7
            b = h(rn) if i & (1 << 10) else f"R[{rn}]"
            fn = "op_subs" if i & (1 << 9) else "op_adds"
            return f"R[{rd}] = {fn}(c, R[{rs}], {b});"
        if top == 1:
            op, rd, imm = (i >> 11) & 3, (i >> 8) & 7, i & 0xFF
            if op == 0:
                return f"R[{rd}] = {h(imm)}; NZ(R[{rd}]);"
            if op == 1:
                return f"(void)op_subs(c, R[{rd}], {h(imm)});"
            if op == 2:
                return f"R[{rd}] = op_adds(c, R[{rd}], {h(imm)});"
            return f"R[{rd}] = op_subs(c, R[{rd}], {h(imm)});"
        if (i >> 10) == 0x10:
            return self.t_alu(i)
        if (i >> 10) == 0x11:
            return self.t_hireg(a, i)
        if (i >> 11) == 0x09:
            rd = (i >> 8) & 7
            ea = (pc & ~3) + (i & 0xFF) * 4
            v = self.lit32(ea)
            if v is not None:
                return f"R[{rd}] = {h(v)};"
            return f"R[{rd}] = rd32({h(ea)});"
        if (i >> 12) == 5:
            op, ro, rb, rd = (i >> 9) & 7, (i >> 6) & 7, (i >> 3) & 7, i & 7
            ea = f"R[{rb}] + R[{ro}]"
            return [f"wr32({ea}, R[{rd}]);", f"wr16({ea}, R[{rd}]);", f"wr8({ea}, R[{rd}]);",
                    f"R[{rd}] = rds8({ea});", f"R[{rd}] = rd32_rot({ea});", f"R[{rd}] = rd16_al({ea});",
                    f"R[{rd}] = rd8({ea});", f"R[{rd}] = rds16({ea});"][op]
        if top == 3:
            b, l, imm, rb, rd = (i >> 12) & 1, (i >> 11) & 1, (i >> 6) & 0x1F, (i >> 3) & 7, i & 7
            ea = f"R[{rb}] + {h(imm if b else imm * 4)}"
            if l:
                return f"R[{rd}] = {'rd8' if b else 'rd32_rot'}({ea});"
            return f"{'wr8' if b else 'wr32'}({ea}, R[{rd}]);"
        if (i >> 12) == 8:
            l, imm, rb, rd = (i >> 11) & 1, (i >> 6) & 0x1F, (i >> 3) & 7, i & 7
            ea = f"R[{rb}] + {h(imm * 2)}"
            return f"R[{rd}] = rd16_al({ea});" if l else f"wr16({ea}, R[{rd}]);"
        if (i >> 12) == 9:
            l, rd, imm = (i >> 11) & 1, (i >> 8) & 7, i & 0xFF
            ea = f"R[13] + {h(imm * 4)}"
            return f"R[{rd}] = rd32_rot({ea});" if l else f"wr32({ea}, R[{rd}]);"
        if (i >> 12) == 10:
            rd, imm = (i >> 8) & 7, (i & 0xFF) * 4
            if i & (1 << 11):
                return f"R[{rd}] = R[13] + {h(imm)};"
            return f"R[{rd}] = {h((pc & ~3) + imm)};"
        if (i >> 8) == 0xB0:
            imm = (i & 0x7F) * 4
            return f"R[13] {'-' if i & 0x80 else '+'}= {h(imm)};"
        if (i & 0xF600) == 0xB400:
            return self.t_pushpop(a, i)
        if (i >> 8) == 0xBE:
            return f"rt_undef(c, {h(a)}, {h(i)}); /* bkpt */"
        if (i >> 12) == 12:
            l, rb, rl = (i >> 11) & 1, (i >> 8) & 7, i & 0xFF
            regs = [r for r in range(8) if rl >> r & 1]
            if not regs:
                return f"rt_undef(c, {h(a)}, {h(i)});"
            st = [f"u32 _a = R[{rb}];"]
            for r in regs:
                st.append(f"R[{r}] = rd32(_a); _a += 4;" if l else f"wr32(_a, R[{r}]); _a += 4;")
            if not (l and rb in regs):
                st.append(f"R[{rb}] = _a;")
            if not l and rb in regs and regs[0] != rb:
                self.warnings.append(f"stmia with base not first at {a:08x}")
            return "{ " + " ".join(st) + " }"
        if (i >> 12) == 13:
            cond = (i >> 8) & 0xF
            if cond == 0xF:
                return f"rt_swi(c, {i & 0xFF}, {h((a + 2) | 1)});"
            if cond == 0xE:
                return f"rt_undef(c, {h(a)}, {h(i)});"
            t = pc + (sx(i & 0xFF, 8) << 1)
            code, _ = self.branch(t | 1, a) if not self.local(t) else self.branch(t, a)
            return f"if ({COND[cond]}) {code}"
        if (i >> 11) == 0x1C:
            t = pc + (sx(i & 0x7FF, 11) << 1)
            code, _ = self.branch(t if self.local(t) else t | 1, a)
            return code
        if (i >> 11) == 0x1E:   # lone BL prefix
            return f"R[14] = {h(pc + (sx(i & 0x7FF, 11) << 12))};"
        if (i >> 11) in (0x1F, 0x1D):  # lone BL/BLX suffix
            lo = (i & 0x7FF) << 1
            if (i >> 11) == 0x1D:
                return f"{{ u32 _t = (R[14] + {h(lo)}) & ~3u; R[14] = {h((a + 2) | 1)}; rt_call(c, _t); }}"
            return f"{{ u32 _t = (R[14] + {h(lo)}) | 1; R[14] = {h((a + 2) | 1)}; rt_call(c, _t); }}"
        return f"rt_undef(c, {h(a)}, {h(i)});"

    def t_alu(self, i: int) -> str:
        op, rs, rd = (i >> 6) & 0xF, (i >> 3) & 7, i & 7
        d, s = f"R[{rd}]", f"R[{rs}]"
        if op == 0:
            return f"{d} &= {s}; NZ({d});"
        if op == 1:
            return f"{d} ^= {s}; NZ({d});"
        if op in (2, 3, 4, 7):
            fn = {2: "sh_lsl", 3: "sh_lsr", 4: "sh_asr", 7: "sh_ror"}[op]
            return f"{d} = {fn}(c, {d}, {s} & 0xFF, 1); NZ({d});"
        if op == 5:
            return f"{d} = op_adcs(c, {d}, {s});"
        if op == 6:
            return f"{d} = op_sbcs(c, {d}, {s});"
        if op == 8:
            return f"NZ({d} & {s});"
        if op == 9:
            return f"{d} = op_subs(c, 0, {s});"
        if op == 10:
            return f"(void)op_subs(c, {d}, {s});"
        if op == 11:
            return f"(void)op_adds(c, {d}, {s});"
        if op == 12:
            return f"{d} |= {s}; NZ({d});"
        if op == 13:
            return f"{d} = {d} * {s}; NZ({d});"
        if op == 14:
            return f"{d} &= ~{s}; NZ({d});"
        return f"{d} = ~{s}; NZ({d});"

    def t_hireg(self, a: int, i: int) -> str:
        op = (i >> 8) & 3
        rd = ((i >> 4) & 8) | (i & 7)
        rs = (i >> 3) & 0xF
        pc = a + 4
        sv = self.rd(rs, pc)
        if op == 3:
            if i & 0x80:  # BLX reg
                return f"{{ u32 _t = {sv}; R[14] = {h((a + 2) | 1)}; rt_call(c, _t); }}"
            return self.jump(sv, a, maybe_local=False)
        if op == 1:
            return f"(void)op_subs(c, {self.rd(rd, pc)}, {sv});"
        val = f"{self.rd(rd, pc)} + {sv}" if op == 0 else sv
        if rd == 14 and rs == 15:
            self.local_lr = True
        if rd == 15:
            return self.jump(f"(({val}) | 1u)", a, maybe_local=not (op == 2 and rs == 14))
        return f"R[{rd}] = {val};"

    def t_pushpop(self, a: int, i: int) -> str:
        l, extra, rl = (i >> 11) & 1, (i >> 8) & 1, i & 0xFF
        regs = [r for r in range(8) if rl >> r & 1]
        if l:
            if extra:
                regs.append(15)
            st = ["u32 _a = R[13];"]
            for r in regs:
                st.append("u32 _pc = rd32(_a); _a += 4;" if r == 15 else f"R[{r}] = rd32(_a); _a += 4;")
            st.append("R[13] = _a;")
            if extra:
                st.append(self.jump("_pc", a, maybe_local=False))
            return "{ " + " ".join(st) + " }"
        if extra:
            regs.append(14)
        st = [f"u32 _a = R[13] - {4 * len(regs)}; R[13] = _a;"]
        for r in regs:
            st.append(f"wr32(_a, R[{r}]); _a += 4;")
        return "{ " + " ".join(st) + " }"
