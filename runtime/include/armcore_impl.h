/* The ARM interpreter's instructions (armcore.c), shared with the ARM7's compiled blocks (gen/arm7_blocks.c, recomp/arm7gen.py), which
 * include this file with their own memory and rules: there each instruction word is a constant, so the compiler folds the
 * decoding away and keeps only what that instruction does. Before including it, a user may define
 *   AX_RD8 .. AX_WR32 (a, address[, value])  the memory (default: the core's bus)
 *   AX_V5(a)                                  1 for ARMv5TE rules, 0 for ARMv4T (default: a->v5)
 *   AX_FN                                     how the instruction functions are declared (default: static) */
#ifndef AX_RD8
#define AX_RD8(a, ad) ((a)->bus->rd8(ad))
#define AX_RD16(a, ad) ((a)->bus->rd16(ad))
#define AX_RD32(a, ad) ((a)->bus->rd32(ad))
#define AX_WR8(a, ad, v) ((a)->bus->wr8((ad), (v)))
#define AX_WR16(a, ad, v) ((a)->bus->wr16((ad), (v)))
#define AX_WR32(a, ad, v) ((a)->bus->wr32((ad), (v)))
#endif
#ifndef AX_V5
#define AX_V5(a) ((a)->v5)
#endif
#ifndef AX_FN
#define AX_FN static
#endif

/* ------------------------------------------------------------- jumps */
static inline void go_arm(ArmCore *a, u32 t) { a->c->cpsr &= ~0x20u; a->pc = t & ~3u; a->jumped = 1; }
static inline void go_thumb(ArmCore *a, u32 t) { a->c->cpsr |= 0x20u; a->pc = t & ~1u; a->jumped = 1; }
static inline void go_bx(ArmCore *a, u32 t) { if (t & 1) go_thumb(a, t); else go_arm(a, t); }
static inline void go_same(ArmCore *a, u32 t) { if (a->c->cpsr & 0x20) go_thumb(a, t); else go_arm(a, t); }

/* exception entry: the old CPSR to the new mode's SPSR, LR set, ARM state, IRQs off */
AX_FN void take_exc(ArmCore *a, u32 off, u32 mode, u32 lr) {
    Cpu *c = a->c;
    u32 old = arm_cpsr(c);
    cpu_set_mode(c, mode);
    c->spsr = old;
    c->r[14] = lr;
    c->cpsr = (c->cpsr & ~0x20u) | 0x80u;
    a->pc = a->vectors + off;
    a->jumped = 1;
}
AX_FN void undefined(ArmCore *a, u32 ins, int thumb) {
    if (a->undef && a->undef(a, ins, thumb)) return;
    take_exc(a, 0x04, 0x1B, a->pc);
}
AX_FN void swi(ArmCore *a, u32 num) {
    if (a->swi && a->swi(a, num)) return;
    take_exc(a, 0x08, 0x13, a->pc);
}
/* CPSR = SPSR (data processing with S into the PC, LDM ^ with the PC) */
AX_FN void psr_restore(ArmCore *a) {
    Cpu *c = a->c;
    if (!mode_bank(c->cpsr)) return;   /* user / system: no SPSR */
    u32 old = arm_cpsr(c);
    arm_set_cpsr(c, c->spsr);
    if (a->psr_written) a->psr_written(a, old);
}

/* ------------------------------------------------------------- memory */
static inline u32 ld32(ArmCore *a, u32 ad) { return ror32(AX_RD32(a, ad & ~3u), (ad & 3) * 8); }   /* LDR: rotated */
static inline u32 ld16u(ArmCore *a, u32 ad) {
    u32 v = AX_RD16(a, ad & ~1u);
    return (!AX_V5(a) && (ad & 1)) ? ror32(v, 8) : v;   /* (ARM7: an odd address rotates; ARM9: bit 0 ignored) */
}
static inline u32 ld16s(ArmCore *a, u32 ad) {
    if (!AX_V5(a) && (ad & 1)) return (u32)(s32)(s8)AX_RD8(a, ad);   /* (ARM7: an odd LDRSH is LDRSB) */
    return (u32)(s32)(s16)AX_RD16(a, ad & ~1u);
}

