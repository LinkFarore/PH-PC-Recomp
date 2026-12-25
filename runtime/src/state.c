/* Save states: ten slots, kept in memory and in files (states/slot-N.phst next to the
 * save), plus the moment the game was closed (states/resume.phst).
 *
 * The whole machine is the runtime's own memory: guest RAM, VRAM, I/O, the ARM9's
 * registers, the GPU's command lists, the sound chip, every guest thread's host
 * stack, and the ARM7's registers (armcore.c). The build links the game and the
 * runtime between two markers (snap_begin.c / snap_end.c), so a state is a copy of
 * that memory, of main RAM, of each thread's record and stack (arena.c), and of the
 * ARM7's registers. Loading copies it all back from a spare stack and resumes the
 * thread that saved, right where it saved (a long jump into the copied stack).
 *
 * Across runs: the program is linked at a fixed address (no ASLR for the executable)
 * and main RAM and the threads live in the arena (a fixed address range), so every
 * host address in a state means the same thing in the next run of the same build.
 * The few host pointers in the copied memory that don't (the ROM,
 * the dialogue rules ...) are registered with state_keep() and keep this run's value.
 *
 * Across builds: the build line names the addresses and sizes that must match (where the copied memory is, how
 * big, where the code up to this file ends). runtime/link_order.mk puts everything a later build is likely to
 * change after this file and outside the copied memory (the button layer, the window, the menu), so most new
 * builds keep that line, and a state from an earlier build loads. A state whose threads' stacks hold a return
 * address into that movable code (saved in the middle of something the button layer started, or from the
 * harness) is marked for its own build only. The button layer's own memory isn't in a state: it is told
 * (assist_state_loaded) and starts over.
 *
 * What a state never changes: the cartridge save (your save file), the window, the
 * settings, the harness link and the worker threads (all outside the markers).
 * Scratch buffers every frame redraws completely are skipped. */
#ifdef _WIN32
#include <windows.h>   /* before rt.h: arm.h defines a macro named R */
#include <direct.h>
#else
#include <sys/stat.h>
#endif
#include <time.h>
#include "rt.h"
#include "threads.h"
#include "arena.h"

extern char snap_data_begin[], snap_data_end[], snap_bss_begin[], snap_bss_end[];
extern u8 g_save[]; extern int g_save_dirty;
#define SAVE_SIZE 0x100000   /* (the largest flash: ipc_card.c SAVE_MAX) */
int card_busy(void);
const char *save_dir(void);
void *arm7_state_save(void *ctx);
void arm7_state_load(void *ctx);
size_t arm7_state_bytes(void *ctx, void **data);
int gpu_scratch_regions(void **ptr, size_t *size, int max);
void single_toast(const char *msg);
void single_thumbnail(u32 *out, int tw, int th);

#define NSLOTS 10
#define RESUME NSLOTS                /* the slot after the ten: where the game was closed */
#define MAXF ARENA_SLOTS
#define STACK_MARGIN 512             /* below the saved stack pointer: the red zone and then some */
#define FILE_VERSION 3   /* 3: the movable code's end (strict) and "good for later builds" in the header */
#define THUMB_W 192
#define THUMB_H 108

typedef struct { Fiber *f; Fiber copy; u8 *lo; size_t n, cap; u8 *bytes; } FSnap;
typedef struct {
    int used; u64 frame; s64 when;
    void *jb[5];
    u8 *mem;                       /* the marked memory, minus the scratch */
    u8 *ram;
    FSnap fs[MAXF]; int nfs;
    void *a7;
    int checked_disk;              /* the file was looked for */
    int portable;                  /* good for later builds too (no stack points into the movable code) */
    char strict[32];               /* the build it was made by, beyond the build line: the movable code's end */
    u32 thumb[THUMB_W * THUMB_H];  /* the picture when it was saved */
} Slot;
static Slot *g_slot[NSLOTS + 2];   /* (+ slot 12: a clip's start, clips.c; it moves the file to and from clips/) */

