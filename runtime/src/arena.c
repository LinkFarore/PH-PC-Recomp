/* The arena: memory at the same address in every run, for what the save states copy
 * that isn't a global of the program: guest main RAM and the guest threads (their
 * records and host stacks). With the program itself loaded at a fixed address too
 * (no ASLR for the executable), a state written to disk in one run means the same
 * thing in the next, so states can be kept in files.
 *
 *   ARENA_BASE + 0               main RAM (4 MiB)
 *   ARENA_BASE + 4 MiB + k*SLOT  thread slot k: its Fiber record, then its stack
 *
 * If the address range is taken, the arena falls back to ordinary allocations and
 * states only last for the run (arena_fixed() says which). */
#ifdef _WIN32
#include <windows.h>   /* before rt.h: arm.h defines a macro named R */
#else
#include <sys/mman.h>
#endif
#include "rt.h"
#include "threads.h"
#include "arena.h"

#define ARENA_BASE ((uintptr_t)0x5F0000000ull)
#define SLOT_HEAD  0x10000u                       /* the Fiber record (64 KiB, page aligned) */
#define SLOT_SIZE  (SLOT_HEAD + FIBER_STACK)
#define ARENA_SIZE ((size_t)MAIN_SIZE + (size_t)ARENA_SLOTS * SLOT_SIZE)

static u8 *g_base;
static int g_fixed = -1;
static u8 g_committed[ARENA_SLOTS];

static void init(void) {
    if (g_fixed >= 0) return;
    g_fixed = 0;
    if (!getenv("PH_NOARENA")) {
#ifdef _WIN32
        void *p = VirtualAlloc((void *)ARENA_BASE, ARENA_SIZE, MEM_RESERVE, PAGE_READWRITE);
        if (p == (void *)ARENA_BASE) { g_base = p; g_fixed = 1; }
        else if (p) VirtualFree(p, 0, MEM_RELEASE);
#else
        void *p = mmap((void *)ARENA_BASE, ARENA_SIZE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == (void *)ARENA_BASE) { g_base = p; g_fixed = 1; }
        else if (p != MAP_FAILED) munmap(p, ARENA_SIZE);
#endif
    }
    if (!g_fixed) LOG(0, "arena: the fixed address range is taken; save states last only for this run\n");
}
static void commit(u8 *p, size_t n) {
#ifdef _WIN32
    if (g_fixed && !VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE)) DIE("out of memory (arena commit)\n");
#else
    (void)p; (void)n;
#endif
}

int arena_fixed(void) { init(); return g_fixed; }
uintptr_t arena_lo(void) { init(); return g_fixed ? ARENA_BASE : 0; }
uintptr_t arena_hi(void) { init(); return g_fixed ? ARENA_BASE + ARENA_SIZE : 0; }

u8 *arena_main_ram(void) {
    init();
    if (!g_fixed) { u8 *m = calloc(1, MAIN_SIZE); if (!m) DIE("out of memory\n"); return m; }
    commit(g_base, MAIN_SIZE);
    return g_base;
}

static Fiber *g_loose[ARENA_SLOTS];   /* without the fixed range: allocated as needed */
/* thread slot k (0: the game's main thread): its record and stack, committed */
Fiber *arena_slot(int k) {
    init();
    if (k < 0 || k >= ARENA_SLOTS) return NULL;
    if (!g_fixed) {
        if (!g_loose[k]) {
            g_loose[k] = calloc(1, sizeof(Fiber));
            if (!g_loose[k] || !(g_loose[k]->stack = malloc(FIBER_STACK))) DIE("out of memory for a thread\n");
        }
        return g_loose[k];
    }
    u8 *s = g_base + MAIN_SIZE + (size_t)k * SLOT_SIZE;
    if (!g_committed[k]) { commit(s, SLOT_SIZE); g_committed[k] = 1; }
    return (Fiber *)s;
}
u8 *arena_slot_stack(int k) {
    Fiber *f = arena_slot(k);
    if (!f) return NULL;
    return g_fixed ? (u8 *)f + SLOT_HEAD : f->stack;
}
/* which slot a record is (-1: none) */
int arena_slot_of(const Fiber *f) {
    for (int k = 0; k < ARENA_SLOTS; k++) {
        if (g_fixed ? (const u8 *)f == g_base + MAIN_SIZE + (size_t)k * SLOT_SIZE : f == g_loose[k]) return k;
    }
    return -1;
}