/* ------------------------------------------------------- conditions, ALU */
static inline int cond_ok(const Cpu *c, u32 cond) {
    switch (cond) {
    case 0x0: return c->z;
    case 0x1: return !c->z;
    case 0x2: return c->c;
    case 0x3: return !c->c;
    case 0x4: return c->n;
    case 0x5: return !c->n;
    case 0x6: return c->v;
    case 0x7: return !c->v;
    case 0x8: return c->c && !c->z;
    case 0x9: return !c->c || c->z;
    case 0xA: return c->n == c->v;
    case 0xB: return c->n != c->v;
    case 0xC: return !c->z && c->n == c->v;
    case 0xD: return c->z || c->n != c->v;
    case 0xE: return 1;
    default: return 0;
    }
}
static inline u32 add_f(Cpu *c, u32 x, u32 y, u32 cin, int set) {
    u64 s = (u64)x + y + cin;
    u32 r = (u32)s;
    if (set) { c->n = r >> 31; c->z = r == 0; c->c = (u32)(s >> 32); c->v = ((x ^ r) & (y ^ r)) >> 31; }
    return r;
}
/* x - y - !cin: carry = no borrow */
static inline u32 sub_f(Cpu *c, u32 x, u32 y, u32 cin, int set) {
    u32 r = x - y - (cin ^ 1);
    if (set) {
        c->n = r >> 31; c->z = r == 0;
        c->c = (u64)x >= (u64)y + (cin ^ 1);
        c->v = ((x ^ y) & (x ^ r)) >> 31;
    }
    return r;
}
static inline void nz(Cpu *c, u32 r) { c->n = r >> 31; c->z = r == 0; }

/* the barrel shifter, by an immediate (0 has the special meanings) and by a register */
static inline u32 shift_imm(const Cpu *c, u32 v, int type, int amt, u32 *co) {
    switch (type) {
    case 0: if (!amt) { *co = c->c; return v; } *co = (v >> (32 - amt)) & 1; return v << amt;
    case 1: if (!amt) { *co = v >> 31; return 0; } *co = (v >> (amt - 1)) & 1; return v >> amt;
    case 2: if (!amt) { *co = v >> 31; return (u32)((s32)v >> 31); } *co = (v >> (amt - 1)) & 1; return (u32)((s32)v >> amt);
    default: if (!amt) { *co = v & 1; return (c->c << 31) | (v >> 1); } *co = (v >> (amt - 1)) & 1; return ror32(v, (u32)amt);
    }
}
static inline u32 shift_reg(const Cpu *c, u32 v, int type, u32 amt, u32 *co) {
    amt &= 0xFF;
    if (!amt) { *co = c->c; return v; }
    switch (type) {
    case 0: if (amt < 32) { *co = (v >> (32 - amt)) & 1; return v << amt; } *co = amt == 32 ? v & 1 : 0; return 0;
    case 1: if (amt < 32) { *co = (v >> (amt - 1)) & 1; return v >> amt; } *co = amt == 32 ? v >> 31 : 0; return 0;
    case 2: if (amt < 32) { *co = (v >> (amt - 1)) & 1; return (u32)((s32)v >> amt); } *co = v >> 31; return (u32)((s32)v >> 31);
    default: amt &= 31; if (!amt) { *co = v >> 31; return v; } *co = (v >> (amt - 1)) & 1; return ror32(v, amt);
    }
}

/* saturation (the ARMv5 Q instructions) */
static inline u32 q_add(Cpu *c, u32 x, u32 y) {
    s64 s = (s64)(s32)x + (s32)y;
    if (s > 0x7FFFFFFF) { c->q = 1; return 0x7FFFFFFF; }
    if (s < -0x7FFFFFFFLL - 1) { c->q = 1; return 0x80000000u; }
    return (u32)s;
}
static inline u32 q_sub(Cpu *c, u32 x, u32 y) {
    s64 s = (s64)(s32)x - (s32)y;
    if (s > 0x7FFFFFFF) { c->q = 1; return 0x7FFFFFFF; }
    if (s < -0x7FFFFFFFLL - 1) { c->q = 1; return 0x80000000u; }
    return (u32)s;
}
static inline s32 half(u32 v, int top) { return top ? (s32)(s16)(v >> 16) : (s32)(s16)v; }
static inline int popcount16(u32 v) { int n = 0; for (v &= 0xFFFF; v; v &= v - 1) n++; return n; }

/* ====================================================================== ARM */

