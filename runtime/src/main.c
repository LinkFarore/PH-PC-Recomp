/* The native runtime: boots the recompiled Phantom Hourglass or Spirit Tracks (one runtime,
 * each game with its own generated code).
 *
 *   ph-native <rom.nds> <bios7.bin> [--frames N] [--log N] [--dump DIR]
 */
#include "game_names.h"
#include "region.h"
#include <signal.h>
#include <setjmp.h>
#include <stdarg.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#ifdef _WIN32
#include <windows.h>   /* before rt.h: arm.h defines a macro named R */
#endif
#include "rt.h"
#include "functable.h"

void dispatch_init(void);
const u8 *fw_user_settings(void);
u64 gx_command_count(void);
u32 arm7_pc(void);
u32 thread_switch_count(void);
void frontend_init(const char *dump_dir);

static void crash_report(void);
int g_log = 0;
int g_game_ph;   /* 1: Phantom Hourglass (the PH-specific layers run), 0: Spirit Tracks */
/* (before the ROM is read, g_game_ph is still 0: the program's own game, from the code it was
 * made from; the first settings.ini a PH player got said "Spirit Tracks" at its top) */
const char *game_title(void) { return g_game_ph || !memcmp(g_gen_game_code, "AZE", 3) ? "Phantom Hourglass (native)" : "Spirit Tracks (native)"; }

int host_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1;
#endif
}

/* debug: PH_WAITLOG=first-last traces IRQs, halts and thread switches in that frame range */
int dbg_waitlog(void) {
    static long a = -2, b = -1;
    if (a == -2) { const char *e = getenv("PH_WAITLOG"); a = -1; if (e && sscanf(e, "%ld-%ld", &a, &b) != 2) a = -1; }
    return a >= 0 && (long)g_frames >= a && (long)g_frames <= b;
}
static u64 g_max_frames = 600;
static int g_headless_flag;
static Cpu g_c9;

void game_where(char *out, int n) {
    if (!g_game_ph) {   /* Spirit Tracks: the course name, scene and room, the game mode and the touch-screen UI */
        static const char *sm[] = {"loading", "startup", "adventure", "file select", "other"};
        const char *gs_course(void); int gs_scene(void), gs_mode(void), gs_ui_mode(void);
        u32 s = rd32(0x027E09A4u);
        int room = s >= 0x02000000u && s < 0x02400000u ? (int)rd8(s + 0xA) : -1, m = gs_mode();
        const char *c = gs_course();
        snprintf(out, (size_t)n, "%s scene %d room %d %s ui %d", c[0] ? c : "-", gs_scene(), room,
                 m >= 0 && m < 5 ? sm[m] : "?", gs_ui_mode());
        return;
    }
    static const char *modes[] = {"loading", "startup", "adventure", "file select", "wifi", "download", "battle", "contact"};
    u32 mode = rd32(0x027E0618), mm = rd32(0x027E0E60), c = mm >= 0x02000000 && mm < 0x02400000 ? rd32(mm) : 0;
    char name[17] = "-";
    if (c >= 0x02000000 && c < 0x02400000) {
        for (int i = 0; i < 16; i++) { char ch = (char)rd8(c + 0xC + i); name[i] = ch >= 32 && ch < 127 ? ch : 0; if (!ch) break; }
        name[16] = 0;
        snprintf(out, (size_t)n, "%s map(%u,%u) %s", name[0] ? name : "-", rd8(c + 0x1C), rd8(c + 0x1D), mode < 8 ? modes[mode] : "?");
    } else snprintf(out, (size_t)n, "- %s", mode < 8 ? modes[mode] : "?");
}

/* A fatal stop: besides stderr, a crash report next to the save file (what happened,
 * where in the game, the last functions run, the last few seconds of input) and a
 * copy of the save, so the player can send both. */
