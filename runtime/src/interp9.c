/* The fallback for game code the recompiler never saw: a call or jump to an address
 * with no recompiled function there (code the static scan missed, a computed jump
 * into the middle of a function, code the game builds at run time) runs on an ARM946
 * interpreter (Unicorn) instead of stopping the game.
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
#include <unicorn/unicorn.h>
#include "rt.h"
#include "functable.h"

extern u8 g_itcm[0x8000], g_dtcm[0x4000], g_bios9[0x1000];
extern u8 g_portmem[];
const FuncEntry *dispatch_find_native(u32 addr);
void run_fn_entry(Cpu *c, const FuncEntry *f, u32 ret);
void rt_service(Cpu *c);
extern u32 g_tick;
extern u32 g_unwind;

static uc_engine *g_u;
static int g_ok = -1;

/* the run in progress (nested runs save and restore it) */
typedef struct { u32 entry; const FuncEntry *pending; u32 pending_pc; int swi; u32 swi_num, swi_ret; } Run;
static Run *g_run;

static uint64_t io_rd(uc_engine *uc, uint64_t off, unsigned size, void *ud) {
    (void)uc; u32 a = (u32)(uintptr_t)ud + (u32)off;
    return size == 1 ? rd8(a) : size == 2 ? rd16(a) : rd32(a);
}
static void io_wr(uc_engine *uc, uint64_t off, unsigned size, uint64_t v, void *ud) {
    (void)uc; u32 a = (u32)(uintptr_t)ud + (u32)off;
    if (size == 1) wr8(a, (u32)v); else if (size == 2) wr16(a, (u32)v); else wr32(a, (u32)v);
}
static void on_block(uc_engine *uc, uint64_t addr, uint32_t size, void *ud) {
    (void)size; (void)ud;
    Run *r = g_run;
    {   /* debug: PH_ITRACE=1 prints every block the interpreter runs, with r0-r3, r12, sp, lr */
        static int tr = -1; if (tr < 0) tr = getenv("PH_ITRACE") != NULL;
        {   /* debug: PH_IDUMP=addr,len dumps guest bytes when the interpreter enters addr */
            static u32 da = 1, dl; if (da == 1) { const char *e = getenv("PH_IDUMP"); da = 0; if (e) sscanf(e, "%x,%x", &da, &dl); }
            if (da && (u32)addr == da) { FILE *f = fopen("idump.bin", "wb"); if (f) { for (u32 i = 0; i < dl; i++) fputc(rd8(da + i), f); fclose(f); } }
        }
        if (tr) { u32 v[7]; int ids[7] = {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR};
            for (int i = 0; i < 7; i++) uc_reg_read(uc, ids[i], &v[i]);
            fprintf(stderr, "itrace %08x r0 %08x r1 %08x r2 %08x r3 %08x r12 %08x sp %08x lr %08x\n", (u32)addr, v[0], v[1], v[2], v[3], v[4], v[5], v[6]); }
    }
    if (!r || (u32)addr == r->entry) return;
    u32 cpsr; uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr);
    const FuncEntry *f = dispatch_find_native((u32)addr | ((cpsr >> 5) & 1));
    if (f && f->addr == (u32)addr) { r->pending = f; r->pending_pc = (u32)addr; uc_emu_stop(uc); }
}
static void on_intr(uc_engine *uc, uint32_t intno, void *ud) {
    (void)ud;
    Run *r = g_run;
    u32 pc, cpsr; uc_reg_read(uc, UC_ARM_REG_PC, &pc); uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr);
    if (intno == 2 && r) {   /* SWI: the comment field of the instruction before pc */
        int thumb = (cpsr >> 5) & 1;
        u32 num = thumb ? rd16(pc - 2) & 0xFF : (rd32(pc - 4) >> 16) & 0xFF;
        r->swi = 1; r->swi_num = num; r->swi_ret = pc | (u32)thumb;
        uc_emu_stop(uc);
        return;
    }
    LOG(0, "fallback: exception %u at %08x\n", intno, pc);
    uc_emu_stop(uc);
}
static bool on_unmapped(uc_engine *uc, uc_mem_type type, uint64_t addr, int size, int64_t value, void *ud) {
    (void)uc; (void)size; (void)value; (void)ud;
    LOG(0, "fallback: unmapped %s at %08llx\n", type == UC_MEM_WRITE_UNMAPPED ? "write" : type == UC_MEM_FETCH_UNMAPPED ? "fetch" : "read",
        (unsigned long long)addr);
    return false;
}

