/* Minimal runtime used by the differential tester (tests/difftest.py).
 * Memory is a set of flat regions matching what Unicorn maps; any access
 * outside them aborts the run. SWI / CP15 / undefined stop the run so the
 * reference emulator can be stopped at the same instruction. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arm.h"
#include "functable.h"

enum { ST_OK, ST_FAULT, ST_BUDGET, ST_SWI, ST_STOP, ST_NOFUNC, ST_BADJUMP };

typedef struct { u32 base, size; u8 *mem; } Region;
static Region g_reg[16];
static int g_nreg;
static jmp_buf g_jb;
static int g_loaded[128];
int64_t g_budget;
char *g_stack_limit;
u32 g_stop_pc, g_stop_info, g_fault_addr;

void *t_map(u32 base, u32 size) {
    Region *r = &g_reg[g_nreg++];
    r->base = base; r->size = size; r->mem = calloc(1, size);
    return r->mem;
}
void t_set_loaded(int module, int on) { g_loaded[module] = on; }
int t_num_funcs(void) { return (int)g_num_funcs; }
const FuncEntry *t_func(int i) { return &g_funcs[i]; }
const char *t_module_name(int i) { return g_module_names[i]; }

static inline u8 *ptr(u32 a, u32 n) {
    for (int i = 0; i < g_nreg; i++) {
        Region *r = &g_reg[i];
        if (a - r->base < r->size && a - r->base + n <= r->size) return r->mem + (a - r->base);
    }
    g_fault_addr = a;
    longjmp(g_jb, ST_FAULT);
}
u32 rd8(u32 a) { return *ptr(a, 1); }
int g_unaligned;
u32 rd16(u32 a) { g_unaligned |= a & 1; u16 v; memcpy(&v, ptr(a & ~1u, 2), 2); return v; }
u32 rd32(u32 a) { g_unaligned |= (a & 3) != 0; u32 v; memcpy(&v, ptr(a & ~3u, 4), 4); return v; }
void wr8(u32 a, u32 v) { *ptr(a, 1) = (u8)v; }
void wr16(u32 a, u32 v) { g_unaligned |= a & 1; u16 x = (u16)v; memcpy(ptr(a & ~1u, 2), &x, 2); }
void wr32(u32 a, u32 v) { g_unaligned |= (a & 3) != 0; memcpy(ptr(a & ~3u, 4), &v, 4); }

static const FuncEntry *lookup(u32 addr) {
    addr &= ~1u;
    unsigned lo = 0, hi = g_num_funcs;
    while (lo < hi) {   /* g_funcs is not globally sorted: linear fallback */
        break;
    }
    for (unsigned i = 0; i < g_num_funcs; i++)
        if (g_funcs[i].addr == addr && g_loaded[g_funcs[i].module]) return &g_funcs[i];
    (void)lo; (void)hi;
    return NULL;
}

void rt_call(Cpu *c, u32 addr) {
    const FuncEntry *f = lookup(addr);
    if (!f) { g_stop_pc = addr; longjmp(g_jb, ST_NOFUNC); }
    f->fn(c);
}
u32 g_unwind;
void rt_jump_ext(Cpu *c, u32 addr, u32 from) { (void)from; rt_call(c, addr); }
void rt_continue_ext(Cpu *c, u32 addr, u32 ret, u32 from) {
    for (int guard = 0; guard < 100000 && ((addr ^ ret) & ~1u); guard++) {
        u32 lr = c->r[14];
        rt_jump_ext(c, addr, from);
        addr = lr;
    }
}
void rt_swi(Cpu *c, u32 num, u32 pc) { (void)c; g_stop_pc = pc; g_stop_info = num; longjmp(g_jb, ST_SWI); }
void rt_undef(Cpu *c, u32 pc, u32 ins) { (void)c; g_stop_pc = pc; g_stop_info = ins; longjmp(g_jb, ST_STOP); }
void rt_mcr(Cpu *c, u32 ins, u32 val, u32 pc) { (void)val; rt_undef(c, pc, ins); }
u32 rt_mrc(Cpu *c, u32 ins, u32 pc) { rt_undef(c, pc, ins); return 0; }
void rt_exc_return(Cpu *c, u32 t, u32 pc) { rt_undef(c, pc, t); }
void rt_bad_jump(Cpu *c, u32 t, u32 pc) { (void)c; g_stop_pc = pc; g_stop_info = t; longjmp(g_jb, ST_BADJUMP); }
void rt_budget(Cpu *c, u32 pc) { (void)c; g_stop_pc = pc; longjmp(g_jb, ST_BUDGET); }

