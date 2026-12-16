/* The fallback for game code the recompiler never saw: a call or jump to an address
 * with no recompiled function there (code the static scan missed, a computed jump
 * into the middle of a function, code the game builds at run time) runs on an ARM946
 * interpreter (the port's own, armcore.c; Unicorn up to 0.9.1) instead of stopping the game.
 *
 * It runs from that address until the code returns to the caller's return address.
 * When the interpreted code reaches the start of a function that *is* recompiled, it
 * stops and runs that function natively (registers handed over through the Cpu), then
 * carries on at the return address. Memory: main RAM, the TCMs, port memory and the
 * BIOS are the runtime's own arrays; I/O, palette, VRAM and OAM go through rd/wr.
 * SWIs go to the runtime's own (rt_swi). Time moves on every 50,000 instructions
 * (rt_service), so a wait loop sees its interrupt.
 *
 * Each use is logged once per address ("fallback: ..."); PH_INTERP=addr,addr makes
 * those recompiled functions run here instead (to test the fallback). */
#include "rt.h"
#include "functable.h"

extern u8 g_itcm[0x8000], g_dtcm[0x4000], g_bios9[0x1000];
extern u8 g_portmem[];
const FuncEntry *dispatch_find_native(u32 addr);
const FuncEntry *dispatch_find(u32 addr);
void run_fn_entry(Cpu *c, const FuncEntry *f, u32 ret);
void rt_service(Cpu *c);
extern u32 g_tick;
extern u32 g_unwind;

/* the run in progress (nested runs save and restore it) */
typedef struct { u32 entry; const FuncEntry *pending; u32 pending_pc; int swi; u32 swi_num, swi_ret; } Run;

static void note(u32 addr, const char *why) {
    static u32 seen[64]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == addr) return;
    if (n >= 64) return;   /* (after 64 addresses, quiet) */
    seen[n++] = addr;
    LOG(0, "fallback: %s %08x runs on the interpreter (lr %08x)\n", why, addr, g_cpu9 ? g_cpu9->r[14] : 0);
}

/* ------------------------------------------------ the interpreter (armcore.c)
 * The run works on the thread's own
 * Cpu record (no copying in and out); the core is local to the run, so a run on another
 * thread (a fiber switch inside an SWI or a native call) has its own. SWIs, coprocessor
 * instructions and reaching a recompiled function stop the core, and are done here with
 * the core idle, as the Unicorn version did. */
#include "armcore.h"
typedef struct { ArmCore a; Run run; u32 cp_ins; int cp; } Run9;
static u32 b9_rd8(u32 a) { return rd8(a); }
static u32 b9_rd16(u32 a) { return rd16(a); }
static u32 b9_rd32(u32 a) { return rd32(a); }
static void b9_wr8(u32 a, u32 v) { wr8(a, v); }
static void b9_wr16(u32 a, u32 v) { wr16(a, v); }
static void b9_wr32(u32 a, u32 v) { wr32(a, v); }
static const ArmBus k_bus9 = { b9_rd8, b9_rd16, b9_rd32, b9_wr8, b9_wr16, b9_wr32, b9_rd16, b9_rd32 };
static int r9_swi(ArmCore *a, u32 num) {
    Run9 *x = (Run9 *)a;
    x->run.swi = 1; x->run.swi_num = num; x->run.swi_ret = a->pc | ((a->c->cpsr >> 5) & 1);
    a->stop = 1;
    return 1;
}
static void r9_cp(ArmCore *a, u32 ins) {
    Run9 *x = (Run9 *)a;
    if ((ins & 0x0F000010) != 0x0E000010) { LOG(0, "fallback: coprocessor instruction %08x at %08x skipped\n", ins, a->pc - 4); return; }
    x->cp = 1; x->cp_ins = ins; a->stop = 1;   /* MCR / MRC: done by run9 with the core idle */
}
static int r9_undef(ArmCore *a, u32 ins, int thumb) {
    LOG(0, "fallback: undefined instruction %0*x at %08x\n", thumb ? 4 : 8, ins, a->pc - (thumb ? 2 : 4));
    a->stop = 1;
    return 1;
}
static void r9_branched(ArmCore *a, u32 target) {
    Run9 *x = (Run9 *)a;
    if ((target & ~1u) == x->run.entry) return;
    const FuncEntry *f = dispatch_find_native(target);
    if (f && f->addr == (target & ~1u)) { x->run.pending = f; x->run.pending_pc = target & ~1u; a->stop = 1; }
}

