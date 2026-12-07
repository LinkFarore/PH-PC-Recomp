/* Address -> recompiled function lookup. Overlays share addresses, so when
 * several functions start at the same address the one whose original bytes
 * match what is currently in RAM wins. */
#include "rt.h"
#include "functable.h"

#define HBITS 16
static int32_t g_head[1 << HBITS];
static int32_t *g_next;

/* kept as they are in this run when a save state is loaded (state.c): host pointers */
void state_keep(void *p, size_t n);
__attribute__((constructor)) static void keep_next(void) { state_keep(&g_next, sizeof g_next); }

static inline u32 hsh(u32 a) { return (a * 2654435761u) >> (32 - HBITS); }

void dispatch_init(void) {
    memset(g_head, 0xFF, sizeof g_head);
    g_next = malloc(sizeof(int32_t) * g_num_funcs);
    for (unsigned i = 0; i < g_num_funcs; i++) {
        u32 h = hsh(g_funcs[i].addr);
        g_next[i] = g_head[h];
        g_head[h] = (int32_t)i;
    }
}

static u32 crc_ram(u32 a, u32 n) {
    u32 crc = ~0u;
    for (u32 i = 0; i < n; i++) {
        crc ^= rd8(a + i);
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

/* Is this module's code resident? (main/ITCM always are) */
int module_present(int m) {
    const char *n = g_module_names[m];
    if (n[0] != 'o') return 1;
    for (int k = 0; k < 8; k++) {
        u32 a = g_module_fp_addr[m][k];
        if (a && rd32(a) != g_module_fp_val[m][k]) return 0;
    }
    return 1;
}

/* is overlay N resident? (overlays share addresses: a class's vtable address means
 * that class only while its overlay is the one loaded there) */
int overlay_resident(int n) {
    char name[8]; snprintf(name, sizeof name, "ov%03d", n);
    for (int m = 0; m < (int)g_num_modules; m++)
        if (!strcmp(g_module_names[m], name)) return module_present(m);
    return 0;
}

/* the overlays resident now, as "ov000 ov009 ..." (scene detection, harness) */
int overlays_resident(char *buf, int n) {
    int len = 0; buf[0] = 0;
    for (int m = 0; m < (int)g_num_modules; m++) {
        if (g_module_names[m][0] != 'o' || !module_present(m)) continue;
        len += snprintf(buf + len, n > len ? (size_t)(n - len) : 0, "%s%s", len ? " " : "", g_module_names[m]);
    }
    return len;
}

const FuncEntry *dispatch_find(u32 addr) {
    addr &= ~1u;
    const FuncEntry *only = NULL;
    int n = 0, sigmatch = 0;
    const FuncEntry *best = NULL;
    for (int32_t i = g_head[hsh(addr)]; i >= 0; i = g_next[i]) {
        const FuncEntry *f = &g_funcs[i];
        if (f->addr != addr) continue;
        n++;
        only = f;
        if (rd32(addr) == f->sig[0] && rd32(addr + 4) == f->sig[1] && rd32(addr + 8) == f->sig[2] &&
            rd32(addr + 12) == f->sig[3]) {
            sigmatch++;
            best = f;
        }
    }
    if (n == 1 && !(rd32(addr) == only->sig[0] && rd32(addr + 4) == only->sig[1]) && !module_present(only->module)) {
        /* the only function known at this address belongs to an overlay that isn't loaded
         * (overlays share address ranges): whatever is in RAM runs on the interpreter */
        LOG(1, "dispatch %08x: the one candidate (%s) isn't resident\n", addr, g_module_names[only->module]);
        return NULL;
    }
    if (n <= 1) return only;
    if (g_log >= 2) LOG(2, "dispatch %08x: %d candidates, %d sig matches\n", addr, n, sigmatch);
    if (sigmatch == 1) return best;
    /* several candidates (identical code in different overlays): pick the one
     * whose whole overlay is resident */
    {
        const FuncEntry *res = NULL;
        int nres = 0;
        for (int32_t i = g_head[hsh(addr)]; i >= 0; i = g_next[i]) {
            const FuncEntry *f = &g_funcs[i];
            if (f->addr == addr && module_present(f->module)) { res = f; nres++; }
        }
        if (nres == 1) return res;
        if (nres > 1) LOG(1, "dispatch %08x: %d resident candidates\n", addr, nres);
    }
    /* tie (or nothing matches): full CRC */
    for (int32_t i = g_head[hsh(addr)]; i >= 0; i = g_next[i]) {
        const FuncEntry *f = &g_funcs[i];
        if (f->addr == addr && crc_ram(addr, f->size) == f->crc) return f;
    }
    if (best) return best;
    LOG(0, "dispatch %08x: %d candidates, none matches RAM (%08x %08x %08x %08x):\n", addr, n,
        rd32(addr), rd32(addr + 4), rd32(addr + 8), rd32(addr + 12));
    for (int32_t i = g_head[hsh(addr)]; i >= 0; i = g_next[i]) {
        const FuncEntry *f = &g_funcs[i];
        if (f->addr == addr) LOG(0, "   %s: %08x %08x %08x %08x\n", g_module_names[f->module], f->sig[0], f->sig[1], f->sig[2], f->sig[3]);
    }
    LOG(0, "dispatch %08x: no loaded overlay matches; the code in RAM runs on the interpreter\n", addr);
    return NULL;   /* the fallback (interp9.c) runs whatever is there, as the DS would */
    return NULL;
}

/* Return addresses of runtime-mediated calls currently on the host stack.
 * A guest jump to one of these unwinds back to that frame (the guest code
 * popped a return address that belongs to an outer function). */
#define CONT_MAX 4096
static u32 g_cont_main[CONT_MAX];
u32 *g_cont = g_cont_main;   /* swapped per guest thread (threads.c) */
int g_ncont;
u32 g_unwind;

static int on_cont_stack(u32 t) {
    for (int i = g_ncont - 1; i >= 0; i--)
        if (((g_cont[i] ^ t) & ~1u) == 0) return 1;
    return 0;
}

/* crash diagnostics: the most recent dispatched functions and the deepest nesting seen */
u32 g_recent[16]; unsigned g_recent_i; int g_ncont_max;
int dispatch_depth(void) { return g_ncont; }
static void run_fn(Cpu *c, const FuncEntry *f, u32 ret) {
    g_recent[g_recent_i++ & 15] = f->addr | (f->thumb ? 1 : 0);
    if (g_ncont > g_ncont_max) g_ncont_max = g_ncont;
    if (g_ncont < CONT_MAX) g_cont[g_ncont] = ret;
    g_ncont++;
    f->fn(c);
    g_ncont--;
    if (g_unwind && ((g_unwind ^ ret) & ~1u) == 0) g_unwind = 0;
}

/* the interpreter fallback (interp9.c) */
int interp_run(Cpu *c, u32 addr, u32 ret, const char *why);
int interp_forced(u32 addr);
const FuncEntry *dispatch_find_native(u32 addr) { return interp_forced(addr) ? NULL : dispatch_find(addr); }
void run_fn_entry(Cpu *c, const FuncEntry *f, u32 ret);

void run_fn_entry(Cpu *c, const FuncEntry *f, u32 ret) { run_fn(c, f, ret); }

void rt_call(Cpu *c, u32 addr) {
    const FuncEntry *f = dispatch_find_native(addr);
    if (!f) {
        if (interp_run(c, addr, c->r[14], "call to")) return;
        DIE("call to %08x: no recompiled function there (lr=%08x)\n", addr, c->r[14]);
    }
    LOG(3, "call %08x (%s)\n", addr, g_module_names[f->module]);
    run_fn(c, f, c->r[14]);
}

void rt_jump_ext(Cpu *c, u32 addr, u32 from) {
    const FuncEntry *f = dispatch_find_native(addr);
    if (!f) {
        if (on_cont_stack(addr)) { g_unwind = addr; return; }
        if (interp_run(c, addr, c->r[14], "jump to")) return;
        for (unsigned m = 0; m < g_num_modules; m++)
            if (g_module_names[m][0] == 'o' && module_present((int)m)) LOG(0, "  resident: %s\n", g_module_names[m]);
        DIE("jump to %08x from %08x: no recompiled function there\n", addr, from);
    }
    run_fn(c, f, c->r[14]);
}

void rt_continue_ext(Cpu *c, u32 addr, u32 ret, u32 from) {
    if (g_ncont < CONT_MAX) g_cont[g_ncont] = ret;
    g_ncont++;
    for (int guard = 0; guard < 1000000; guard++) {
        if (((addr ^ ret) & ~1u) == 0) { g_ncont--; return; }
        u32 lr = c->r[14];
        rt_jump_ext(c, addr, from);
        if (g_unwind) {
            if (((g_unwind ^ ret) & ~1u) == 0) g_unwind = 0;
            g_ncont--;
            return;
        }
        addr = lr;
    }
    DIE("rt_continue_ext did not converge (from %08x)\n", from);
}