static char g_fatal_msg[512];
static u16 g_in_keys[300]; static u8 g_in_touch[300]; static u8 g_in_tx[300], g_in_ty[300];
extern u32 g_recent[16]; extern unsigned g_recent_i;
int dispatch_depth(void);
void rt_die(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vsnprintf(g_fatal_msg, sizeof g_fatal_msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "FATAL: %s", g_fatal_msg);
    crash_report();
    rt_fatal();
    exit(2);
}
void rt_fatal(void) {
    static int once;
    fprintf(stderr, "  at frame %llu, vcount %u, ARM7 pc %08x\n", (unsigned long long)g_frames, g_vcount, arm7_pc());
    fflush(stderr);
    if (!once && !getenv("PH_NOCRASHFILE")) {
        once = 1;
        time_t t = time(NULL); struct tm *tm = localtime(&t);
        char stamp[32]; strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", tm);
        char path[1200]; snprintf(path, sizeof path, "%scrash-%s.txt", save_dir(), stamp);
        FILE *f = fopen(path, "w");
        if (f) {
            char where[96]; game_where(where, sizeof where);
            fprintf(f, "%s: the game stopped.\n\n", game_title());
            fprintf(f, "message: %s%s", g_fatal_msg[0] ? g_fatal_msg : "(crash)", g_fatal_msg[0] && g_fatal_msg[strlen(g_fatal_msg) - 1] == '\n' ? "" : "\n");
            fprintf(f, "where:   %s\nframe:   %llu (vcount %u)\nARM7 pc: %08x\ncall depth: %d\n", where, (unsigned long long)g_frames, g_vcount, arm7_pc(), dispatch_depth());
            fprintf(f, "recent functions (oldest first):");
            for (unsigned i = 0; i < 16; i++) fprintf(f, " %08x", g_recent[(g_recent_i + i) & 15]);
            fprintf(f, "\n\ninput, last %d frames (keys hex, touch x,y):\n", 300);
            for (int i = 0; i < 300; i++) {
                u64 fr = g_frames >= 300 ? g_frames - 300 + (u64)i : (u64)i;
                int k = (int)(fr % 300);
                if (g_in_keys[k] != 0x3FF || g_in_touch[k]) fprintf(f, "  f%llu keys %03x%s", (unsigned long long)fr, g_in_keys[k], g_in_touch[k] ? "" : "\n");
                if (g_in_touch[k]) fprintf(f, " touch %u,%u\n", g_in_tx[k], g_in_ty[k]);
            }
            fclose(f);
            fprintf(stderr, "crash report: %s\n", path);
            extern u8 g_save[];
            snprintf(path, sizeof path, "%scrash-%s-save.sav", save_dir(), stamp);
            FILE *g = fopen(path, "wb");
            if (g) { fwrite(g_save, 1, 512 * 1024, g); fclose(g); }
            snprintf(path, sizeof path, "%scrash-%s.txt", save_dir(), stamp);
            void frontend_fatal_notice(const char *msg, const char *report);
            frontend_fatal_notice(g_fatal_msg[0] ? g_fatal_msg : "a crash", path);
        }
    }
    exit(2);
}

static u32 rom32(u32 o) { u32 v; memcpy(&v, g_rom + o, 4); return v; }

static void direct_boot(void) {
    u32 a9off = rom32(0x20), a9ram = rom32(0x28), a9size = rom32(0x2C);
    u32 a7off = rom32(0x30), a7ram = rom32(0x38), a7size = rom32(0x3C);
    for (u32 i = 0; i < a9size; i++) wr8(a9ram + i, g_rom[a9off + i]);
    /* ARM7 binary lives in main RAM (0x02380000) or ARM7 WRAM; this game uses main RAM */
    if ((a7ram >> 24) != 0x02) DIE("ARM7 load address %08x not handled\n", a7ram);
    memcpy(&g_main[a7ram & 0x3FFFFF], g_rom + a7off, a7size);
    memcpy(&g_main[0x3FFE00], g_rom, 0x170);              /* header copy at 027FFE00 */
    u32 chip = 0xC2u | ((((g_rom_size >> 20) - 1) & 0xFFu) << 8);   /* Macronix, card size in MiB - 1 */
    memcpy(&g_main[0x3FF800], &chip, 4); memcpy(&g_main[0x3FF804], &chip, 4);
    memcpy(&g_main[0x3FFC00], &chip, 4); memcpy(&g_main[0x3FFC04], &chip, 4);
    u16 v;
    memcpy(&v, g_rom + 0x15E, 2); memcpy(&g_main[0x3FF808], &v, 2);   /* header CRC */
    memcpy(&v, g_rom + 0x6C, 2); memcpy(&g_main[0x3FF80A], &v, 2);    /* secure area CRC */
    v = 0x5835; memcpy(&g_main[0x3FF850], &v, 2); memcpy(&g_main[0x3FFC10], &v, 2);
    v = 0xFFFF; memcpy(&g_main[0x3FFC30], &v, 2);
    v = 0x0001; memcpy(&g_main[0x3FFC40], &v, 2);                     /* boot type: card */
    memcpy(&g_main[0x3FFC80], fw_user_settings(), 0x70);
    /* the boot leaves the console's MAC address at 027FFCF4 (OS_GetMacAddress reads it;
     * Spirit Tracks' copy protection treats an all-zero MAC as "not a real DS") */
    { const u8 *fw_mac(void); memcpy(&g_main[0x3FFCF4], fw_mac(), 6); }
    g_io9[0x300] = 1;          /* POSTFLG */
    g_wramcnt = 3; g_io9[0x247] = 3;
    vram_remap();
    ipc_reset();
}