/* ---- what stays as it is in this run ---- */
static struct { void *p; size_t n; } g_keep[32];
static int g_nkeep;
static u8 g_keep_buf[4096];
void state_keep(void *p, size_t n) {
    if (g_nkeep < 32 && n <= 256) { g_keep[g_nkeep].p = p; g_keep[g_nkeep].n = n; g_nkeep++; }
}

/* ---- the copied memory as pieces (scratch regions cut out) ---- */
typedef struct { u8 *p; size_t n; } Piece;
static Piece g_piece[128]; static int g_npiece; static size_t g_total;
static int g_ok = -1;           /* -1 unchecked, 0 unusable, 1 ok */
static const char *g_why = "";
static char g_build[96];
static char g_strict[32];   /* this build's movable code's end (ui_end.c) */
void state_movable_text_begin(void), state_movable_text_end(void);
static int movable(u64 w) { return w >= (u64)(uintptr_t)&state_movable_text_begin && w <= (u64)(uintptr_t)&state_movable_text_end + 64; }

static int cmp_region(const void *a, const void *b) {
    const Piece *x = a, *y = b; return x->p < y->p ? -1 : x->p > y->p;
}
static void add_range(u8 *lo, u8 *hi, Piece *cut, int ncut) {
    u8 *p = lo;
    for (int i = 0; i < ncut && g_npiece < 120; i++) {
        u8 *a = cut[i].p, *b = cut[i].p + cut[i].n;
        if (b <= p || a >= hi) continue;
        if (a > p) g_piece[g_npiece++] = (Piece){p, (size_t)(a - p)};
        if (b > p) p = b;
    }
    if (p < hi) g_piece[g_npiece++] = (Piece){p, (size_t)(hi - p)};
}
static int in_ranges(const void *v) {
    uintptr_t p = (uintptr_t)v;
    return (p >= (uintptr_t)snap_data_begin && p < (uintptr_t)snap_data_end) || (p >= (uintptr_t)snap_bss_begin && p < (uintptr_t)snap_bss_end);
}
static int capture(Slot *s);
static int check(void) {
    if (g_ok >= 0) return g_ok;
    g_ok = 0;
    if (!((uintptr_t)snap_data_begin < (uintptr_t)snap_data_end && (uintptr_t)snap_bss_begin < (uintptr_t)snap_bss_end)) { g_why = "the program was linked in an order states can't use"; return 0; }
    /* things that must be inside: if the linker moved them, states can't work */
    if (!in_ranges(g_save) || !in_ranges(&g_frames) || !in_ranges(&g_cpu9) || !in_ranges(&g_main)) {
        g_why = "the program was linked in an order states can't use"; return 0;
    }
    Piece cut[64]; void *pp[64]; size_t ns[64];
    int nc = gpu_scratch_regions(pp, ns, 64);
    for (int i = 0; i < nc; i++) cut[i] = (Piece){pp[i], ns[i]};
    qsort(cut, (size_t)nc, sizeof cut[0], cmp_region);
    g_npiece = 0;
    add_range((u8 *)snap_data_begin, (u8 *)snap_data_end, cut, nc);
    add_range((u8 *)snap_bss_begin, (u8 *)snap_bss_end, cut, nc);
    g_total = 0;
    for (int i = 0; i < g_npiece; i++) g_total += g_piece[i].n;
    /* a file is only good for the build that wrote it: where things are, and how big */
    snprintf(g_build, sizeof g_build, "%llx %llx %llx %llx %zx %zx %llx", (unsigned long long)(uintptr_t)snap_data_begin,
             (unsigned long long)(uintptr_t)snap_bss_end, (unsigned long long)(uintptr_t)&rt_call, (unsigned long long)(uintptr_t)&capture,
             g_total, sizeof(Fiber), (unsigned long long)arena_lo());
#ifndef _WIN32
    {   /* (Linux: the core's merged constants, strings and floats, sit in one block that the button layer's own once
         * joined (link_order.mk), so where they are is part of the line: a state from a build whose constants sit
         * elsewhere is refused with the message, not loaded into a crash. Windows has no such block.) */
        extern const u8 g_a7code[];
        size_t L = strlen(g_build);
        snprintf(g_build + L, sizeof g_build - L, " %llx %llx", (unsigned long long)(uintptr_t)g_a7code, (unsigned long long)(uintptr_t)"PHST constants");
    }
#endif
    snprintf(g_strict, sizeof g_strict, "%llx", (unsigned long long)(uintptr_t)&state_movable_text_end);
    LOG(1, "states: %d pieces, %.1f MiB of runtime memory per state; build %s (%s)\n", g_npiece, g_total / 1048576.0, g_build, g_strict);
    g_ok = 1;
    return 1;
}

