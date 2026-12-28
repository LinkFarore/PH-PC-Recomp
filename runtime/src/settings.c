/* settings.ini: the player's choices from the settings menu (and where the ROM and
 * BIOS files are), kept next to the program as "key = value" lines.
 *
 * Nothing here is read or written in --control (harness) runs, so tests don't depend
 * on what a player chose. */
#ifdef _WIN32
#include <windows.h>   /* before rt.h: arm.h defines a macro named R */
#else
#include <unistd.h>
#endif
#include "rt.h"
#include "region.h"
#include "settings.h"

#define MAX_SET 256   /* (was 64: with the key and button bindings a full file reached it and new settings were dropped) */
static struct { char key[32]; char val[512]; } g_set[MAX_SET];
static int g_nset, g_loaded;
static char g_path[1100];

const char *exe_dir(void) {
    static char d[1024];
    if (d[0]) return d;
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, d, sizeof d - 1);
    d[n] = 0;
#else
    ssize_t n = readlink("/proc/self/exe", d, sizeof d - 1);
    d[n > 0 ? n : 0] = 0;
#endif
    char *a = strrchr(d, '/'), *b = strrchr(d, '\\'), *c = a > b ? a : b;
    if (c) c[1] = 0; else snprintf(d, sizeof d, "./");
    return d;
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

void settings_load(void) {
    extern int g_control;
    if (g_loaded) return;
    g_loaded = 1;
    if (g_control && !getenv("PH_CONTROL_SETTINGS")) return;   /* (tests: PH_CONTROL_SETTINGS=FILE reads a player's settings, read only) */
    if (g_control) snprintf(g_path, sizeof g_path, "%s", getenv("PH_CONTROL_SETTINGS"));
    else snprintf(g_path, sizeof g_path, "%ssettings.ini", exe_dir());
    FILE *f = fopen(g_path, "r");
    if (!f) return;
    char line[700];
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';' || *s == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        setting_set(trim(s), trim(eq + 1));
    }
    fclose(f);
}

void settings_save(void) {
    extern int g_control;
    if (g_control || !g_path[0]) return;
    FILE *f = fopen(g_path, "w");
    if (!f) { LOG(0, "cannot write %s\n", g_path); return; }
    fprintf(f, "# %s: settings. The settings menu (Esc, or Back + Start)\n"
               "# writes this file; you can also edit it while the game is closed.\n", game_title());
    for (int i = 0; i < g_nset; i++) fprintf(f, "%s = %s\n", g_set[i].key, g_set[i].val);
    fclose(f);
}

const char *setting_get(const char *key, const char *dflt) {
    settings_load();
    for (int i = 0; i < g_nset; i++) if (!strcmp(g_set[i].key, key)) return g_set[i].val;
    return dflt;
}
int setting_int(const char *key, int dflt) {
    const char *v = setting_get(key, NULL);
    return v && *v ? atoi(v) : dflt;
}
void setting_set(const char *key, const char *val) {
    for (int i = 0; i < g_nset; i++)
        if (!strcmp(g_set[i].key, key)) { snprintf(g_set[i].val, sizeof g_set[i].val, "%s", val); return; }
    if (g_nset >= MAX_SET) return;
    snprintf(g_set[g_nset].key, sizeof g_set[g_nset].key, "%s", key);
    snprintf(g_set[g_nset].val, sizeof g_set[g_nset].val, "%s", val);
    g_nset++;
}
void setting_set_int(const char *key, int v) { char b[16]; snprintf(b, sizeof b, "%d", v); setting_set(key, b); }
int settings_text(char *buf, int n) {   /* every setting as "key=value" lines (clips.c keeps them with a clip) */
    settings_load();
    int used = 0; if (n > 0) buf[0] = 0;
    for (int i = 0; i < g_nset && used < n; i++) { int w = snprintf(buf + used, (size_t)(n - used), "%s=%s\n", g_set[i].key, g_set[i].val); if (w < 0 || w >= n - used) break; used += w; }
    return used;
}

/* The language the game starts in. The USA cartridges carry English, French and Spanish and pick by the DS's own
 * language setting (user settings at 027FFC80 +0x64, bits 0-2: 1 English, 2 French, 5 Spanish), which main.c sets
 * at boot. Settings > Gameplay > Language (0 automatic: the computer's own language; 1 English, 2 French,
 * 3 Spanish); it takes effect the next time the game starts. PH_LANGUAGE (the same numbers) for test runs. */