extern u32 g_recent[16]; extern unsigned g_recent_i; extern int g_ncont_max;
int dispatch_depth(void);
int thread_current_id(void);
u32 g_ctr_pc[256], g_ctr_lr[256]; unsigned g_ctr_i;
/* (call-trace builds) the harness's "ctrace on|dump FILE": how often each function was entered
 * (and one caller), to see what code runs in some situation */
int g_ctr_count_on;
static u32 g_cc_pc[1 << 15], g_cc_lr[1 << 15], g_cc_n[1 << 15];
void ctr_count(u32 pc, u32 lr) {
    u32 h = (pc * 2654435761u) >> 17;
    for (int k = 0; k < 64; k++, h = (h + 1) & ((1 << 15) - 1)) {
        if (g_cc_pc[h] == pc) { g_cc_n[h]++; return; }
        if (!g_cc_pc[h]) { g_cc_pc[h] = pc; g_cc_lr[h] = lr; g_cc_n[h] = 1; return; }
    }
}
int ctr_dump(const char *path) {
    FILE *f = fopen(path, "w"); if (!f) return 0;
    for (int i = 0; i < (1 << 15); i++) if (g_cc_pc[i]) fprintf(f, "%08x %u %08x\n", g_cc_pc[i], g_cc_n[i], g_cc_lr[i]);
    fclose(f); memset(g_cc_pc, 0, sizeof g_cc_pc); return 1;
}
static void crash_report(void) {
    char here;
    if (g_ctr_i) { fprintf(stderr, "  last function entries (pc <- lr), oldest first:\n");
        for (unsigned i = 0; i < 256; i++) { unsigned k = (g_ctr_i + i) & 255; if (g_ctr_pc[k]) fprintf(stderr, "    %08x <- %08x\n", g_ctr_pc[k], g_ctr_lr[k]); } }
    fprintf(stderr, "  guest call depth %d (max %d), fiber %d, host sp %p\n  recent functions:", dispatch_depth(), g_ncont_max,
            thread_current_id(), (void *)&here);
    for (unsigned i = 0; i < 16; i++) fprintf(stderr, " %08x", g_recent[(g_recent_i + i) & 15]);
    fprintf(stderr, "\n  guest r0-r3 %08x %08x %08x %08x sp %08x lr %08x\n", g_c9.r[0], g_c9.r[1], g_c9.r[2], g_c9.r[3], g_c9.r[13], g_c9.r[14]);
}
static void on_signal(int s) {
    fprintf(stderr, "signal %d at frame %llu\n", s, (unsigned long long)g_frames);
    snprintf(g_fatal_msg, sizeof g_fatal_msg, "crash (signal %d)\n", s);
    crash_report();
    rt_fatal();
}
#ifdef _WIN32
static LONG WINAPI on_exception(EXCEPTION_POINTERS *e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO) return EXCEPTION_CONTINUE_SEARCH;
    snprintf(g_fatal_msg, sizeof g_fatal_msg, "crash (exception %08lx at %p)\n", code, e->ExceptionRecord->ExceptionAddress);
    fprintf(stderr, "exception %08lx at %p (addr %p) frame %llu\n", code, e->ExceptionRecord->ExceptionAddress,
            code == EXCEPTION_ACCESS_VIOLATION ? (void *)e->ExceptionRecord->ExceptionInformation[1] : NULL, (unsigned long long)g_frames);
    {
        HMODULE m = NULL; char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)e->ExceptionRecord->ExceptionAddress, &m)) GetModuleFileNameA(m, name, sizeof name);
        fprintf(stderr, "  in %s +%llx\n", name, (unsigned long long)((u8 *)e->ExceptionRecord->ExceptionAddress - (u8 *)m));
        CONTEXT *x = e->ContextRecord;
        fprintf(stderr, "  rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx r8 %llx r9 %llx\n", x->Rax, x->Rbx, x->Rcx, x->Rdx, x->Rsi, x->Rdi, x->R8, x->R9);
        u64 *sp = (u64 *)x->Rsp;
        fprintf(stderr, "  stack:");
        for (int i = 0; i < 24; i++) {
            HMODULE mm = NULL;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)sp[i], &mm) && mm)
                fprintf(stderr, " [%d]%p+%llx", i, (void *)mm, (unsigned long long)(sp[i] - (u64)mm));
        }
        fprintf(stderr, "\n");
    }
    crash_report();
    rt_fatal();
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