u32 rt_mrs(Cpu *c, int spsr) {
    if (spsr) return c->spsr;
    return (c->n << 31) | (c->z << 30) | (c->c << 29) | (c->v << 28) | (c->q << 27) | (c->cpsr & 0xFF);
}
void rt_msr(Cpu *c, u32 v, u32 mask, int spsr) {
    u32 m = 0;
    if (mask & 1) m |= 0xFF;
    if (mask & 2) m |= 0xFF00;
    if (mask & 4) m |= 0xFF0000;
    if (mask & 8) m |= 0xFF000000;
    if (spsr) { c->spsr = (c->spsr & ~m) | (v & m); return; }
    if (mask & 8) { c->n = v >> 31; c->z = (v >> 30) & 1; c->c = (v >> 29) & 1; c->v = (v >> 28) & 1; c->q = (v >> 27) & 1; }
    if (mask & 1) { cpu_set_mode(c, v & 0x1F); c->cpsr = (c->cpsr & ~0xE0u) | (v & 0xE0); }
}

int t_run(int idx, Cpu *c, int64_t budget) {
    g_budget = budget;
    g_unaligned = 0;
    char here;
    g_stack_limit = &here - (2u << 20);   /* allow 2 MiB of host stack */
    int st = setjmp(g_jb);
    if (st == 0) {
        g_funcs[idx].fn(c);
        return g_unaligned ? 7 : ST_OK;
    }
    return (g_unaligned && st != ST_FAULT) ? 7 : st;
}

#ifdef RECOMP_TRACE
typedef struct { u32 pc, r[15], flags; } TraceEnt;
TraceEnt *g_trace; int g_trace_n, g_trace_cap;
void t_trace_alloc(int cap) { g_trace = realloc(g_trace, sizeof(TraceEnt) * cap); g_trace_cap = cap; g_trace_n = 0; }
int t_trace_count(void) { return g_trace_n; }
TraceEnt *t_trace_buf(void) { return g_trace; }
void rt_trace(Cpu *c, u32 pc) {
    if (g_trace_n >= g_trace_cap) return;
    TraceEnt *e = &g_trace[g_trace_n++];
    e->pc = pc; memcpy(e->r, c->r, 15 * 4);
    e->flags = (c->n << 3) | (c->z << 2) | (c->c << 1) | c->v;
}
#endif

/* HLE hooks from recomp/hle.txt: the tests run the original save and treat a
 * context load (a thread switch) as a stop point. */
void f_main_0200dd04_orig(Cpu *c);
void hle_os_save_context(Cpu *c) { f_main_0200dd04_orig(c); }
void hle_os_load_context(Cpu *c) { (void)c; g_stop_pc = 0x0200dd50; longjmp(g_jb, ST_STOP); }
void f_ov000_0208a404_orig(Cpu *c);
void f_itcm_01ffb7ec_orig(Cpu *c);
void hle_map_view_bounds(Cpu *c) { f_ov000_0208a404_orig(c); }
void hle_screen_to_world(Cpu *c) { f_itcm_01ffb7ec_orig(c); }
void f_ov004_02100bec_orig(Cpu *c);
void hle_load_dest(Cpu *c) { f_ov004_02100bec_orig(c); }
void f_main_0202d3b8_orig(Cpu *c);
void hle_load_file(Cpu *c) { f_main_0202d3b8_orig(c); }