AX_FN void arm_dataproc(ArmCore *a, u32 ins, u32 ip) {
    Cpu *c = a->c;
    int op = (ins >> 21) & 15, s = (ins >> 20) & 1, rn = (ins >> 16) & 15, rd = (ins >> 12) & 15;
    u32 op2, sc, vn;
    if (ins & (1u << 25)) {
        u32 rot = ((ins >> 8) & 15) * 2;
        op2 = ror32(ins & 0xFF, rot);
        sc = rot ? op2 >> 31 : c->c;
        vn = c->r[rn];
    } else if (ins & 0x10) {   /* shift by a register: a PC operand reads + 12 */
        int rm = ins & 15;
        u32 vm = rm == 15 ? ip + 12 : c->r[rm];
        op2 = shift_reg(c, vm, (ins >> 5) & 3, c->r[(ins >> 8) & 15], &sc);
        vn = rn == 15 ? ip + 12 : c->r[rn];
    } else {
        op2 = shift_imm(c, c->r[ins & 15], (ins >> 5) & 3, (ins >> 7) & 31, &sc);
        vn = c->r[rn];
    }
    u32 r = 0; int logic = 0, write = 1, set = s && rd != 15;
    switch (op) {
    case 0x0: r = vn & op2; logic = 1; break;
    case 0x1: r = vn ^ op2; logic = 1; break;
    case 0x2: r = sub_f(c, vn, op2, 1, set); break;
    case 0x3: r = sub_f(c, op2, vn, 1, set); break;
    case 0x4: r = add_f(c, vn, op2, 0, set); break;
    case 0x5: r = add_f(c, vn, op2, c->c, set); break;
    case 0x6: r = sub_f(c, vn, op2, c->c, set); break;
    case 0x7: r = sub_f(c, op2, vn, c->c, set); break;
    case 0x8: r = vn & op2; logic = 1; write = 0; break;
    case 0x9: r = vn ^ op2; logic = 1; write = 0; break;
    case 0xA: r = sub_f(c, vn, op2, 1, s); write = 0; break;
    case 0xB: r = add_f(c, vn, op2, 0, s); write = 0; break;
    case 0xC: r = vn | op2; logic = 1; break;
    case 0xD: r = op2; logic = 1; break;
    case 0xE: r = vn & ~op2; logic = 1; break;
    default: r = ~op2; logic = 1; break;
    }
    if (logic && s && (rd != 15 || !write)) { nz(c, r); c->c = sc; }
    if (!write) return;
    if (rd == 15) {
        if (s) { psr_restore(a); go_same(a, r); }   /* (the state is the restored CPSR's) */
        else go_same(a, r);
        return;
    }
    c->r[rd] = r;
}

AX_FN void arm_multiply(ArmCore *a, u32 ins) {
    Cpu *c = a->c;
    int s = (ins >> 20) & 1, rm = ins & 15, rs = (ins >> 8) & 15;
    if ((ins & 0x0FC000F0) == 0x00000090) {   /* MUL / MLA (C is left as it was) */
        int rd = (ins >> 16) & 15, rn = (ins >> 12) & 15;
        u32 r = c->r[rm] * c->r[rs];
        if (ins & (1u << 21)) r += c->r[rn];
        c->r[rd] = r;
        if (s) nz(c, r);
        return;
    }
    /* UMULL / UMLAL / SMULL / SMLAL */
    int hi = (ins >> 16) & 15, lo = (ins >> 12) & 15;
    u64 r = (ins & (1u << 22)) ? (u64)((s64)(s32)c->r[rm] * (s64)(s32)c->r[rs]) : (u64)c->r[rm] * c->r[rs];
    if (ins & (1u << 21)) r += ((u64)c->r[hi] << 32) | c->r[lo];
    c->r[lo] = (u32)r; c->r[hi] = (u32)(r >> 32);
    if (s) { c->n = (u32)(r >> 63); c->z = r == 0; }
}

