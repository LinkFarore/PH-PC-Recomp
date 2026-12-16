/* Starting without arguments (double-clicking the program): find the ROM and the
 * BIOS files, remember them in settings.ini, and start as run.bat used to.
 *
 * Looked for, in order: the paths in settings.ini; then next to the program, the
 * folder above it, and a BIOS folder in either (a .nds whose header says Phantom
 * Hourglass USA, bios7.bin, bios9.bin); then a file picker asks (Linux: zenity or kdialog, if installed). */
#ifdef _WIN32
#include <windows.h>   /* before rt.h: arm.h defines a macro named R */
#include <commdlg.h>
#endif
#include <dirent.h>
#ifndef _WIN32
#include <unistd.h>   /* execv */
#endif
#include <sys/stat.h>
#if !defined(_WIN32) && defined(PH_SDL)
#include <SDL2/SDL.h>   /* (before rt.h, as windows.h: arm.h defines a macro named R) */
#endif
#include "rt.h"
#include "settings.h"
#ifdef GAME_ST
#define GAME_NAME   "Spirit Tracks"
#define GAME_FULL   game_full()   /* "Spirit Tracks (USA, Rev 0)": the revision this build was made from */
#define GAME_SAVE   "SpiritTracks.sav"
#else
#define GAME_NAME   "Phantom Hourglass"
#define GAME_FULL   "Phantom Hourglass (USA)"
#define GAME_SAVE   "PhantomHourglass.sav"
#endif

static long file_size(const char *p) { struct stat st; return stat(p, &st) == 0 ? (long)st.st_size : -1; }

#ifdef GAME_ST
static const char *game_full(void) {
    static char b[64]; snprintf(b, sizeof b, "Spirit Tracks (USA, Rev %d)", g_gen_rom_version); return b;
}
#endif

/* what a .nds file is: 1 the game this build plays; 2 the same game, another revision (Spirit Tracks:
 * Rev 1 cartridges vs a Rev 0 build); 0 anything else. g_other_rev keeps the last such file's name and
 * revision, so the player is told why it wasn't used. */
static char g_other_rev[300]; static int g_other_rev_v = -1;
static int rom_kind(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    u8 h[0x20] = {0};
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n != sizeof h) return 0;
#ifdef GAME_ST
    if (memcmp(h + 0xC, "BKIE", 4)) return 0;   /* Spirit Tracks (USA) */
    if (h[0x1E] == g_gen_rom_version) return 1;
    const char *b = strrchr(p, '/'), *b2 = strrchr(p, '\\'); if (b2 > b) b = b2;
    snprintf(g_other_rev, sizeof g_other_rev, "%s", b ? b + 1 : p); g_other_rev_v = h[0x1E];
    return 2;
#else
    return !memcmp(h + 0xC, "AZEE", 4);   /* Phantom Hourglass (USA) */
#endif
}
/* Spirit Tracks ships one program per cartridge revision side by side: st-native (Rev 0, the one
 * shortcuts start) and st-native-rev1 (Rev 1). A program given the other revision's dump starts its
 * sibling with the same files (launcher_handoff), so either dump plays from either program. */
int launcher_sibling(int rev, char *out, size_t n) {
#ifdef GAME_ST
    snprintf(out, n, "%sst-native%s%s", exe_dir(), rev == 1 ? "-rev1" : "",
#ifdef _WIN32
             ".exe"
#else
             ""
#endif
             );
    return rev != g_gen_rom_version && (rev == 0 || rev == 1) && file_size(out) > 0;
#else
    (void)rev; (void)out; (void)n; return 0;
#endif
}
static int is_ph_rom(const char *p) {
    int k = rom_kind(p);
    char sib[1200];
    return k == 1 || (k == 2 && launcher_sibling(g_other_rev_v, sib, sizeof sib));   /* (the sibling plays it) */
}
/* main.c: this ROM is the other revision; run the sibling program with the same arguments and end
 * with its exit code (waiting, so a launcher like Steam still sees the game running). 0: no sibling. */
