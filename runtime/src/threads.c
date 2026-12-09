/* Guest threads as host coroutines.
 *
 * The NitroSDK switches threads by saving a CPU context (OS_SaveContext) and
 * loading another (OS_LoadContext), or by rewriting the IRQ stack on
 * interrupt exit. Recompiled code keeps guest call frames on the host stack,
 * so every guest thread gets its own host stack; a context load becomes a
 * coroutine switch. Threads are keyed by the guest OSThread / OSContext address
 * (the context is the first member of OSThread).
 *
 * Switching uses GCC's __builtin_setjmp / __builtin_longjmp, which keep only the
 * frame pointer, stack pointer and resume address (the compiler spills every live
 * register to the stack around them), plus a few instructions that start a new
 * thread on its own stack. So everything a parked thread has is in its stack
 * memory, and the save states (state.c) capture the threads by copying stacks. On
 * Windows the TEB's stack range is switched along, as Windows fibers do.
 *
 * OSContext layout: +00 cpsr, +04 r0-r12, +38 sp, +3C lr, +40 pc+4, +44 sp_svc,
 * +48 coprocessor (divider/sqrt) state. */
#ifdef _WIN32
#include <windows.h>   /* before rt.h: arm.h defines a macro named R */
#endif
#include "rt.h"
int dbg_waitlog(void);
#include "game.h"
#include "threads.h"
#include "arena.h"

#if !defined(__x86_64__)
#error "threads.c: thread switching is written for x86-64"
#endif

/* OS_SaveContext's own translation (PH main 0200dd04, ST main 020270f8): the generator gives every
 * wrapped function a second name, <hook>_orig, so this doesn't depend on the game or revision. */
#define OS_SAVE_CONTEXT_ORIG hle_os_save_context_orig
void OS_SAVE_CONTEXT_ORIG(Cpu *c);
void cpu_load_cpsr(Cpu *c, u32 v);
extern u32 *g_cont;
extern int g_ncont;

static Fiber *g_mainf;            /* the game's main thread: arena slot 0 */
static Fiber *g_cur;
static Fiber *g_all[256];
static int g_nall;
static u32 g_switches;

int thread_current_id(void) { return g_cur ? g_cur->id : -1; }
Fiber *threads_current(void) { return g_cur; }
int threads_all(Fiber **out, int max) {
    int n = 0;
    if (n < max && g_mainf) out[n++] = g_mainf;
    for (int i = 0; i < g_nall && n < max; i++) out[n++] = g_all[i];
    return n;
}
static Fiber *find(u32 key) {
    if (g_mainf->key == key) return g_mainf;
    for (int i = 0; i < g_nall; i++) if (g_all[i]->key == key) return g_all[i];
    return NULL;
}

static void load_ctx(Cpu *c, u32 ctx) {
    cpu_load_cpsr(c, rd32(ctx));
    for (int i = 0; i < 13; i++) c->r[i] = rd32(ctx + 4 + i * 4);
    c->r[13] = rd32(ctx + 0x38);
    c->r[14] = rd32(ctx + 0x3C);
    c->bank_r13[3] = rd32(ctx + 0x44);
}

/* ---- the switch itself ---- */
void run_on_stack(u8 *top, void (*fn)(void)) {
    /* 32 bytes of shadow space for the Windows calling convention; the call leaves the
     * stack 16-byte aligned plus the return address, as both conventions want */
    __asm__ volatile("mov %0, %%rsp\n\t"
                     "sub $32, %%rsp\n\t"
                     "xor %%ebp, %%ebp\n\t"
                     "call *%1\n\t"
                     "ud2\n\t" :: "r"((uintptr_t)top & ~(uintptr_t)15), "r"(fn) : "memory");
    __builtin_unreachable();
}
void jump_to(void **jb) { __builtin_longjmp(jb, 1); }

#ifdef _WIN32
void tib_leave(Fiber *f) {
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    f->tib_base = tib->StackBase; f->tib_limit = tib->StackLimit;
}
void tib_enter(Fiber *f) {
    if (!f->tib_base) { f->tib_base = f->top; f->tib_limit = f->stack; }
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    tib->StackBase = f->tib_base; tib->StackLimit = f->tib_limit;
}
#else
void tib_leave(Fiber *f) { (void)f; }
void tib_enter(Fiber *f) { (void)f; }
#endif

static void __attribute__((noreturn)) fiber_entry(void);

u32 gx_read(u32 a, int n);
static void __attribute__((noinline)) switch_to(Fiber *t) {
    {
      if (dbg_waitlog()) { extern u32 g_recent[16]; extern unsigned g_recent_i;
          LOG(0, "f%llu line %u: switch %d -> %d (key %08x pc %08x) recent", (unsigned long long)g_frames, g_vcount, g_cur->id, t->id, t->key, t->start_pc);
          for (int k = 1; k <= 12; k++) LOG(0, " %08x", g_recent[(g_recent_i - k) & 15]);
          LOG(0, " | FC %x last %x m100 %x vtx %x", rd32(0x027ffc3c), rd32(0x027e0710), rd8(0x027e0718), gx_read(0x04000604, 4));
          LOG(0, " cont");
          for (int k = 0; k < g_ncont && k < 16; k++) LOG(0, " %08x", g_cont[k]);
          LOG(0, "\n"); } }
    Fiber *cur = g_cur;
    if (t == cur) return;
    cur->ncont = g_ncont;
    g_switches++;
    LOG(2, "thread switch %d -> %d (ctx %08x)\n", cur->id, t->id, t->key);
    if (__builtin_setjmp(cur->jb) == 0) {
        u8 *sp; __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
        cur->sp = sp;
        tib_leave(cur);
        g_cur = t;
        g_cont = t->cont;
        g_ncont = t->ncont;
        tib_enter(t);
        if (!t->started) { t->started = 1; run_on_stack(t->top, fiber_entry); }
        jump_to(t->jb);
    }
    /* resumed: whoever switched back already loaded our registers */
}