/* scripted input: --press KEY@first-last (KEY: A B SELECT START RIGHT LEFT UP DOWN R L X Y TOUCH=x,y) */
typedef struct { int key; int tx, ty; u64 from, to; } Press;
static Press g_press[64];
static int g_npress;
static const char *KEYS[] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};
static void add_press(const char *spec) {
    char name[32]; unsigned long long a = 0, b = 0;
    const char *at = strchr(spec, '@');
    if (!at || g_npress >= 64) return;
    size_t n = (size_t)(at - spec) < sizeof name - 1 ? (size_t)(at - spec) : sizeof name - 1;
    memcpy(name, spec, n); name[n] = 0;
    if (sscanf(at + 1, "%llu-%llu", &a, &b) < 2) b = a + 5;
    Press p = {-1, 0, 0, a, b};
    if (!strncmp(name, "TOUCH=", 6)) { p.key = 100; sscanf(name + 6, "%d,%d", &p.tx, &p.ty); }
    else for (int k = 0; k < 12; k++) if (!strcmp(name, KEYS[k])) p.key = k;
    if (p.key >= 0) g_press[g_npress++] = p;
}
void frontend_sdl_init(int headless);
void frontend_input(u16 *keys, u16 *ext, int *touch, int *tx, int *ty);
void frontend_frame(void);
int g_fold;
static void apply_input(void) {
    u16 keys = 0x3FF, ext = 0x7F; int touch = 0;
    for (int i = 0; i < g_npress; i++) {
        Press *p = &g_press[i];
        if (g_frames < p->from || g_frames > p->to) continue;
        if (p->key < 10) keys &= ~(1u << p->key);
        else if (p->key < 12) ext &= ~(1u << (p->key - 10));
        else { touch = 1; g_touch_x = p->tx; g_touch_y = p->ty; }
    }
    { extern int g_control; void control_input(u16 *, u16 *, int *, int *, int *);
      if (g_control) control_input(&keys, &ext, &touch, &g_touch_x, &g_touch_y); }
    frontend_input(&keys, &ext, &touch, &g_touch_x, &g_touch_y);
    { void assist_apply(u16 *, u16 *, int *, int *, int *), assist_st_apply(u16 *, u16 *, int *, int *, int *);
      (g_game_ph ? assist_apply : assist_st_apply)(&keys, &ext, &touch, &g_touch_x, &g_touch_y); }
    if (g_game_ph) { void dialogue_frame(void); dialogue_frame(); }
    else { void dialogue_st_frame(void), st_sound_frame(void); dialogue_st_frame(); st_sound_frame(); }
    g_keys = keys; g_extkeys = ext; g_touch_down = touch;
    { int k = (int)(g_frames % 300); g_in_keys[k] = keys; g_in_touch[k] = (u8)touch; g_in_tx[k] = (u8)g_touch_x; g_in_ty[k] = (u8)g_touch_y; }
}