int launcher_handoff(int rev, int argc, char **argv) {
    char sib[1200];
    if (!launcher_sibling(rev, sib, sizeof sib)) return 0;
    fprintf(stderr, "this is a Rev %d dump: starting %s\n", rev, sib);
    fflush(stderr);
#ifdef _WIN32
    char cmd[8192]; int o = snprintf(cmd, sizeof cmd, "\"%s\"", sib);
    for (int i = 1; i < argc && o < (int)sizeof cmd - 8; i++) o += snprintf(cmd + o, sizeof cmd - (size_t)o, " \"%s\"", argv[i]);
    extern int g_log_to_file;   /* (the log is the sibling's to write: one log, the program that plays) */
    if (g_log_to_file) { if (freopen("NUL", "w", stderr)) {} if (freopen("NUL", "w", stdout)) {} }
    STARTUPINFOA si; PROCESS_INFORMATION pi; memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (!CreateProcessA(sib, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    exit((int)code);
#else
    char *av[64]; int k = 0; av[k++] = sib;
    for (int i = 1; i < argc && k < 63; i++) av[k++] = argv[i];
    av[k] = NULL;
    execv(sib, av);
    return 0;
#endif
}

/* the message when a chosen file can't be used */
static const char *wrong_rom_text(const char *p) {
    static char b[900];
#ifdef GAME_ST
    if (rom_kind(p) == 2) {
        snprintf(b, sizeof b, "That file is Spirit Tracks (USA, Rev %d). This build was made from Rev %d, so it "
                 "can only play a Rev %d file. Choose a Rev %d copy of the game.",
                 g_other_rev_v, g_gen_rom_version, g_gen_rom_version, g_gen_rom_version);
        return b;
    }
    snprintf(b, sizeof b, "That file isn't %s. Choose that game file.", GAME_FULL);
#else
    (void)p; snprintf(b, sizeof b, "That file isn't Phantom Hourglass (USA). Choose the USA game file.");
#endif
    return b;
}

static void dirs(char out[6][1100], int *n) {
    const char *d = exe_dir();
    *n = 0;
    snprintf(out[(*n)++], 1100, "%s", d);
    snprintf(out[(*n)++], 1100, "%s..%c", d, d[strlen(d) - 1]);
    snprintf(out[(*n)++], 1100, "%sBIOS%c", d, d[strlen(d) - 1]);
    snprintf(out[(*n)++], 1100, "%s..%cBIOS%c", d, d[strlen(d) - 1], d[strlen(d) - 1]);
}

static int find_rom(char *out, size_t n) {
    char ds[6][1100]; int nd; dirs(ds, &nd);
    for (int i = 0; i < nd; i++) {
        DIR *dp = opendir(ds[i]);
        if (!dp) continue;
        struct dirent *e;
        while ((e = readdir(dp))) {
            size_t l = strlen(e->d_name);
            if (l < 5 || (strcasecmp(e->d_name + l - 4, ".nds") != 0)) continue;
            char p[8400]; snprintf(p, sizeof p, "%s%s", ds[i], e->d_name);
            if (is_ph_rom(p)) { snprintf(out, n, "%s", p); closedir(dp); return 1; }
        }
        closedir(dp);
    }
    return 0;
}
static int find_named(const char *name, long size, char *out, size_t n) {
    char ds[6][1100]; int nd; dirs(ds, &nd);
    for (int i = 0; i < nd; i++) {
        char p[8400]; snprintf(p, sizeof p, "%s%s", ds[i], name);
        if (file_size(p) == size) { snprintf(out, n, "%s", p); return 1; }
    }
    return 0;
}

#ifdef _WIN32
static int pick(const char *title, const char *filter, char *out, size_t n) {
    char buf[1024] = "";
    OPENFILENAMEA o; memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o; o.lpstrFilter = filter; o.lpstrFile = buf; o.nMaxFile = sizeof buf;
    o.lpstrTitle = title; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameA(&o)) return 0;
    snprintf(out, n, "%s", buf);
    return 1;
}
static void say(const char *msg) { MessageBoxA(NULL, msg, GAME_NAME, MB_OK | MB_ICONINFORMATION); }
#else
/* Linux: the desktop's own file chooser (zenity on GNOME and most others, kdialog on KDE), if either is there;
 * without one the files go next to the program, as the message says */
static int pick(const char *title, const char *filter, char *out, size_t n) {
    (void)filter;
    char t[200]; size_t k = 0;
    for (const char *c = title; *c && k + 1 < sizeof t; c++) if (*c != '\'' && *c != '"' && *c != '\\') t[k++] = *c;
    t[k] = 0;
    char cmd[600];
    snprintf(cmd, sizeof cmd, "zenity --file-selection --title='%s' 2>/dev/null || kdialog --title '%s' --getopenfilename . 2>/dev/null", t, t);
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    char buf[1024] = ""; int ok = fgets(buf, sizeof buf, p) != NULL; pclose(p);
    size_t l = strlen(buf); while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = 0;
    if (!ok || !l) return 0;
    snprintf(out, n, "%s", buf);
    return 1;
}
static void say(const char *msg) {
    fprintf(stderr, "%s\n", msg);
#ifdef PH_SDL
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, GAME_NAME, msg, NULL);   /* (a double-click shows no terminal) */
#endif
}
#endif