/* the ARMv5 DSP group: QADD..., SMLAxy..., CLZ, BKPT; 0 if ins is none of them */
AX_FN int arm_v5_misc(ArmCore *a, u32 ins) {
    Cpu *c = a->c;
    int rd = (ins >> 12) & 15, rm = ins & 15, rn = (ins >> 16) & 15, rs = (ins >> 8) & 15;
    if ((ins & 0x0FFF0FF0) == 0x016F0F10) {   /* CLZ */
        u32 v = c->r[rm]; int n = 0;
        if (!v) n = 32; else while (!(v & 0x80000000u)) { v <<= 1; n++; }
        c->r[rd] = (u32)n;
        return 1;
    }
    if ((ins & 0x0F900FF0) == 0x01000050) {   /* QADD / QSUB / QDADD / QDSUB: Rd, Rm, Rn */
        u32 x = c->r[rm], y = c->r[rn];
        switch ((ins >> 21) & 3) {
        case 0: c->r[rd] = q_add(c, x, y); break;
        case 1: c->r[rd] = q_sub(c, x, y); break;
        case 2: c->r[rd] = q_add(c, x, q_add(c, y, y)); break;
        default: c->r[rd] = q_sub(c, x, q_add(c, y, y)); break;
        }
        return 1;
    }
    if ((ins & 0x0FF000F0) == 0x01200070) { undefined(a, ins, 0); return 1; }   /* BKPT */
    if ((ins & 0x0F900090) == 0x01000080) {   /* the signed halfword multiplies */
        int x = (ins >> 5) & 1, y = (ins >> 6) & 1, dst = (ins >> 16) & 15, acc = (ins >> 12) & 15;
        switch ((ins >> 21) & 3) {
        case 0: {   /* SMLAxy */
            s32 p = half(c->r[rm], x) * half(c->r[rs], y);
            s64 sum = (s64)p + (s32)c->r[acc];
            if (sum != (s32)sum) c->q = 1;
            c->r[dst] = (u32)sum;
            break;
        }
        case 1: {   /* SMLAWy (x clear) / SMULWy (x set) */
            s64 p = ((s64)(s32)c->r[rm] * half(c->r[rs], y)) >> 16;
            if (!x) { s64 sum = (s64)(s32)p + (s32)c->r[acc]; if (sum != (s32)sum) c->q = 1; c->r[dst] = (u32)sum; }
            else c->r[dst] = (u32)p;
            break;
        }
        case 2: {   /* SMLALxy: RdHi = dst, RdLo = acc */
            s64 p = (s64)half(c->r[rm], x) * half(c->r[rs], y);
            u64 r = (((u64)c->r[dst] << 32) | c->r[acc]) + (u64)p;
            c->r[acc] = (u32)r; c->r[dst] = (u32)(r >> 32);
            break;
        }
        default: c->r[dst] = (u32)(half(c->r[rm], x) * half(c->r[rs], y)); break;   /* SMULxy */
        }
        return 1;
    }
    return 0;
}

AX_FN void arm_psr(ArmCore *a, u32 ins) {
    Cpu *c = a->c;
    int spsr = (ins >> 22) & 1;
    if (!(ins & (1u << 21))) {   /* MRS */
        c->r[(ins >> 12) & 15] = spsr ? (mode_bank(c->cpsr) ? c->spsr : arm_cpsr(c)) : arm_cpsr(c);
        return;
    }
    u32 v = (ins & (1u << 25)) ? ror32(ins & 0xFF, ((ins >> 8) & 15) * 2) : c->r[ins & 15];
    u32 m = 0;
    if (ins & (1u << 16)) m |= 0x000000FF;
    if (ins & (1u << 17)) m |= 0x0000FF00;
    if (ins & (1u << 18)) m |= 0x00FF0000;
    if (ins & (1u << 19)) m |= 0xFF000000;
    if (spsr) { if (mode_bank(c->cpsr)) c->spsr = (c->spsr & ~m) | (v & m); return; }
    if ((c->cpsr & 0x1F) == 0x10) m &= 0xFF000000u;   /* user mode: the flags only */
    u32 old = arm_cpsr(c);
    u32 nv = (old & ~m) | (v & m);
    nv = (nv & ~0x20u) | (old & 0x20);                 /* the T bit isn't MSR's to change */
    arm_set_cpsr(c, nv);
    if (a->psr_written) a->psr_written(a, old);
}

AX_FN void arm_halfword(ArmCore *a, u32 ins, u32 ip) {
    Cpu *c = a->c;
    int p = (ins >> 24) & 1, u = (ins >> 23) & 1, w = (ins >> 21) & 1, l = (ins >> 20) & 1;
    int rn = (ins >> 16) & 15, rd = (ins >> 12) & 15, sh = (ins >> 5) & 3;
    u32 off = (ins & (1u << 22)) ? (((ins >> 4) & 0xF0) | (ins & 0xF)) : c->r[ins & 15];
    u32 base = c->r[rn], moved = u ? base + off : base - off, ad = p ? moved : base;
    int wb = !p || w;
    if (l) {
        u32 v = sh == 1 ? ld16u(a, ad) : sh == 2 ? (u32)(s32)(s8)AX_RD8(a, ad) : ld16s(a, ad);
        if (wb) c->r[rn] = moved;
        if (rd == 15) go_same(a, v); else c->r[rd] = v;
        return;
    }
    if (sh == 1) {   /* STRH */
        AX_WR16(a, ad & ~1u, rd == 15 ? ip + 12 : c->r[rd]);
        if (wb) c->r[rn] = moved;
        return;
    }
    if (!AX_V5(a)) { undefined(a, ins, 0); return; }
    if (sh == 2) {   /* LDRD */
        u32 v0 = AX_RD32(a, ad & ~3u), v1 = AX_RD32(a, (ad + 4) & ~3u);
        if (wb) c->r[rn] = moved;
        c->r[rd & 14] = v0; c->r[(rd & 14) + 1] = v1;
    } else {         /* STRD */
        AX_WR32(a, ad & ~3u, c->r[rd & 14]); AX_WR32(a, (ad + 4) & ~3u, c->r[(rd & 14) + 1]);
        if (wb) c->r[rn] = moved;
    }
}