static u64 g_last_report;
void frontend_vblank(void) {
    { void prof_frame(unsigned long long); prof_frame(g_frames); }
    {   /* debug: PH_PEEK="ADDR,ADDR,...@first-last" prints guest words at each VBlank */
        static int init; static u32 addrs[16]; static int na; static long pa = -1, pb = -1;
        if (!init) { init = 1; const char *e = getenv("PH_PEEK");
            if (e) { char b[512]; snprintf(b, sizeof b, "%s", e); char *at = strchr(b, '@');
                if (at) { *at = 0; sscanf(at + 1, "%ld-%ld", &pa, &pb); }
                for (char *t = strtok(b, ","); t && na < 16; t = strtok(NULL, ",")) addrs[na++] = (u32)strtoul(t, 0, 16); } }
        if ((long)g_frames >= pa && (long)g_frames <= pb) {
            fprintf(stderr, "peek f%llu vc %u:", (unsigned long long)g_frames, g_vcount);
            for (int k = 0; k < na; k++) fprintf(stderr, " %08x", rd32(addrs[k]));
            fprintf(stderr, "\n");
        }
    }
    { void spu_wav_pump(void); spu_wav_pump(); }
    { static int on = -1; if (on < 0) on = getenv("PH_TIMESTAT") != NULL;
      extern u64 g_stat_busy, g_stat_idle, g_stat_poll; extern u32 g_stat_waits;
      if (on && g_frames % 300 == 0) {
          double fr = 300.0 * 560190.0;
          fprintf(stderr, "[time] f%llu busy %.1f%% (loops %.1f%%, poll minimum %.1f%%) idle %.1f%% waits/frame %.2f\n", (unsigned long long)g_frames,
                  100.0 * (g_stat_busy + g_stat_poll) / fr, 100.0 * g_stat_busy / fr, 100.0 * g_stat_poll / fr, 100.0 * g_stat_idle / fr, g_stat_waits / 300.0);
          g_stat_busy = g_stat_idle = g_stat_poll = 0; g_stat_waits = 0;
      } }
    { void save_tick(u64); save_tick(g_frames); }
    { void state_service(void); state_service(); }   /* save states asked for by the frontend */
    frontend_frame();
    apply_input();
    if (g_log >= 1 && g_frames - g_last_report >= 60) {
        g_last_report = g_frames;
        LOG(1, "frame %llu: gx commands %llu, DISPCNT A %08x B %08x, MBRIGHT A %04x B %04x, BGCNT B %04x %04x %04x %04x, POWCNT %04x\n",
            (unsigned long long)g_frames, (unsigned long long)gx_command_count(), *(u32 *)&g_io9[0], *(u32 *)&g_io9[0x400],
            *(u16 *)&g_io9[0x6C], *(u16 *)&g_io9[0x46C], *(u16 *)&g_io9[0x408], *(u16 *)&g_io9[0x40A], *(u16 *)&g_io9[0x40C], *(u16 *)&g_io9[0x40E],
            *(u16 *)&g_io9[0x304]);
    }
    { void prof_reset(void); if (g_frames == g_max_frames - 60) prof_reset(); }
    if (g_frames >= g_max_frames) {
        void prof_dump(void); prof_dump();
        void arm7_debug(void); arm7_debug();
        void ipc_debug(void); ipc_debug();
        LOG(0, "stopped after %llu frames; gx commands %llu, thread switches %u\n", (unsigned long long)g_frames,
            (unsigned long long)gx_command_count(), thread_switch_count());
        fflush(stderr);
        exit(0);
    }
}

static u32 g_entry;
static void boot(void) {
    Cpu *c = g_cpu9;
    c->r[14] = 0xFFFFFFF0;
    rt_call(c, g_entry);
    LOG(0, "ARM9 entry returned (r0=%08x)\n", c->r[0]);
    LOG(0, "stopped after %llu frames; gx commands %llu\n", (unsigned long long)g_frames, (unsigned long long)gx_command_count());
    exit(0);
}
#ifdef _WIN32
/* The Windows exe is a GUI program (no console window when it is double-clicked). Its messages
 * go to the console it was started from (cmd / PowerShell), to a new console with --console,
 * and otherwise to <exe>.log (game_names.h) next to the exe, which is what a bug report asks for. */
