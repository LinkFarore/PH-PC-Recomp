/* Helpers used by recompiled ARM9 code. Every generated .c file includes this. */
#pragma once
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

typedef struct Cpu {
    u32 r[16];
    u32 n, z, c, v, q;  /* flags, each 0 or 1 */
    u32 cpsr;           /* mode / I / F / T bits; NZCVQ live in the fields above */
    u32 spsr;
    /* banked r13/r14/spsr per mode: 0 usr/sys, 1 fiq, 2 irq, 3 svc, 4 abt, 5 und */
    u32 bank_r13[6], bank_r14[6], bank_spsr[6];
} Cpu;

static inline int mode_bank(u32 mode) {
    switch (mode & 0x1F) {
    case 0x11: return 1; case 0x12: return 2; case 0x13: return 3;
    case 0x17: return 4; case 0x1B: return 5; default: return 0;
    }
}
/* STM/LDM with the S bit ('^') and no PC: transfer the user-mode r13/r14. */
static inline u32 usr_get(Cpu *c, int n) {
    if (n < 13 || mode_bank(c->cpsr) == 0) return c->r[n];
    return n == 13 ? c->bank_r13[0] : c->bank_r14[0];
}
static inline void usr_set(Cpu *c, int n, u32 v) {
    if (n < 13 || mode_bank(c->cpsr) == 0) { c->r[n] = v; return; }
    if (n == 13) c->bank_r13[0] = v; else c->bank_r14[0] = v;
}

/* Switch CPU mode, swapping banked registers. */
static inline void cpu_set_mode(Cpu *c, u32 newmode) {
    int o = mode_bank(c->cpsr), n = mode_bank(newmode);
    if (o != n) {
        c->bank_r13[o] = c->r[13]; c->bank_r14[o] = c->r[14]; c->bank_spsr[o] = c->spsr;
        c->r[13] = c->bank_r13[n]; c->r[14] = c->bank_r14[n]; c->spsr = c->bank_spsr[n];
    }
    c->cpsr = (c->cpsr & ~0x1Fu) | (newmode & 0x1F);
}

typedef void (*RecompFn)(Cpu *);

/* ---- memory (runtime/mem.c) ------------------------------------------- */
u32 rd8(u32 a);
u32 rd16(u32 a);
u32 rd32(u32 a);
void wr8(u32 a, u32 v);
void wr16(u32 a, u32 v);
void wr32(u32 a, u32 v);

/* ARMv5 LDR rotates unaligned reads; LDRH ignores bit 0 on the ARM9. */
static inline u32 ror32(u32 v, u32 n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }
#ifdef RECOMP_BUDGET
extern int g_unaligned;   /* test builds: reference emulator differs on unaligned access */
#define NOTE_UNALIGNED(x) (g_unaligned |= (x))
#else
#define NOTE_UNALIGNED(x) ((void)0)
#endif
static inline u32 rd32_rot(u32 a) { NOTE_UNALIGNED((a & 3) != 0); return ror32(rd32(a & ~3u), (a & 3) * 8); }
static inline u32 rd16_al(u32 a) { NOTE_UNALIGNED(a & 1); return rd16(a & ~1u); }
static inline u32 rds16(u32 a) { NOTE_UNALIGNED(a & 1); return (u32)(s32)(s16)rd16(a & ~1u); }
static inline u32 rds8(u32 a) { return (u32)(s32)(s8)rd8(a); }

/* ---- runtime services (runtime/dispatch.c, hle.c) ---------------------- */
void rt_call(Cpu *c, u32 addr);                 /* call any guest address */
void rt_interp_fn(Cpu *c, u32 addr);            /* run this function on the interpreter (DS Protect code) */
void rt_jump_ext(Cpu *c, u32 addr, u32 from);   /* tail jump out of a function */
void rt_continue_ext(Cpu *c, u32 addr, u32 ret, u32 from);   /* run from addr until it returns to ret */
extern u32 g_unwind;   /* non-zero: a jump targeted an outer frame's return address */
void rt_swi(Cpu *c, u32 num, u32 pc);
void rt_undef(Cpu *c, u32 pc, u32 ins);
void rt_mcr(Cpu *c, u32 ins, u32 val, u32 pc);
u32 rt_mrc(Cpu *c, u32 ins, u32 pc);
void rt_exc_return(Cpu *c, u32 target, u32 pc);
void rt_msr(Cpu *c, u32 val, u32 mask, int spsr);
u32 rt_mrs(Cpu *c, int spsr);
void rt_bad_jump(Cpu *c, u32 target, u32 pc);

#ifdef RECOMP_BUDGET
extern int64_t g_budget;
void rt_budget(Cpu *c, u32 pc);
extern char *g_stack_limit;
#define TICK(pc) do { if (--g_budget < 0) rt_budget(c, pc); } while (0)
#define ENTRY(pc) do { if (--g_budget < 0 || (char *)__builtin_frame_address(0) < g_stack_limit) rt_budget(c, pc); } while (0)
#else
extern u32 g_tick, g_tick_limit;
void rt_service(Cpu *c);
/* loop back-edges keep emulated time moving and let pending IRQs in */
#define TICK(pc) do { if (++g_tick >= g_tick_limit) rt_service(c); } while (0)
/* debug builds (-DST_CALLTRACE): every function entry is kept (pc, return address) in
 * a ring the crash report prints */