static void fiber_entry(void) {
    Fiber *f = g_cur;
    Cpu *c = g_cpu9;
    LOG(1, "thread %d starts at %08x (ctx %08x)\n", f->id, f->start_pc, f->key);
    c->r[14] = f->start_lr;
    rt_call(c, f->start_pc);
    /* the thread function returned into its LR (normally OS_ExitThread) */
    u32 lr = f->start_lr;
    c->r[14] = 0xFFFFFFF4u;
    rt_call(c, lr);
    DIE("thread %d (ctx %08x) ran off the end\n", f->id, f->key);
}

static Fiber *new_fiber(u32 key, u32 pc, u32 lr) {
    if (g_nall >= 256) DIE("too many guest threads\n");
    /* the lowest arena slot no thread has (a state loaded since may have left some) */
    Fiber *f = NULL;
    for (int k = 1; k < ARENA_SLOTS && !f; k++) {
        Fiber *c = arena_slot(k); int used = c == g_mainf;
        for (int i = 0; i < g_nall && !used; i++) used = g_all[i] == c;
        if (!used) f = c;
    }
    if (!f) DIE("too many guest threads\n");
    int k = arena_slot_of(f);
    memset(f, 0, sizeof *f);
    f->stack = arena_slot_stack(k);
    f->top = (u8 *)(((uintptr_t)(f->stack + FIBER_STACK)) & ~(uintptr_t)63);
    f->id = g_nall + 1;
    f->key = key;
    f->start_pc = pc;
    f->start_lr = lr;
    g_all[g_nall++] = f;
    return f;
}

void thread_switch_to_ctx(Cpu *c, u32 ctx) {
    Fiber *t = find(ctx);
    load_ctx(c, ctx);
    if (t == g_cur) { LOG(1, "thread loads its own context %08x\n", ctx); return; }
    if (!t) t = new_fiber(ctx, rd32(ctx + 0x40) - 4, rd32(ctx + 0x3C));
    switch_to(t);
}

/* Called at IRQ entry: remember which thread was running. */
void thread_note_current(void) {
    if (!g_cur->key && GAME_THREAD_INFO) {
        u32 info = rd32(GAME_THREAD_INFO);
        if (info) g_cur->key = rd32(info + 4);
    }
}

/* The SDK's IRQ exit code switched threads: CPU registers now hold the new
 * thread's state and `pc` is where it resumes. */
void thread_irq_switch(Cpu *c, u32 pc) {
    u32 info = rd32(GAME_THREAD_INFO);
    u32 ctx = info ? rd32(info + 4) : 0;
    Fiber *t = find(ctx);
    if (t == g_cur) return;
    if (!t) t = new_fiber(ctx, pc, c->r[14]);
    switch_to(t);
}

/* ---------------------------------------------------------- HLE hooks */
void hle_os_save_context(Cpu *c) {
    u32 ctx = c->r[0];
    OS_SAVE_CONTEXT_ORIG(c);
    g_cur->key = ctx;
}

void hle_os_load_context(Cpu *c) {
    u32 ctx = c->r[0];
    /* restore the divider/sqrt unit state like the original does */
    u32 lr = c->r[14];
    c->r[0] = ctx + 0x48;
    c->r[14] = 0xFFFFFFF8u;
    rt_call(c, rd32(GAME_CP_RESTORE_LIT));
    c->r[14] = lr;
    thread_switch_to_ctx(c, ctx);
}

/* A thread the game creates on the record of one that has ended. A thread that ends (its function returns
 * into OS_ExitThread, or another thread destroys it) is never switched to again, so its coroutine stays
 * parked where it last switched away, inside the exit. Threads are found by their record's address, so
 * when the game makes a new thread on the same record (Spirit Tracks does on Save and Quit and on loading
 * a file: a worker thread made, run to its end and made again) the old coroutine was resumed in the old
 * thread's exit path instead of the new thread starting: a jump to 0 and a call into the heap, a crash or
 * a hang. Now the old coroutine is let go when the record is reused, and the new thread starts fresh at
 * its own entry the first time it is switched to. (Wraps OS_CreateThread: ST main 02026ba4.) */
void hle_os_create_thread_orig(Cpu *c);
void hle_os_create_thread(Cpu *c) {
    u32 th = c->r[0];
    for (int i = 0; i < g_nall; i++) {
        Fiber *f = g_all[i];
        if (f->key != th || f == g_cur) continue;
        LOG(0, "thread %d (ctx %08x) made again: the old one is let go\n", f->id, th);
        memmove(&g_all[i], &g_all[i + 1], sizeof g_all[0] * (size_t)(g_nall - i - 1));
        g_nall--;
        break;
    }
    hle_os_create_thread_orig(c);
}

u32 thread_switch_count(void) { return g_switches; }

/* the game's main thread starts on arena slot 0's stack (so a state's copy of it is
 * at the same address in every run); fn never returns */
void threads_boot(void (*fn)(void)) {
    g_mainf = arena_slot(0);
    memset(g_mainf, 0, sizeof *g_mainf);
    g_mainf->stack = arena_slot_stack(0);
    g_mainf->top = (u8 *)(((uintptr_t)(g_mainf->stack + FIBER_STACK)) & ~(uintptr_t)63);
    g_mainf->started = 1;
    g_cur = g_mainf;
    g_cont = g_mainf->cont; g_ncont = 0;
    tib_enter(g_mainf);
    run_on_stack(g_mainf->top, fn);
}