int g_log_to_file;   /* messages go to <exe>.log (launcher.c lets it go before starting the other revision's program) */
static void win_console(int argc, char **argv) {
    int want = 0;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--console")) want = 1;
    HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE), he = GetStdHandle(STD_ERROR_HANDLE);
    if (!want && ho && ho != INVALID_HANDLE_VALUE && GetFileType(ho) != FILE_TYPE_UNKNOWN &&
        he && he != INVALID_HANDLE_VALUE && GetFileType(he) != FILE_TYPE_UNKNOWN) return;   /* pipes or files given (the test harness, a redirect) */
    if (GetConsoleWindow() || AttachConsole(ATTACH_PARENT_PROCESS) || (want && AllocConsole())) {
        freopen("CONOUT$", "w", stdout); freopen("CONOUT$", "w", stderr);
        return;
    }
    char p[MAX_PATH]; DWORD n = GetModuleFileNameA(NULL, p, sizeof p);
    if (n && n < sizeof p) {
        char *sl = strrchr(p, '\\'); if (sl) sl[1] = 0; else p[0] = 0;
        strncat(p, GAME_LOG_FILE, sizeof p - strlen(p) - 1);
        if (freopen(p, "w", stderr)) { setvbuf(stderr, NULL, _IONBF, 0); if (freopen(p, "a", stdout)) setvbuf(stdout, NULL, _IONBF, 0); g_log_to_file = 1; }
    }
}
#endif
int main(int argc, char **argv) {
#ifdef _WIN32
    win_console(argc, argv);
#endif
    { extern int g_saved_argc; extern char **g_saved_argv; g_saved_argc = argc; g_saved_argv = argv; }   /* program_restart */
    static char *auto_argv[16];
    int selftest = 0;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--selftest")) selftest = 1;
    if (argc < 3 || (selftest && argc < 4)) {
        /* double-clicked: find the ROM and BIOS (settings.ini, nearby folders, or ask) */
        int launcher_find(char *rom, char *b7, char *b9, char *save, size_t n);
        static char rom[1024], b7[1024], b9[1024], sv[1024];
        if (!launcher_find(rom, b7, b9, sv, sizeof rom)) {
            fprintf(stderr, "usage: %s rom.nds bios7.bin [--bios9 bios9.bin] [--save file.sav] [--window]\n", argv[0]);
            return 1;
        }
        int k = 0;
        auto_argv[k++] = argv[0]; auto_argv[k++] = rom; auto_argv[k++] = b7;
        auto_argv[k++] = "--bios9"; auto_argv[k++] = b9; auto_argv[k++] = "--save"; auto_argv[k++] = sv;
        auto_argv[k++] = "--window";
        if (selftest) { void selftest_setup(char *save, size_t n); selftest_setup(sv, sizeof sv); auto_argv[k++] = "--selftest"; }
        auto_argv[k] = NULL;
        argc = k; argv = auto_argv;
    } else if (selftest) {   /* given on the command line: the run's save is a copy of the one named */
        static char sv[1024] = "";
        for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--save")) { snprintf(sv, sizeof sv, "%s", argv[i + 1]); argv[i + 1] = sv; }
        void selftest_setup(char *save, size_t n); selftest_setup(sv, sizeof sv);
    }
    const char *dump = NULL;
    { void save_blank(void); save_blank(); }
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) g_max_frames = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) g_log = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--press") && i + 1 < argc) add_press(argv[++i]);
        else if (!strcmp(argv[i], "--headless")) g_headless_flag = 1;
        else if (!strcmp(argv[i], "--control")) { extern int g_control; g_control = 1; g_headless_flag = !getenv("PH_CONTROL_WINDOW"); g_max_frames = ~0ull; }
        else if (!strcmp(argv[i], "--wide") && i + 1 < argc) {   /* --wide 16:9 | 16:10 | 21:9 | <columns per side> | off */
            void gpu3d_set_wide(int ext); const char *w = argv[++i]; int a, b, ext = 0;
            if (sscanf(w, "%d:%d", &a, &b) == 2 && b > 0) ext = (192 * a / b - 256 + 1) / 2;
            else ext = atoi(w);
            gpu3d_set_wide(ext);
        }
        else if (!strcmp(argv[i], "--single")) { extern int g_single; g_single = 1; }
        else if (!strcmp(argv[i], "--selftest")) {   /* the built-in check (selftest.c), in the game's window */
            extern int g_control; g_control = 1; g_headless_flag = 0; g_max_frames = ~0ull;
        }
        else if (!strcmp(argv[i], "--rtc") && i + 1 < argc) { void rtc_set_fixed(const char *); rtc_set_fixed(argv[++i]); }
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) { void spu_wav_open(const char *); spu_wav_open(argv[++i]); }
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) { void save_init(const char *); save_init(argv[++i]); }
        else if (!strcmp(argv[i], "--window")) g_max_frames = ~0ull;
        else if (!strcmp(argv[i], "--dump-every") && i + 1 < argc) { void frontend_set_dump_every(u64); frontend_set_dump_every(strtoull(argv[++i], 0, 10)); }
        else if (!strcmp(argv[i], "--bios9") && i + 1 < argc) {
            FILE *b = fopen(argv[++i], "rb");
            if (b) { if (fread(g_bios9, 1, sizeof g_bios9, b) != sizeof g_bios9) LOG(0, "short bios9\n"); fclose(b); }
        }
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); g_rom_size = (u32)ftell(f); fseek(f, 0, SEEK_SET);
    g_rom = malloc(g_rom_size);
    if (fread(g_rom, 1, g_rom_size, f) != g_rom_size) { perror("read rom"); return 1; }
    fclose(f);
    g_game_ph = g_rom_size >= 0x10 && !memcmp(g_rom + 0xC, PH_GAME_CODE, 4);   /* (region.h: AZEE, or AZEP in the European program) */
    if (g_rom_size >= 0x20 && !memcmp(g_rom + 0xC, g_gen_game_code, 4) && g_rom[0x1E] != (u8)g_gen_rom_version) {
        /* the same game, the other revision: its own program, if it's here (Spirit Tracks: launcher.c) */
        int launcher_handoff(int rev, int argc, char **argv);
        launcher_handoff(g_rom[0x1E], argc, argv);
    }
    if (g_rom_size < 0x20 || memcmp(g_rom + 0xC, g_gen_game_code, 4) || g_rom[0x1E] != (u8)g_gen_rom_version) {
        /* the recompiled code only matches the exact ROM it was made from */
        fprintf(stderr, "%s: this build was made from %.4s revision %d; this ROM is %.4s revision %d\n", argv[1],
                g_gen_game_code, g_gen_rom_version, g_rom_size >= 0x20 ? (const char *)g_rom + 0xC : "????",
                g_rom_size >= 0x20 ? g_rom[0x1E] : -1);
        return 1;
    }
    { const char *ph_version(void);   /* the log's first line: which program, which game, which revision (bug reports) */
      fprintf(stderr, "%s %s (%s), %.4s Rev %d\n", GAME_PRODUCT, ph_version(), GAME_EXE, (const char *)g_rom + 0xC, g_rom[0x1E]); }
    { void ipc_card_set_chip(u32); ipc_card_set_chip(0xC2u | ((((g_rom_size >> 20) - 1) & 0xFFu) << 8)); }
    { u8 *arena_main_ram(void); g_main = arena_main_ram(); }   /* at a fixed address: save states (arena.c) */
    { void state_keep(void *p, size_t n); state_keep(&g_rom, sizeof g_rom); state_keep(&g_rom_size, sizeof g_rom_size); }