int g_language_boot = -1;   /* 0 Automatic, 1 English, 2 French, 3 Spanish (4 German, 5 Italian: Europe): this run's */
static const char k_lang_keys[6][10] = {"Automatic", "English", "French", "Spanish", "German", "Italian"};
int language_count(void) {   /* the choices (with Automatic): the European cartridge adds German and Italian */
#ifdef PH_EUR
    return 6;
#elif defined(PH_JP) || defined(PH_KR)
    return 1;   /* (one language on the cartridge: the row isn't shown) */
#else
    return 4;
#endif
}
/* the settings.ini key: Europe keeps its own (German and Italian, which a USA program would turn back into English) */
const char *language_key(void) { return RGN("language", "language_eur", "language", "language"); }
const char *language_setting_name(int i) { return k_lang_keys[i >= 0 && i < language_count() ? i : 1]; }
static int language_parse(const char *v) {   /* a name (settings.ini) or a number (tests: PH_LANGUAGE=2) */
    if (!v || !*v) return -1;
    if (*v >= '0' && *v < '0' + language_count() && !v[1]) return *v - '0';
    for (int i = 0; i < language_count(); i++) if (!strcmp(v, k_lang_keys[i])) return i;
    return -1;
}
int language_choice(void) {
    int v = language_parse(getenv("PH_LANGUAGE"));
    if (v < 0) v = language_parse(setting_get(language_key(), "English"));
    return v < 0 ? 1 : v;
}
int os_language(void) {   /* 1 English, 2 French, 3 Spanish (4 German, 5 Italian), by the computer's language */
#ifdef _WIN32
    typedef unsigned short (WINAPI *Fn)(void);
    HMODULE k = GetModuleHandleA("kernel32.dll");
    Fn fn = k ? (Fn)(void *)GetProcAddress(k, "GetUserDefaultUILanguage") : NULL;
    int id = fn ? (fn() & 0x3FF) : 0x09;
    if (language_count() > 4 && (id == 0x07 || id == 0x10)) return id == 0x07 ? 4 : 5;
    return id == 0x0C ? 2 : id == 0x0A ? 3 : 1;
#else
    const char *k[] = {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"};
    for (int i = 0; i < 4; i++) {
        const char *v = getenv(k[i]);
        if (!v || !*v || !strcmp(v, "C") || !strcmp(v, "POSIX")) continue;
        if (language_count() > 4 && (!strncmp(v, "de", 2) || !strncmp(v, "it", 2))) return v[0] == 'd' ? 4 : 5;
        return !strncmp(v, "fr", 2) ? 2 : !strncmp(v, "es", 2) ? 3 : 1;
    }
    return 1;
#endif
}
int language_ds(void) {   /* the DS's language number for the boot (and the menu's "after restart") */
    if (g_language_boot < 0) g_language_boot = language_choice();
    int c = g_language_boot ? g_language_boot : os_language();
    return c == 2 ? 2 : c == 3 ? 5 : c == 4 ? 3 : c == 5 ? 4 : 1;   /* (the DS's numbers: 3 German, 4 Italian) */
}
const char *language_folder(void) {   /* the cartridge's folder for the game's language (English/Message/... and so on) */
#if defined(PH_JP)
    return "Japanese";   /* (the Japanese and Korean cartridges carry one language each) */
#elif defined(PH_KR)
    return "Korean";
#endif
    int l = language_ds();
    return l == 2 ? "French" : l == 5 ? "Spanish" : l == 3 ? "German" : l == 4 ? "Italian" : "English";
}

/* Spirit Tracks' item button (Settings > Gameplay): hold to aim (0) or a press to ready it and the next to use it
 * (1, Toggle); the aimed reticle's speed with the stick (0 slow, 1 normal, 2 fast) */
int g_item_toggle, g_aim_speed = 1;

/* starting the program again (a new save profile): the same command line */
int g_saved_argc; char **g_saved_argv;
/* Spirit Tracks' Music / Sound effects volumes, 0..100 (st_sound.c; kept here, outside the save states) */
int g_snd_music = 100, g_snd_sfx = 100;
void program_restart(void) {
    { void clips_abandon(void); clips_abandon(); }   /* (a replay's saves are in memory: the player's own is written) */
    void save_flush(void); save_flush();
#ifdef _WIN32
    wchar_t exe[1024]; GetModuleFileNameW(NULL, exe, 1024);
    STARTUPINFOW si; PROCESS_INFORMATION pi; memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (CreateProcessW(exe, GetCommandLineW(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    exit(0);
#else
    if (g_saved_argv) execv("/proc/self/exe", g_saved_argv);
    exit(0);
#endif
}