static int grow(u8 **p, size_t *cap, size_t n) {
    if (*cap >= n) return 1;
    u8 *q = realloc(*p, n); if (!q) return 0;
    *p = q; *cap = n; return 1;
}
static int g_from_frame;   /* state_save was called by state_service (the frame loop), not the harness */
static Slot *slot_mem(int k) {
    if (!g_slot[k]) g_slot[k] = calloc(1, sizeof(Slot));
    return g_slot[k];
}

/* Takes the state. Returns 0 when saved, 1 when a load has just resumed here. */
static int __attribute__((noinline)) capture(Slot *s) {
    if (__builtin_setjmp(s->jb)) return 1;
    u8 *sp; __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    Fiber *cur = threads_current();
    Fiber *all[MAXF]; int n = threads_all(all, MAXF);
    s->nfs = 0;
    static size_t live[MAXF];   /* where each copy's live part starts (below it: the margin, old garbage) */
    for (int i = 0; i < n; i++) {
        Fiber *f = all[i];
        live[s->nfs] = 0;
        FSnap *x = &s->fs[s->nfs++];
        x->f = f;
        memcpy(&x->copy, f, sizeof *f);
        x->n = 0;
        if (!f->started || !f->top) continue;
        u8 *lo = (f == cur ? sp : f->sp) - STACK_MARGIN;
        if (f->stack && lo < f->stack) lo = f->stack;
        if (lo >= f->top) continue;
        x->lo = lo; x->n = (size_t)(f->top - lo);
        { u8 *spf = f == cur ? sp : f->sp; live[s->nfs - 1] = spf > lo ? (size_t)(spf - lo) : 0; }
        if (!grow(&x->bytes, &x->cap, x->n)) { s->used = 0; return -1; }
        memcpy(x->bytes, lo, x->n);
    }
    /* good for later builds only if no stack holds a return address into the code a later build may move. The
     * thread saving now got here from the frame loop (main.c, the core) when the player asked; from the harness
     * (control.c, movable) it is this build's only. The others are parked where the game waits; a word of the
     * movable code anywhere in their live stacks (a hook of the button layer still running, or stale) makes it
     * this build's only too. */
    s->portable = g_from_frame;
    for (int i = 0; i < s->nfs && s->portable; i++) {
        if (s->fs[i].f == cur) continue;
        const u8 *b = s->fs[i].bytes; size_t n = s->fs[i].n;
        for (size_t k = live[i] & ~(size_t)7; k + 8 <= n; k += 8) { u64 w; memcpy(&w, b + k, 8); if (movable(w)) { s->portable = 0; break; } }
    }
    snprintf(s->strict, sizeof s->strict, "%s", g_strict);
    {   /* debug (PH_MOVSCAN=1): words in the copied memory pointing at the movable code or memory: what a later
         * build would leave pointing at the wrong place */
        static int on = -1; if (on < 0) on = getenv("PH_MOVSCAN") != NULL;
        extern char ui_data_end[], ui_bss_end[];
        if (on) for (int i = 0; i < g_npiece; i++) for (size_t k = 0; k + 8 <= g_piece[i].n; k += 8) {
            u64 w; memcpy(&w, g_piece[i].p + k, 8);
            int d = (w >= (u64)(uintptr_t)snap_data_end && w < (u64)(uintptr_t)ui_data_end) || (w >= (u64)(uintptr_t)snap_bss_end && w < (u64)(uintptr_t)ui_bss_end);
            if (movable(w) || d) LOG(0, "movscan %p = %llx (%s)\n", (void *)(g_piece[i].p + k), (unsigned long long)w, d ? "data" : "code");
        }
        if (on) for (int i = 0; i < s->nfs; i++) for (size_t k = live[i] & ~(size_t)7; k + 8 <= s->fs[i].n; k += 8) {
            u64 w; memcpy(&w, s->fs[i].bytes + k, 8);
            if (movable(w)) LOG(0, "movscan stack %d +%zx = %llx\n", i, k, (unsigned long long)w);
        }
    }
    if (!s->mem) s->mem = malloc(g_total);
    if (!s->ram) s->ram = malloc(MAIN_SIZE);
    if (!s->mem || !s->ram) { s->used = 0; return -1; }
    u8 *o = s->mem;
    for (int i = 0; i < g_npiece; i++) { memcpy(o, g_piece[i].p, g_piece[i].n); o += g_piece[i].n; }
    memcpy(s->ram, g_main, MAIN_SIZE);
    s->a7 = arm7_state_save(s->a7);
    s->used = 1; s->frame = g_frames; s->when = (s64)time(NULL);
    return 0;
}