AX_FN void arm_single(ArmCore *a, u32 ins, u32 ip) {
    Cpu *c = a->c;
    int p = (ins >> 24) & 1, u = (ins >> 23) & 1, b = (ins >> 22) & 1, w = (ins >> 21) & 1, l = (ins >> 20) & 1;
    int rn = (ins >> 16) & 15, rd = (ins >> 12) & 15;
    u32 off;
    if (ins & (1u << 25)) { u32 sc; off = shift_imm(c, c->r[ins & 15], (ins >> 5) & 3, (ins >> 7) & 31, &sc); }
    else off = ins & 0xFFF;
    u32 base = c->r[rn], moved = u ? base + off : base - off, ad = p ? moved : base;
    int wb = !p || w;
    if (l) {
        u32 v = b ? AX_RD8(a, ad) : ld32(a, ad);
        if (wb) c->r[rn] = moved;
        if (rd == 15) { if (AX_V5(a)) go_bx(a, v); else go_arm(a, v); }
        else c->r[rd] = v;
        return;
    }
    u32 v = rd == 15 ? ip + 12 : c->r[rd];
    if (b) AX_WR8(a, ad, v & 0xFF); else AX_WR32(a, ad & ~3u, v);
    if (wb) c->r[rn] = moved;
}

AX_FN void arm_block(ArmCore *a, u32 ins, u32 ip) {
    Cpu *c = a->c;
    int p = (ins >> 24) & 1, u = (ins >> 23) & 1, s = (ins >> 22) & 1, w = (ins >> 21) & 1, l = (ins >> 20) & 1;
    int rn = (ins >> 16) & 15;
    u32 list = ins & 0xFFFF;
    int n = popcount16(list), span = n;
    if (!list) { span = 16; if (!AX_V5(a)) list = 0x8000; }   /* (an empty list moves the base by 0x40) */
    u32 base = c->r[rn];
    u32 start = u ? (p ? base + 4 : base) : (p ? base - 4u * span : base - 4u * span + 4);
    u32 moved = u ? base + 4u * span : base - 4u * span;
    int user = s && !(l && (list & 0x8000));   /* ^ without the PC (or a store): the user bank */
    u32 ad = start;
    if (l) {
        u32 pcv = 0; int pc_loaded = 0;
        int in_list = (list >> rn) & 1;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1u << i))) continue;
            u32 v = AX_RD32(a, ad & ~3u); ad += 4;
            if (i == 15) { pcv = v; pc_loaded = 1; }
            else if (user) usr_set(c, i, v);
            else c->r[i] = v;
        }
        if (w) {
            int write_back = !in_list;
            if (in_list && AX_V5(a)) {   /* ARMv5: written back if the base is alone or not the last register */
                int last = 15; while (last > 0 && !(list & (1u << last))) last--;
                write_back = n == 1 || last != rn;
            }
            if (write_back) c->r[rn] = moved;
        }
        if (pc_loaded) {
            if (s) { psr_restore(a); go_same(a, pcv); }
            else if (AX_V5(a)) go_bx(a, pcv);
            else go_arm(a, pcv);
        }
        return;
    }
    int first = 0; while (first < 15 && !(list & (1u << first))) first++;
    for (int i = 0; i < 16; i++) {
        if (!(list & (1u << i))) continue;
        u32 v;
        if (i == 15) v = ip + 12;
        else if (i == rn && w && !AX_V5(a) && i != first) v = moved;   /* (ARMv4: the new base unless it's stored first) */
        else v = user ? usr_get(c, i) : c->r[i];
        AX_WR32(a, ad & ~3u, v); ad += 4;
    }
    if (w) c->r[rn] = moved;
}

/* the cond = 1111 space (ARMv5): BLX to Thumb, PLD; ARMv4: never */
AX_FN void arm_uncond(ArmCore *a, u32 ins, u32 ip) {
    if (!AX_V5(a)) return;
    Cpu *c = a->c;
    if ((ins & 0x0E000000) == 0x0A000000) {   /* BLX label */
        u32 t = ip + 8 + (u32)(((s32)(ins << 8)) >> 6) + ((ins >> 23) & 2);
        c->r[14] = ip + 4;
        go_thumb(a, t);
        return;
    }
    if ((ins & 0x0D70F000) == 0x0550F000) return;   /* PLD */
    undefined(a, ins, 0);
}