static int run9(Cpu *c, u32 addr, u32 ret) {
    Run9 x; memset(&x, 0, sizeof x);
    x.a.c = c; x.a.bus = &k_bus9; x.a.v5 = 1; x.a.vectors = 0xFFFF0000u;
    x.a.swi = r9_swi; x.a.cp = r9_cp; x.a.undef = r9_undef; x.a.branched = r9_branched;
    x.a.stop_at = ret & ~1u;
    u32 pc = addr;
    u64 total = 0;
    for (;;) {
        if (((pc ^ ret) & ~1u) == 0) break;
        x.run.entry = pc & ~1u; x.run.pending = NULL; x.run.swi = 0; x.cp = 0;
        arm_jump(&x.a, pc);
        u64 ran = arm_run(&x.a, 50000);
        pc = x.a.pc | ((c->cpsr >> 5) & 1);
        c->cpsr &= ~0x20u;   /* (the T bit is the code's, not the caller's) */
        if (x.run.pending) {   /* a recompiled function: natively, then on at the return address */
            u32 lr = c->r[14];
            c->r[15] = x.run.pending_pc;
            run_fn_entry(c, x.run.pending, lr);
            if (g_unwind) return 1;
            pc = lr;
            continue;
        }
        if (x.run.swi) { rt_swi(c, x.run.swi_num, x.run.swi_ret); pc = x.run.swi_ret; continue; }
        if (x.cp) {   /* MCR / MRC (CP15: the wait for an interrupt, the TCM regions, ...) */
            u32 ins = x.cp_ins, at = (pc & ~1u) - 4; int rd = (ins >> 12) & 15;
            if (ins & (1u << 20)) {
                u32 v = rt_mrc(c, ins, at);
                if (rd == 15) { c->n = v >> 31; c->z = (v >> 30) & 1; c->c = (v >> 29) & 1; c->v = (v >> 28) & 1; }
                else c->r[rd] = v;
            } else rt_mcr(c, ins, rd == 15 ? at + 12 : c->r[rd], at);
            continue;
        }
        if (((pc ^ ret) & ~1u) == 0) break;
        if (x.a.stop) { LOG(0, "fallback: stopped at %08x (from %08x)\n", pc, addr); return 0; }
        (void)ran;
        /* the instruction budget ran out: let time move on (interrupts, timers) */
        total += 50000;
        if (total > 2000000000ull) DIE("fallback: code at %08x ran for 2 billion instructions\n", addr);
        g_tick = 4096; c->r[15] = pc; rt_service(c);
    }
    return 1;
}

/* run from addr until the code returns to ret; 1 if it did */
int interp_run(Cpu *c, u32 addr, u32 ret, const char *why) {
    note(addr, why);
    return run9(c, addr, ret);
}

/* functions the recompiler sent here (DS Protect: encrypted in the ROM, decrypted in RAM
 * only while they run); a call to one runs it from RAM on the interpreter */
extern const u32 g_interp_funcs[]; extern const unsigned g_num_interp_funcs;
void rt_interp_fn(Cpu *c, u32 addr) {
    static int lg = -1; if (lg < 0) lg = getenv("ST_DSPLOG") != NULL;
    u32 a0 = c->r[0], lr = c->r[14];
    if (!interp_run(c, addr, c->r[14], "DS Protect function"))
        DIE("DS Protect function %08x: the interpreter could not run it\n", addr);
    if (lg) fprintf(stderr, "[dsprot] f%llu %08x(r0 %08x) from %08x -> %08x\n", (unsigned long long)g_frames, addr, a0, lr, c->r[0]);
}
static int listed_interp(u32 a) {
    static u32 lo = 1, hi = 0;
    if (lo > hi) { lo = ~0u; hi = 0; for (unsigned i = 0; i < g_num_interp_funcs; i++) { if (g_interp_funcs[i] < lo) lo = g_interp_funcs[i]; if (g_interp_funcs[i] > hi) hi = g_interp_funcs[i]; } }
    if (a < lo || a > hi) return 0;
    for (unsigned i = 0; i < g_num_interp_funcs; i++) if (g_interp_funcs[i] == a) return 1;
    return 0;
}

/* PH_INTERP=addr,addr: these recompiled functions run on the interpreter (a test) */
int interp_forced(u32 addr) {
    if (listed_interp(addr & ~1u)) return 1;
    static u32 list[32]; static int n = -1, all;
    if (n < 0) {
        n = 0; const char *e = getenv("PH_INTERP");
        /* (a test of the interpreter: "ovl" interprets every overlay function (the game's own code) reached through
         * the dispatcher and all it calls, except the hooked ones listed in PH_HLEFILE (recomp/hle_st.txt), which
         * must stay native; the main module (SDK, OS) stays native) */
        all = e && !strcmp(e, "ovl");
        if (all) {
            e = NULL;
            const char *hf = getenv("PH_HLEFILE"); FILE *f = hf ? fopen(hf, "r") : NULL; char ln[256];
            while (f && fgets(ln, sizeof ln, f)) { char m[32]; unsigned ad; if (sscanf(ln, "%31[^:]:%x", m, &ad) == 2 && n < 32) list[n++] = ad; }
            if (f) fclose(f);
            LOG(0, "interpreter test: overlay code interpreted, %d hooked functions kept native\n", n);
        }
        if (e) { char b[512]; snprintf(b, sizeof b, "%s", e); for (char *t = strtok(b, ","); t && n < 32; t = strtok(NULL, ",")) list[n++] = (u32)strtoul(t, 0, 16) & ~1u; }
    }
    if (all) {
        for (int i = 0; i < n; i++) if (list[i] == (addr & ~1u)) return 0;
        const FuncEntry *f = dispatch_find(addr);
        return f && g_module_names[f->module][0] == 'o';
    }
    for (int i = 0; i < n; i++) if (list[i] == (addr & ~1u)) return 1;
    return 0;
}