static Slot *g_loading;
static u8 *g_loader_stack;
static u8 *g_keep_save;
static void __attribute__((noreturn)) loader(void) {
    Slot *s = g_loading;
    /* the cartridge, and this run's host pointers, stay as they are now */
    memcpy(g_keep_save, g_save, SAVE_SIZE);
    int dirty = g_save_dirty;
    size_t ko = 0;
    for (int i = 0; i < g_nkeep; i++) { memcpy(g_keep_buf + ko, g_keep[i].p, g_keep[i].n); ko += g_keep[i].n; }
    const u8 *o = s->mem;
    for (int i = 0; i < g_npiece; i++) { memcpy(g_piece[i].p, o, g_piece[i].n); o += g_piece[i].n; }
    memcpy(g_main, s->ram, MAIN_SIZE);
    for (int i = 0; i < s->nfs; i++) {
        FSnap *x = &s->fs[i];
        arena_slot(arena_slot_of(x->f));   /* (committed on Windows) */
        memcpy(x->f, &x->copy, sizeof *x->f);
        if (x->n) memcpy(x->lo, x->bytes, x->n);
    }
    memcpy(g_save, g_keep_save, SAVE_SIZE);
    g_save_dirty = dirty;
    ko = 0;
    for (int i = 0; i < g_nkeep; i++) { memcpy(g_keep[i].p, g_keep_buf + ko, g_keep[i].n); ko += g_keep[i].n; }
    arm7_state_load(s->a7);
    tib_enter(threads_current());
    __builtin_longjmp(s->jb, 1);
}

/* ---- files: states/slot-N.phst, states/resume.phst ---- */
int save_profile(void);
static const char *states_dir(void) {   /* "states", or "states-2" / "states-3" for the other save profiles */
    static char d[16];
    if (save_profile() > 1) snprintf(d, sizeof d, "states-%d", save_profile()); else snprintf(d, sizeof d, "states");
    return d;
}
static void file_path(int k, char *out, size_t n) {
    if (k == RESUME) snprintf(out, n, "%s%s/resume.phst", save_dir(), states_dir());
    else snprintf(out, n, "%s%s/slot-%d.phst", save_dir(), states_dir(), k + 1);
}
static int disk_ok(void) { extern int g_control; return check() && arena_fixed() && !getenv("PH_NOSTATEFILES") && (!g_control || getenv("PH_STATEFILES")); }