static int init(void) {
    if (g_ok >= 0) return g_ok;
    g_ok = 0;
    if (uc_open(UC_ARCH_ARM, UC_MODE_ARM, &g_u) != UC_ERR_OK) return 0;
    uc_ctl_set_cpu_model(g_u, UC_CPU_ARM_946);
    uc_mem_map_ptr(g_u, 0x00000000, 0x8000, UC_PROT_ALL, g_itcm);   /* ITCM and its mirror */
    uc_mem_map_ptr(g_u, 0x01FF8000, 0x8000, UC_PROT_ALL, g_itcm);
    uc_mem_map_ptr(g_u, 0x02000000, MAIN_SIZE, UC_PROT_ALL, g_main);
    uc_mem_map_ptr(g_u, 0x02400000, 0x3E0000, UC_PROT_ALL, g_main);   /* the main RAM mirror up to the DTCM */
    uc_mem_map_ptr(g_u, 0x027E0000, 0x4000, UC_PROT_ALL, g_dtcm);
    uc_mem_map_ptr(g_u, 0x027E4000, 0x1C000, UC_PROT_ALL, g_main + 0x3E4000);
    uc_mmio_map(g_u, 0x03000000, 0x01000000, io_rd, (void *)(uintptr_t)0x03000000, io_wr, (void *)(uintptr_t)0x03000000);
    uc_mmio_map(g_u, 0x04000000, 0x01000000, io_rd, (void *)(uintptr_t)0x04000000, io_wr, (void *)(uintptr_t)0x04000000);
    uc_mmio_map(g_u, 0x05000000, 0x03000000, io_rd, (void *)(uintptr_t)0x05000000, io_wr, (void *)(uintptr_t)0x05000000);
    uc_mmio_map(g_u, 0x08000000, 0x02000000, io_rd, (void *)(uintptr_t)0x08000000, io_wr, (void *)(uintptr_t)0x08000000);
    uc_mem_map_ptr(g_u, PORTMEM_BASE, PORTMEM_SIZE, UC_PROT_ALL, g_portmem);
    uc_mem_map_ptr(g_u, 0xFFFF0000, 0x1000, UC_PROT_READ | UC_PROT_EXEC, g_bios9);
    uc_hook h;
    uc_hook_add(g_u, &h, UC_HOOK_BLOCK, (void *)on_block, NULL, 1, 0);
    uc_hook_add(g_u, &h, UC_HOOK_INTR, (void *)on_intr, NULL, 1, 0);
    uc_hook_add(g_u, &h, UC_HOOK_MEM_UNMAPPED, (void *)on_unmapped, NULL, 1, 0);
    g_ok = 1;
    return 1;
}

static const int k_regs[16] = {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
    UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_R12,
    UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC};
static void to_uc(const Cpu *c, u32 pc) {
    u32 flags = c->n << 31 | c->z << 30 | c->c << 29 | c->v << 28 | c->q << 27;
    /* the other modes' banked registers first, then the current mode */
    static const u32 modes[] = {0x1F, 0x11, 0x12, 0x13, 0x17, 0x1B};
    int cur = mode_bank(c->cpsr);
    for (int k = 0; k < 6; k++) {
        if (k == cur) continue;
        u32 m = (c->cpsr & ~0x3Fu) | modes[k];
        uc_reg_write(g_u, UC_ARM_REG_CPSR, &m);
        uc_reg_write(g_u, UC_ARM_REG_SP, &c->bank_r13[k]);
        uc_reg_write(g_u, UC_ARM_REG_LR, &c->bank_r14[k]);
        if (k) uc_reg_write(g_u, UC_ARM_REG_SPSR, &c->bank_spsr[k]);
    }
    u32 cpsr = (c->cpsr & ~0x20u) | flags | ((pc & 1) ? 0x20 : 0);
    uc_reg_write(g_u, UC_ARM_REG_CPSR, &cpsr);
    for (int i = 0; i < 15; i++) uc_reg_write(g_u, k_regs[i], &c->r[i]);
    if (cur) uc_reg_write(g_u, UC_ARM_REG_SPSR, &c->spsr);
    u32 p = pc & ~1u; uc_reg_write(g_u, UC_ARM_REG_PC, &p);
}
void cpu_load_cpsr(Cpu *c, u32 v);
static u32 from_uc(Cpu *c) {
    u32 cpsr, pc;
    uc_reg_read(g_u, UC_ARM_REG_CPSR, &cpsr); uc_reg_read(g_u, UC_ARM_REG_PC, &pc);
    if (mode_bank(cpsr) != mode_bank(c->cpsr)) cpu_set_mode(c, cpsr & 0x1F);
    for (int i = 0; i < 15; i++) uc_reg_read(g_u, k_regs[i], &c->r[i]);
    if (mode_bank(cpsr)) uc_reg_read(g_u, UC_ARM_REG_SPSR, &c->spsr);
    c->n = cpsr >> 31 & 1; c->z = cpsr >> 30 & 1; c->c = cpsr >> 29 & 1; c->v = cpsr >> 28 & 1; c->q = cpsr >> 27 & 1;
    c->cpsr = (c->cpsr & ~0xFFu) | (cpsr & 0xDF);   /* mode / I / F (T is the code's, not the caller's) */
    return pc | ((cpsr >> 5) & 1);
}