#ifdef _WIN32
    SetUnhandledExceptionFilter(on_exception);
#endif
    { extern u32 g_watch; const char *w = getenv("PH_WATCH"); if (w) g_watch = (u32)strtoul(w, 0, 16) & ~3u; }
    signal(SIGSEGV, on_signal);
    signal(SIGABRT, on_signal);

    if (arm7_init(argv[2]) != 0) return 1;
    direct_boot();
    dispatch_init();
    sched_init();
    gx_reset();
    {   /* single-screen canvas: 3x the DS pixel scale, as wide as the widescreen picture */
        extern int g_single, g_wide_ext; void single_init(int, int);
        int cw = 0, chh = 0; const char *ce = getenv("PH_CANVAS");   /* debug: PH_CANVAS=WxH */
        if (!ce || sscanf(ce, "%dx%d", &cw, &chh) != 2) { cw = (256 + 2 * g_wide_ext) * 3; chh = 192 * 3; }
        if (g_single) single_init(cw, chh);
    }
    frontend_init(dump);
    frontend_sdl_init(g_headless_flag);

    Cpu *c = &g_c9;
    g_cpu9 = c;
    c->cpsr = 0xDF;
    c->r[13] = 0x00803EC0;
    u32 entry = rom32(0x24);
    LOG(1, "booting ARM9 at %08x, %u recompiled functions\n", entry, g_num_funcs);
    g_entry = entry;
    void threads_boot(void (*fn)(void));
    threads_boot(boot);   /* the game's main thread, on its own stack (threads.c); doesn't return */
    return 0;
}