#ifdef ST_CALLTRACE
extern u32 g_ctr_pc[256], g_ctr_lr[256]; extern unsigned g_ctr_i; extern int g_ctr_count_on; void ctr_count(u32 pc, u32 lr);
#define ENTRY(pc) do { g_ctr_pc[g_ctr_i & 255] = (pc); g_ctr_lr[g_ctr_i++ & 255] = R[14]; if (g_ctr_count_on) ctr_count(pc, R[14]); } while (0)
#else
#define ENTRY(pc) ((void)0)
#endif
#endif

#ifdef RECOMP_TRACE
void rt_trace(Cpu *c, u32 pc);
#define INS(pc) rt_trace(c, pc)
#else
#define INS(pc) ((void)0)
#endif

/* ---- flags -------------------------------------------------------------- */
#define R (c->r)
#define NZ(x) do { u32 _t = (x); c->n = _t >> 31; c->z = _t == 0; } while (0)

static inline u32 op_adds(Cpu *c, u32 a, u32 b) {
    u32 r = a + b;
    c->n = r >> 31; c->z = r == 0; c->c = r < a; c->v = ((a ^ r) & (b ^ r)) >> 31;
    return r;
}
static inline u32 op_subs(Cpu *c, u32 a, u32 b) {
    u32 r = a - b;
    c->n = r >> 31; c->z = r == 0; c->c = a >= b; c->v = ((a ^ b) & (a ^ r)) >> 31;
    return r;
}
static inline u32 op_adcs(Cpu *c, u32 a, u32 b) {
    u64 w = (u64)a + b + c->c; u32 r = (u32)w;
    c->n = r >> 31; c->z = r == 0; c->c = (u32)(w >> 32); c->v = (~(a ^ b) & (a ^ r)) >> 31;
    return r;
}
static inline u32 op_sbcs(Cpu *c, u32 a, u32 b) {
    u32 borrow = !c->c; u32 r = a - b - borrow;
    c->n = r >> 31; c->z = r == 0; c->c = (u64)a >= (u64)b + borrow; c->v = ((a ^ b) & (a ^ r)) >> 31;
    return r;
}

/* Shifts with carry-out (register-specified amounts, full ARM semantics). */
static inline u32 sh_lsl(Cpu *c, u32 v, u32 n, int setc) {
    n &= 0xFF;
    if (n == 0) return v;
    if (n < 32) { if (setc) c->c = (v >> (32 - n)) & 1; return v << n; }
    if (setc) c->c = n == 32 ? v & 1 : 0;
    return 0;
}
static inline u32 sh_lsr(Cpu *c, u32 v, u32 n, int setc) {
    n &= 0xFF;
    if (n == 0) return v;
    if (n < 32) { if (setc) c->c = (v >> (n - 1)) & 1; return v >> n; }
    if (setc) c->c = n == 32 ? v >> 31 : 0;
    return 0;
}
static inline u32 sh_asr(Cpu *c, u32 v, u32 n, int setc) {
    n &= 0xFF;
    if (n == 0) return v;
    if (n < 32) { if (setc) c->c = ((s32)v >> (n - 1)) & 1; return (u32)((s32)v >> n); }
    if (setc) c->c = v >> 31;
    return (u32)((s32)v >> 31);
}
static inline u32 sh_ror(Cpu *c, u32 v, u32 n, int setc) {
    n &= 0xFF;
    if (n == 0) return v;
    n &= 31;
    if (n == 0) { if (setc) c->c = v >> 31; return v; }
    if (setc) c->c = (v >> (n - 1)) & 1;
    return (v >> n) | (v << (32 - n));
}

static inline u32 sat_add(Cpu *c, u32 a, u32 b) {
    s64 r = (s64)(s32)a + (s32)b;
    if (r > 0x7FFFFFFF) { c->q = 1; return 0x7FFFFFFF; }
    if (r < -0x80000000LL) { c->q = 1; return 0x80000000u; }
    return (u32)r;
}
static inline u32 sat_sub(Cpu *c, u32 a, u32 b) {
    s64 r = (s64)(s32)a - (s32)b;
    if (r > 0x7FFFFFFF) { c->q = 1; return 0x7FFFFFFF; }
    if (r < -0x80000000LL) { c->q = 1; return 0x80000000u; }
    return (u32)r;
}
static inline u32 clz32(u32 v) { return v ? (u32)__builtin_clz(v) : 32; }

/* Condition codes */
#define C_EQ (c->z)
#define C_NE (!c->z)
#define C_CS (c->c)
#define C_CC (!c->c)
#define C_MI (c->n)
#define C_PL (!c->n)
#define C_VS (c->v)
#define C_VC (!c->v)
#define C_HI (c->c && !c->z)
#define C_LS (!c->c || c->z)
#define C_GE (c->n == c->v)
#define C_LT (c->n != c->v)
#define C_GT (!c->z && c->n == c->v)
#define C_LE (c->z || c->n != c->v)