static void note(u32 addr, const char *why) {
    static u32 seen[64]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == addr) return;
    if (n < 64) seen[n++] = addr;
    LOG(0, "fallback: %s %08x runs on the interpreter (lr %08x)\n", why, addr, g_cpu9 ? g_cpu9->r[14] : 0);
}

/* run from addr until the code returns to ret; 1 if it did */
int interp_run(Cpu *c, u32 addr, u32 ret, const char *why) {
    if (!init()) return 0;
    note(addr, why);
    Run run = {0}, *outer = g_run;
    uc_ctl_flush_tb(g_u);   /* the code in RAM may have changed (overlays) */
    u32 pc = addr;
    u64 total = 0;
    for (;;) {
        if (((pc ^ ret) & ~1u) == 0) break;
        run.entry = pc & ~1u; run.pending = NULL; run.swi = 0;
        to_uc(c, pc);
        g_run = &run;
        uc_err e = uc_emu_start(g_u, pc, ret & ~1u, 0, 50000);
        g_run = outer;
        pc = from_uc(c);
        if (e != UC_ERR_OK) { LOG(0, "fallback: %s at %08x (from %08x)\n", uc_strerror(e), pc, addr); return 0; }
        if (run.pending) {   /* a recompiled function: natively, then on at the return address */
            u32 lr = c->r[14];
            if (getenv("PH_ITRACE")) fprintf(stderr, "itrace native %08x (lr %08x)\n", run.pending_pc, lr);
            c->r[15] = run.pending_pc;
            run_fn_entry(c, run.pending, lr);
            if (g_unwind) return 1;
            /* native code may have rewritten code in RAM (Spirit Tracks' copy protection
             * decrypts functions in place with a recompiled routine): Unicorn never saw
             * those writes, so its translations of that memory may be stale */
            uc_ctl_flush_tb(g_u);
            pc = lr;
            continue;
        }
        if (run.swi) { rt_swi(c, run.swi_num, run.swi_ret); uc_ctl_flush_tb(g_u); pc = run.swi_ret; continue; }
        if (((pc ^ ret) & ~1u) == 0) break;
        /* the instruction budget ran out: let time move on (interrupts, timers) */
        total += 50000;
        if (total > 2000000000ull) DIE("fallback: code at %08x ran for 2 billion instructions\n", addr);
        g_tick = 4096; c->r[15] = pc; rt_service(c);
        uc_ctl_flush_tb(g_u);   /* interrupt handlers and other threads ran natively */
    }
    return 1;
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
    static u32 list[32]; static int n = -1;
    if (n < 0) {
        n = 0; const char *e = getenv("PH_INTERP");
        if (e) { char b[512]; snprintf(b, sizeof b, "%s", e); for (char *t = strtok(b, ","); t && n < 32; t = strtok(NULL, ",")) list[n++] = (u32)strtoul(t, 0, 16) & ~1u; }
    }
    for (int i = 0; i < n; i++) if (list[i] == (addr & ~1u)) return 1;
    return 0;
}