/* a save file to import (Settings > Game); 0 if none was chosen */
int launcher_pick_save(char *out, size_t n) {
#ifdef _WIN32
    return pick("Import a save (.sav, .duc, .dsv)", "DS saves (*.sav;*.duc;*.dsv)\0*.sav;*.duc;*.dsv\0All files\0*.*\0", out, n);
#else
    FILE *p = popen("zenity --file-selection --title='Import a save (.sav, .duc, .dsv)' 2>/dev/null || kdialog --getopenfilename . 2>/dev/null", "r");
    if (!p) return 0;
    char buf[1024] = ""; int ok = fgets(buf, sizeof buf, p) != NULL; pclose(p);
    size_t l = strlen(buf); while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = 0;
    if (!ok || !l) return 0;
    snprintf(out, n, "%s", buf);
    return 1;
#endif
}

/* fills rom / bios7 / bios9 / save; 0 if the player gave up */
int launcher_find(char *rom, char *b7, char *b9, char *save, size_t n) {
    settings_load();
    const char *r = setting_get("rom", ""), *s7 = setting_get("bios7", ""), *s9 = setting_get("bios9", "");
    int ok_r = *r && is_ph_rom(r), ok7 = *s7 && file_size(s7) == 16384, ok9 = *s9 && file_size(s9) == 4096;
    if (ok_r) snprintf(rom, n, "%s", r); else ok_r = find_rom(rom, n);
    if (ok7) snprintf(b7, n, "%s", s7); else ok7 = find_named("bios7.bin", 16384, b7, n);
    if (ok9) snprintf(b9, n, "%s", s9); else ok9 = find_named("bios9.bin", 4096, b9, n);
    if (!ok_r || !ok7 || !ok9) {
        char msg[1600], other[700] = "";
        if (!ok_r && g_other_rev_v >= 0)   /* the right game, but not the revision this build plays */
            snprintf(other, sizeof other, "\n(Found \"%s\", but that is Rev %d. This build was made from Rev %d "
                     "and can only play a Rev %d file.)\n", g_other_rev, g_other_rev_v, g_gen_rom_version, g_gen_rom_version);
        snprintf(msg, sizeof msg, "The game needs three files from your own DS and game card:\n\n"
            "  - %s, a .nds file\n"
            "  - bios7.bin (16 KB) and bios9.bin (4 KB), the DS BIOS\n%s\n"
            "They weren't all found next to this program or in the folder above it. "
            "Choose each missing one in the next windows (this is only asked once).", GAME_FULL, other);
        say(msg);
        while (!ok_r) {
            char title[160]; snprintf(title, sizeof title, "%s - the .nds file", GAME_FULL);
            if (!pick(title, "DS game (*.nds)\0*.nds\0All files\0*.*\0", rom, n)) return 0;
            ok_r = is_ph_rom(rom);
            if (!ok_r) say(wrong_rom_text(rom));
        }
        while (!ok7) {
            if (!pick("The ARM7 BIOS - bios7.bin (16 KB)", "BIOS (*.bin)\0*.bin\0All files\0*.*\0", b7, n)) return 0;
            ok7 = file_size(b7) == 16384;
            if (!ok7) say("bios7.bin is exactly 16 KB (16384 bytes). Choose that file.");
        }
        while (!ok9) {
            if (!pick("The ARM9 BIOS - bios9.bin (4 KB)", "BIOS (*.bin)\0*.bin\0All files\0*.*\0", b9, n)) return 0;
            ok9 = file_size(b9) == 4096;
            if (!ok9) say("bios9.bin is exactly 4 KB (4096 bytes). Choose that file.");
        }
    }
    setting_set("rom", rom); setting_set("bios7", b7); setting_set("bios9", b9);
    settings_save();
    snprintf(save, n, "%s", setting_get("save", ""));
    if (!save[0]) snprintf(save, n, "%s" GAME_SAVE, exe_dir());
    return 1;
}