AX_FN void arm_exec(ArmCore *a, u32 ins, u32 ip) {
    Cpu *c = a->c;
    switch ((ins >> 25) & 7) {
    case 0:
        if ((ins & 0x0FFFFFD0) == 0x012FFF10) {   /* BX / BLX Rm */
            u32 t = c->r[ins & 15];
            if (ins & 0x20) { if (!AX_V5(a)) { undefined(a, ins, 0); return; } c->r[14] = ip + 4; }
            go_bx(a, t);
            return;
        }
        if ((ins & 0x90) == 0x90) {   /* multiplies, swaps, halfword transfers */
            if ((ins & 0x60) == 0) {
                if ((ins & 0x0F8000F0) == 0x00000090 || (ins & 0x0F8000F0) == 0x00800090) { arm_multiply(a, ins); return; }
                if ((ins & 0x0FB00FF0) == 0x01000090) {   /* SWP / SWPB */
                    int rn = (ins >> 16) & 15, rd = (ins >> 12) & 15, rm = ins & 15;
                    u32 ad = c->r[rn], v = c->r[rm], t;
                    if (ins & (1u << 22)) { t = AX_RD8(a, ad); AX_WR8(a, ad, v & 0xFF); }
                    else { t = ld32(a, ad); AX_WR32(a, ad & ~3u, v); }
                    c->r[rd] = t;
                    return;
                }
                undefined(a, ins, 0);
                return;
            }
            arm_halfword(a, ins, ip);
            return;
        }
        if ((ins & 0x01900000) == 0x01000000) {   /* opcodes TST..CMN without S: PSR transfers and ARMv5 extras */
            if ((ins & 0x0FBF0FFF) == 0x010F0000 || (ins & 0x0FB0FFF0) == 0x0120F000) { arm_psr(a, ins); return; }
            if (AX_V5(a) && arm_v5_misc(a, ins)) return;
            undefined(a, ins, 0);
            return;
        }
        arm_dataproc(a, ins, ip);
        return;
    case 1:
        if ((ins & 0x01900000) == 0x01000000) {
            if ((ins & 0x0FB0F000) == 0x0320F000) { arm_psr(a, ins); return; }   /* MSR immediate */
            undefined(a, ins, 0);
            return;
        }
        arm_dataproc(a, ins, ip);
        return;
    case 2: arm_single(a, ins, ip); return;
    case 3:
        if (ins & 0x10) { undefined(a, ins, 0); return; }
        arm_single(a, ins, ip);
        return;
    case 4: arm_block(a, ins, ip); return;
    case 5: {   /* B / BL */
        u32 t = ip + 8 + (u32)(((s32)(ins << 8)) >> 6);
        if (ins & (1u << 24)) c->r[14] = ip + 4;
        go_arm(a, t);
        return;
    }
    case 6:   /* LDC / STC */
        if (a->cp) a->cp(a, ins); else undefined(a, ins, 0);
        return;
    default:
        if (ins & (1u << 24)) { swi(a, (ins >> 16) & 0xFF); return; }
        if (a->cp) a->cp(a, ins); else undefined(a, ins, 0);   /* CDP / MCR / MRC */
        return;
    }
}

/* ==================================================================== Thumb */