/* zero runs: (u32 zeros, u32 literal bytes, the literal bytes)... */
static int put_rle(FILE *f, const u8 *p, size_t n) {
    size_t i = 0;
    while (i < n) {
        size_t z = i; while (z < n && !p[z]) z++;
        size_t l = z; size_t zr = 0;
        while (l < n) {   /* literal up to the next run of 32+ zeros */
            if (!p[l]) { size_t e = l; while (e < n && !p[e]) e++; if (e - l >= 32 || e == n) break; l = e; }
            else l++;
        }
        (void)zr;
        u32 h[2] = {(u32)(z - i), (u32)(l - z)};
        if (fwrite(h, 8, 1, f) != 1 || (h[1] && fwrite(p + z, 1, h[1], f) != h[1])) return 0;
        i = l;
    }
    return 1;
}
static int get_rle(FILE *f, u8 *p, size_t n) {
    size_t i = 0;
    while (i < n) {
        u32 h[2];
        if (fread(h, 8, 1, f) != 1 || h[0] > n - i || h[1] > n - i - h[0]) return 0;
        memset(p + i, 0, h[0]); i += h[0];
        if (h[1] && fread(p + i, 1, h[1], f) != h[1]) return 0;
        i += h[1];
    }
    return 1;
}
typedef struct { char magic[4]; u32 version; char build[96]; u64 frame; s64 when; u64 total; u32 nfs, a7n; u64 jb[5]; char strict[32]; u32 portable, pad; } Head;

