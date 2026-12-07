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
    if (g_control) return;
    snprintf(g_path, sizeof g_path, "%ssettings.ini", exe_dir());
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

/* starting the program again (a new save profile): the same command line */
int g_saved_argc; char **g_saved_argv;
/* Spirit Tracks' Music / Sound effects volumes, 0..100 (st_sound.c; kept here, outside the save states) */
int g_snd_music = 100, g_snd_sfx = 100;
void program_restart(void) {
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