AX_FN void thumb_exec(ArmCore *a, u32 ins, u32 ip) {
    Cpu *c = a->c;
    switch (ins >> 13) {
    case 0: {
        int op = (ins >> 11) & 3, rd = ins & 7, rs = (ins >> 3) & 7;
        if (op == 3) {   /* ADD / SUB, a register or a 3-bit immediate */
            u32 o = (ins & 0x400) ? (ins >> 6) & 7 : c->r[(ins >> 6) & 7];
            c->r[rd] = (ins & 0x200) ? sub_f(c, c->r[rs], o, 1, 1) : add_f(c, c->r[rs], o, 0, 1);
        } else {         /* LSL / LSR / ASR by an immediate */
            u32 sc, r = shift_imm(c, c->r[rs], op, (ins >> 6) & 31, &sc);
            c->r[rd] = r; nz(c, r); c->c = sc;
        }
        return;
    }
    case 1: {   /* MOV / CMP / ADD / SUB with an 8-bit immediate */
        int rd = (ins >> 8) & 7; u32 imm = ins & 0xFF;
        switch ((ins >> 11) & 3) {
        case 0: c->r[rd] = imm; nz(c, imm); break;
        case 1: sub_f(c, c->r[rd], imm, 1, 1); break;
        case 2: c->r[rd] = add_f(c, c->r[rd], imm, 0, 1); break;
        default: c->r[rd] = sub_f(c, c->r[rd], imm, 1, 1); break;
        }
        return;
    }
    case 2:
        if ((ins & 0xFC00) == 0x4000) {   /* ALU operations */
            int rd = ins & 7; u32 x = c->r[rd], y = c->r[(ins >> 3) & 7], r, sc;
            switch ((ins >> 6) & 15) {
            case 0x0: r = x & y; c->r[rd] = r; nz(c, r); break;
            case 0x1: r = x ^ y; c->r[rd] = r; nz(c, r); break;
            case 0x2: r = shift_reg(c, x, 0, y, &sc); c->r[rd] = r; nz(c, r); c->c = sc; break;
            case 0x3: r = shift_reg(c, x, 1, y, &sc); c->r[rd] = r; nz(c, r); c->c = sc; break;
            case 0x4: r = shift_reg(c, x, 2, y, &sc); c->r[rd] = r; nz(c, r); c->c = sc; break;
            case 0x5: c->r[rd] = add_f(c, x, y, c->c, 1); break;
            case 0x6: c->r[rd] = sub_f(c, x, y, c->c, 1); break;
            case 0x7: r = shift_reg(c, x, 3, y, &sc); c->r[rd] = r; nz(c, r); c->c = sc; break;
            case 0x8: nz(c, x & y); break;
            case 0x9: c->r[rd] = sub_f(c, 0, y, 1, 1); break;
            case 0xA: sub_f(c, x, y, 1, 1); break;
            case 0xB: add_f(c, x, y, 0, 1); break;
            case 0xC: r = x | y; c->r[rd] = r; nz(c, r); break;
            case 0xD: r = x * y; c->r[rd] = r; nz(c, r); break;
            case 0xE: r = x & ~y; c->r[rd] = r; nz(c, r); break;
            default: r = ~y; c->r[rd] = r; nz(c, r); break;
            }
            return;
        }
        if ((ins & 0xFC00) == 0x4400) {   /* the high registers: ADD / CMP / MOV / BX / BLX */
            int rd = (ins & 7) | ((ins >> 4) & 8), rm = (ins >> 3) & 15;
            u32 vm = c->r[rm];
            switch ((ins >> 8) & 3) {
            case 0: { u32 r = c->r[rd] + vm; if (rd == 15) go_thumb(a, r); else c->r[rd] = r; break; }
            case 1: sub_f(c, c->r[rd], vm, 1, 1); break;
            case 2: if (rd == 15) go_thumb(a, vm); else c->r[rd] = vm; break;
            default:
                if (ins & 0x80) { if (!AX_V5(a)) { undefined(a, ins, 1); return; } c->r[14] = (ip + 2) | 1; }
                go_bx(a, vm);
                break;
            }
            return;
        }
        if ((ins & 0xF800) == 0x4800) {   /* LDR from the literal pool */
            c->r[(ins >> 8) & 7] = AX_RD32(a, ((ip + 4) & ~3u) + ((ins & 0xFF) << 2));
            return;
        }
        {   /* loads and stores with a register offset */
            int rd = ins & 7; u32 ad = c->r[(ins >> 3) & 7] + c->r[(ins >> 6) & 7];
            switch ((ins >> 9) & 7) {
            case 0: AX_WR32(a, ad & ~3u, c->r[rd]); break;
            case 1: AX_WR16(a, ad & ~1u, c->r[rd]); break;
            case 2: AX_WR8(a, ad, c->r[rd] & 0xFF); break;
            case 3: c->r[rd] = (u32)(s32)(s8)AX_RD8(a, ad); break;
            case 4: c->r[rd] = ld32(a, ad); break;
            case 5: c->r[rd] = ld16u(a, ad); break;
            case 6: c->r[rd] = AX_RD8(a, ad); break;
            default: c->r[rd] = ld16s(a, ad); break;
            }
            return;
        }
    case 3: {   /* LDR / STR / LDRB / STRB with a 5-bit offset */
        int rd = ins & 7; u32 base = c->r[(ins >> 3) & 7], imm = (ins >> 6) & 31;
        if (ins & 0x1000) {
            u32 ad = base + imm;
            if (ins & 0x800) c->r[rd] = AX_RD8(a, ad); else AX_WR8(a, ad, c->r[rd] & 0xFF);
        } else {
            u32 ad = base + imm * 4;
            if (ins & 0x800) c->r[rd] = ld32(a, ad); else AX_WR32(a, ad & ~3u, c->r[rd]);
        }
        return;
    }
    case 4:
        if (!(ins & 0x1000)) {   /* LDRH / STRH with a 5-bit offset */
            int rd = ins & 7; u32 ad = c->r[(ins >> 3) & 7] + ((ins >> 6) & 31) * 2;
            if (ins & 0x800) c->r[rd] = ld16u(a, ad); else AX_WR16(a, ad & ~1u, c->r[rd]);
        } else {                 /* SP-relative */
            int rd = (ins >> 8) & 7; u32 ad = c->r[13] + ((ins & 0xFF) << 2);
            if (ins & 0x800) c->r[rd] = ld32(a, ad); else AX_WR32(a, ad & ~3u, c->r[rd]);
        }
        return;
    case 5:
        if (!(ins & 0x1000)) {   /* ADD Rd, PC / SP, #imm */
            u32 b = (ins & 0x800) ? c->r[13] : ((ip + 4) & ~3u);
            c->r[(ins >> 8) & 7] = b + ((ins & 0xFF) << 2);
            return;
        }
        if ((ins & 0xFF00) == 0xB000) {   /* ADD SP, #+-imm */
            u32 imm = (ins & 0x7F) << 2;
            c->r[13] = (ins & 0x80) ? c->r[13] - imm : c->r[13] + imm;
            return;
        }
        if ((ins & 0xF600) == 0xB400) {   /* PUSH / POP */
            u32 list = ins & 0xFF; int r = (ins >> 8) & 1;
            int n = popcount16(list) + r;
            if (ins & 0x800) {   /* POP {..., PC} */
                u32 ad = c->r[13];
                for (int i = 0; i < 8; i++) if (list & (1u << i)) { c->r[i] = AX_RD32(a, ad & ~3u); ad += 4; }
                u32 pcv = 0;
                if (r) { pcv = AX_RD32(a, ad & ~3u); ad += 4; }
                c->r[13] = ad;
                if (r) { if (AX_V5(a)) go_bx(a, pcv); else go_thumb(a, pcv); }
            } else {             /* PUSH {..., LR} */
                u32 ad = c->r[13] - 4u * n;
                c->r[13] = ad;
                for (int i = 0; i < 8; i++) if (list & (1u << i)) { AX_WR32(a, ad & ~3u, c->r[i]); ad += 4; }
                if (r) AX_WR32(a, ad & ~3u, c->r[14]);
            }
            return;
        }
        undefined(a, ins, 1);   /* BKPT and the rest */
        return;
    case 6:
        if (!(ins & 0x1000)) {   /* LDMIA / STMIA */
            int rb = (ins >> 8) & 7; u32 list = ins & 0xFF, ad = c->r[rb];
            if (!list) {   /* an empty list: ARMv4 moves the PC, both move the base by 0x40 */
                if (ins & 0x800) { if (!AX_V5(a)) go_thumb(a, AX_RD32(a, ad & ~3u)); }
                else if (!AX_V5(a)) AX_WR32(a, ad & ~3u, ip + 6);
                c->r[rb] = ad + 0x40;
                return;
            }
            int n = popcount16(list);
            if (ins & 0x800) {
                for (int i = 0; i < 8; i++) if (list & (1u << i)) { c->r[i] = AX_RD32(a, ad & ~3u); ad += 4; }
                if (!(list & (1u << rb))) c->r[rb] = ad;   /* (a loaded base wins) */
            } else {
                int first = 0; while (!(list & (1u << first))) first++;
                u32 moved = ad + 4u * n;
                for (int i = 0; i < 8; i++) if (list & (1u << i)) {
                    u32 v = (i == rb && !AX_V5(a) && i != first) ? moved : c->r[i];
                    AX_WR32(a, ad & ~3u, v); ad += 4;
                }
                c->r[rb] = moved;
            }
            return;
        }
        {
            u32 cond = (ins >> 8) & 15;
            if (cond == 15) { swi(a, ins & 0xFF); return; }
            if (cond == 14) { undefined(a, ins, 1); return; }
            if (cond_ok(c, cond)) go_thumb(a, ip + 4 + (u32)((s32)(s8)(ins & 0xFF) << 1));
            return;
        }
    default:
        switch ((ins >> 11) & 3) {
        case 0: go_thumb(a, ip + 4 + (u32)(((s32)(ins << 21)) >> 20)); return;   /* B */
        case 1: {   /* BLX suffix (ARMv5): to ARM */
            if (!AX_V5(a)) { undefined(a, ins, 1); return; }
            u32 t = (c->r[14] + ((ins & 0x7FF) << 1)) & ~3u;
            c->r[14] = (ip + 2) | 1;
            go_arm(a, t);
            return;
        }
        case 2: c->r[14] = ip + 4 + (u32)(((s32)(ins << 21)) >> 9); return;   /* BL prefix */
        default: {   /* BL suffix */
            u32 t = c->r[14] + ((ins & 0x7FF) << 1);
            c->r[14] = (ip + 2) | 1;
            go_thumb(a, t);
            return;
        }
        }
    }
}