static void make_dirs(void) {
    char d[1100]; snprintf(d, sizeof d, "%s%s", save_dir(), states_dir());
#ifdef _WIN32
    _mkdir(d);
#else
    mkdir(d, 0755);
#endif
}
static int write_file(int k) {
    Slot *s = g_slot[k];
    if (!s || !s->used || !disk_ok()) return 0;
    make_dirs();
    char path[1200], tmp[1210]; file_path(k, path, sizeof path); snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    Head h; memset(&h, 0, sizeof h);
    memcpy(h.magic, "PHST", 4); h.version = FILE_VERSION; snprintf(h.build, sizeof h.build, "%s", g_build);
    h.frame = s->frame; h.when = s->when; h.total = g_total; h.nfs = (u32)s->nfs;
    snprintf(h.strict, sizeof h.strict, "%s", s->strict); h.portable = (u32)s->portable;
    void *a7d = NULL; size_t a7n = arm7_state_bytes(s->a7, &a7d); h.a7n = (u32)a7n;
    for (int i = 0; i < 5; i++) h.jb[i] = (u64)(uintptr_t)s->jb[i];
    int ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(s->thumb, sizeof s->thumb, 1, f) == 1 &&
             put_rle(f, s->mem, g_total) && put_rle(f, s->ram, MAIN_SIZE);
    for (int i = 0; ok && i < s->nfs; i++) {
        FSnap *x = &s->fs[i];
        u64 w[3] = {(u64)(uintptr_t)x->f, (u64)(uintptr_t)x->lo, (u64)x->n};
        ok = fwrite(w, sizeof w, 1, f) == 1 && fwrite(&x->copy, sizeof x->copy, 1, f) == 1 && (!x->n || put_rle(f, x->bytes, x->n));
    }
    if (ok && a7n) ok = fwrite(a7d, 1, a7n, f) == a7n;
    if (fclose(f) != 0) ok = 0;
    if (ok) { remove(path); ok = rename(tmp, path) == 0; }
    if (!ok) { remove(tmp); LOG(0, "states: couldn't write %s\n", path); }
    return ok;
}
/* reads slot k's file into memory; 0 none, -1 another build, -2 broken */
static int read_file(int k) {
    if (!disk_ok()) return 0;
    char path[1200]; file_path(k, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    Head h;
    int r = -2;
    if (fread(&h, sizeof h, 1, f) != 1 || memcmp(h.magic, "PHST", 4)) goto out;
    if (h.version != FILE_VERSION || strncmp(h.build, g_build, sizeof h.build) || h.total != g_total || h.nfs > MAXF) { r = -1; goto out; }
    h.strict[sizeof h.strict - 1] = 0;
    if (!h.portable && strcmp(h.strict, g_strict)) { r = -1; goto out; }   /* (made mid-way through the movable code: that build only) */
    Slot *s = slot_mem(k);
    if (!s) goto out;
    if (!s->mem) s->mem = malloc(g_total);
    if (!s->ram) s->ram = malloc(MAIN_SIZE);
    if (!s->mem || !s->ram || fread(s->thumb, sizeof s->thumb, 1, f) != 1 ||
        !get_rle(f, s->mem, g_total) || !get_rle(f, s->ram, MAIN_SIZE)) { s->used = 0; goto out; }
    s->nfs = 0;
    for (u32 i = 0; i < h.nfs; i++) {
        FSnap *x = &s->fs[s->nfs];
        u64 w[3];
        if (fread(w, sizeof w, 1, f) != 1 || fread(&x->copy, sizeof x->copy, 1, f) != 1) { s->used = 0; goto out; }
        x->f = (Fiber *)(uintptr_t)w[0]; x->lo = (u8 *)(uintptr_t)w[1]; x->n = (size_t)w[2];
        int slot = arena_slot_of(x->f);
        u8 *st = slot >= 0 ? arena_slot_stack(slot) : NULL;
        if (slot < 0 || (x->n && (x->lo < st || x->lo + x->n > st + FIBER_STACK))) { s->used = 0; goto out; }
        if (x->n && (!grow(&x->bytes, &x->cap, x->n) || !get_rle(f, x->bytes, x->n))) { s->used = 0; goto out; }
        s->nfs++;
    }
    if (h.a7n) {
        s->a7 = arm7_state_save(s->a7);   /* a context of the right size */
        void *d = NULL; size_t n = arm7_state_bytes(s->a7, &d);
        if (n != h.a7n || fread(d, 1, n, f) != n) { s->used = 0; goto out; }
    }
    for (int i = 0; i < 5; i++) s->jb[i] = (void *)(uintptr_t)h.jb[i];
    s->frame = h.frame; s->when = h.when; s->used = 1;
    s->portable = (int)h.portable; snprintf(s->strict, sizeof s->strict, "%s", h.strict);
    r = 1;
out:
    fclose(f);
    if (r == -2) LOG(0, "states: %s is damaged\n", path);
    return r;
}
static Slot *slot_ready(int k) {   /* in memory, or read from its file */
    Slot *s = g_slot[k];
    if (s && s->used) return s;
    if (s && s->checked_disk) return NULL;
    int r = read_file(k);
    if ((s = slot_mem(k))) s->checked_disk = 1;
    return r == 1 ? g_slot[k] : NULL;
}

/* ---- the operations ---- */
static int g_slot_sel;            /* 0-based, the frontend's chosen slot */
static int g_req_op, g_req_slot;  /* a request from the frontend, run at the next frame */
static int g_after_load_reply;    /* the harness asked for the load */
static int g_last_loaded = -1;
static u64 g_since;               /* the frame the run started or a state was loaded */

int state_slot(void) { return g_slot_sel; }
void state_set_slot(int k) { g_slot_sel = (k % NSLOTS + NSLOTS) % NSLOTS; }
int state_count(void) { return NSLOTS; }
/* "Sun 12:41" (another day) / "12:41, 3 min ago", or "" for an empty slot */
int state_info(int k, char *buf, int n) {
    Slot *s = (k >= 0 && k <= RESUME) ? slot_ready(k) : NULL;
    if (!s) { if (n) buf[0] = 0; return 0; }
    time_t w = (time_t)s->when; struct tm tm = *localtime(&w);
    long ago = (long)(time(NULL) - w);
    static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    if (ago < 60) snprintf(buf, (size_t)n, "%02d:%02d, just now", tm.tm_hour, tm.tm_min);
    else if (ago < 3600) snprintf(buf, (size_t)n, "%02d:%02d, %ld min ago", tm.tm_hour, tm.tm_min, ago / 60);
    else if (ago < 20 * 3600) snprintf(buf, (size_t)n, "%02d:%02d today", tm.tm_hour, tm.tm_min);
    else snprintf(buf, (size_t)n, "%s %d/%d %02d:%02d", days[tm.tm_wday], tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    return 1;
}
/* the slot's picture (THUMB_W x THUMB_H), or NULL */
const u32 *state_thumbnail(int k, int *w, int *h) {
    Slot *s = (k >= 0 && k <= RESUME) ? slot_ready(k) : NULL;
    *w = THUMB_W; *h = THUMB_H;
    return s ? s->thumb : NULL;
}
int state_resume_available(void) { return slot_ready(RESUME) != NULL; }
const char *state_unavailable(void) { check(); return g_ok ? NULL : g_why; }

/* 0 saved, 1 resumed by a load, -1 error (message in *err) */
int state_save(int k, const char **err) {
    *err = "";
    if (!check()) { *err = g_why; return -1; }
    if (k < 0 || k > RESUME + 1) { *err = "no such slot"; return -1; }
    if (card_busy()) { *err = "The game is saving. Try again in a moment."; return -1; }
    Slot *s = slot_mem(k);
    if (!s) { *err = "out of memory"; return -1; }
    static u32 thumb[THUMB_W * THUMB_H];   /* taken first: a load landing below must not see it overwritten */
    single_thumbnail(thumb, THUMB_W, THUMB_H);
    int r = capture(s);
    if (r < 0) { *err = "out of memory"; return -1; }
    if (r == 1) {   /* a load landed here */
        g_since = g_frames;
        { extern u32 g_state_loads; g_state_loads++; }   /* (interp3d.c: its copies of the 3D lists are from before) */
        { void gpu3d_state_loaded(void); gpu3d_state_loaded(); }   /* (and the 3D pictures: drawn again from the lists) */
        { void assist_state_loaded(void); assist_state_loaded(); }   /* (the button layer's memory isn't in a state) */
        if (g_after_load_reply) { void control_state_loaded(int slot); g_after_load_reply = 0; control_state_loaded(g_last_loaded); }
        void frontend_state_loaded(int slot); frontend_state_loaded(g_last_loaded);
        return 1;
    }
    memcpy(s->thumb, thumb, sizeof thumb);
    s->checked_disk = 1;
    write_file(k);
    return 0;
}
/* does not return when it works; reply: the harness waits for an answer */
static int load(int k, const char **err, int reply) {
    *err = "";
    if (!check()) { *err = g_why; return -1; }
    if (k < 0 || k > RESUME + 1) { *err = "no such slot"; return -1; }
    Slot *s = slot_ready(k);
    if (!s) {
        char path[1200]; file_path(k, path, sizeof path);
        FILE *f = disk_ok() ? fopen(path, "rb") : NULL;
        if (f) { fclose(f); *err = "That state was made by another version of the game."; }
        else *err = "That slot is empty.";
        return -1;
    }
    if (card_busy()) { *err = "The game is saving. Try again in a moment."; return -1; }
    if (!g_loader_stack) g_loader_stack = malloc(1 << 20);
    if (!g_keep_save) g_keep_save = malloc(SAVE_SIZE);
    if (!g_loader_stack || !g_keep_save) { *err = "out of memory"; return -1; }
    g_loading = s;
    g_last_loaded = k;
    g_after_load_reply = reply;
    run_on_stack(g_loader_stack + (1 << 20) - 64, loader);
}
int state_load(int k, const char **err) { return load(k, err, 1); }

static void forget_resume(void) {
    if (g_slot[RESUME]) g_slot[RESUME]->used = 0;
    if (disk_ok()) { char path[1200]; file_path(RESUME, path, sizeof path); remove(path); }
}
void state_forget_resume(void) { forget_resume(); }   /* (a save was imported: that moment belongs to the old one) */

/* the frontend asks; the frame loop does it (state_service, once per frame).
 * op 1 save, 2 load, 3 save the resume state and quit, 4 load the resume state */
void state_request(int op, int k) { g_req_op = op; g_req_slot = k; }
void state_service(void) {
    {   /* the game saved itself (half a minute or more into play): the moment it was
         * closed last time is older than the save now, so it goes */
        static int was;
        if (g_save_dirty && !was && g_frames - g_since > 1800) {
            forget_resume();
            Slot *r = slot_mem(RESUME); if (r) r->checked_disk = 1;
        }
        was = g_save_dirty;
    }
    if (!g_req_op) return;
    int op = g_req_op, k = g_req_slot; g_req_op = 0;
    const char *err; char msg[96];
    if (op == 1) {
        g_from_frame = 1; int r = state_save(k, &err); g_from_frame = 0;
        if (r == 0) { snprintf(msg, sizeof msg, "State %d saved", k + 1); single_toast(msg); }
        else if (r < 0) { snprintf(msg, sizeof msg, "State %d not saved: %s", k + 1, err); single_toast(msg); }
    } else if (op == 2 || op == 4) {
        if (load(op == 4 ? RESUME : k, &err, 0) < 0) {
            if (op == 4) snprintf(msg, sizeof msg, "Can't continue: %s", err);
            else snprintf(msg, sizeof msg, "State %d: %s", k + 1, err);
            single_toast(msg);
        }
    } else if (op == 3) {
        /* only from play (gGame +0 == 2): quitting at the title keeps the last moment */
        if (disk_ok() && g_frames - g_since > 120 && g_game_ph && rd32(0x027E0618) == 2) {
            g_from_frame = 1; int r = state_save(RESUME, &err); g_from_frame = 0;
            if (r == 1) return;   /* (a load landed: not quitting after all) */
        }
        exit(0);   /* (the save file is written at exit) */
    }
}

#ifndef _WIN32
/* debug (control "state scan", Linux): words in the copied memory that point outside
 * the program image and the arena (what a state file would break), not counting the
 * kept ones */
void state_scan_pointers(void) {
    if (!check()) return;
    FILE *m = fopen("/proc/self/maps", "r"); if (!m) return;
    struct { uintptr_t lo, hi; char what[64]; } r[512]; int nr = 0; char line[512];
    while (fgets(line, sizeof line, m) && nr < 512) {
        unsigned long lo, hi; char perm[8], path[256] = "";
        if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %255s", &lo, &hi, perm, path) < 3) continue;
        if (perm[1] != 'w' || strstr(path, "-native")) continue;
        if (lo >= arena_lo() && hi <= arena_hi()) continue;
        r[nr].lo = lo; r[nr].hi = hi; snprintf(r[nr].what, 64, "%s", path[0] ? path : "anon"); nr++;
    }
    fclose(m);
    int hits = 0;
    for (int i = 0; i < g_npiece; i++)
        for (size_t o = 0; o + 8 <= g_piece[i].n; o += 8) {
            const u8 *at = g_piece[i].p + o;
            int kept = 0;
            for (int k = 0; k < g_nkeep; k++) if (at >= (u8 *)g_keep[k].p && at < (u8 *)g_keep[k].p + g_keep[k].n) kept = 1;
            if (kept) continue;
            uintptr_t v; memcpy(&v, at, 8);
            if (v < 0x10000 || (v >= (uintptr_t)snap_data_begin && v < (uintptr_t)snap_bss_end + (64u << 20))) continue;
            for (int k = 0; k < nr; k++) if (v >= r[k].lo && v < r[k].hi) {
                if (hits++ < 200) fprintf(stderr, "[scan] %s+%lx -> %p (%s)\n", (const char *)at >= snap_bss_begin ? "bss" : "data",
                                          (unsigned long)((const char *)at - ((const char *)at >= snap_bss_begin ? snap_bss_begin : snap_data_begin)), (void *)v, r[k].what);
                break;
            }
        }
    fprintf(stderr, "[scan] %d pointers out of the image and the arena\n", hits);
}
#else
void state_scan_pointers(void) {}
#endif

/* clips.c: forget the clip slot's copy in memory, so its next load reads the file (the clip chosen now). (Kept at
 * the end of this file: the code above must stay as it is for states of earlier builds to load, their stacks
 * return into it.) */
void state_forget_clip_slot(void) {
    Slot *s = g_slot[NSLOTS + 1];
    if (s) { s->used = 0; s->checked_disk = 0; }
}
