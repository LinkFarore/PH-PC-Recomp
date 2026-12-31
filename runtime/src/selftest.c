/* The self-test: `ph-native --selftest` (Windows: "Run self-test.bat"). The game runs in its
 * window while a built-in script plays it through the harness's own command line
 * (control.c reads its commands from here instead of from a pipe): boot to the file screen,
 * load file 1 of a COPY of your save, walk, slash, roll, the Menu, a save state, and
 * measures the speed. Each step is checked against the game's own state; a picture is kept
 * of each; selftest/report.html says what passed. Your save file is never written (the run
 * uses selftest/run.sav) and the step that needs a save is skipped when there is none.
 * Phantom Hourglass and Spirit Tracks each have their own steps (they read each game's memory). */
#include "game_names.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <ctype.h>
#include <SDL2/SDL.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif
#include "rt.h"
#include "gamestate.h"
#include "settings.h"
#include "keybind.h"

int g_selftest;
char g_selftest_dir[1024];
const char *ph_version(void);

#define MAXSTEP 16
static struct { const char *name; int result; char note[200]; char pic[64]; } g_step[MAXSTEP];   /* result: 0 not run, 1 pass, 2 fail, 3 skip */
static int g_nstep, g_cur = -1;
static char g_q[16][160]; static int g_qn, g_qi;
static u64 g_deadline, g_t0frames; static double g_t0;
static int g_phase, g_sub, g_have_save;
static float g_px, g_pz;
static double g_fps_measured;

static void push(const char *fmt, ...) {
    if (g_qn >= 16) return;
    va_list ap; va_start(ap, fmt); vsnprintf(g_q[g_qn++], sizeof g_q[0], fmt, ap); va_end(ap);
}
static void tap(int x, int y, int after) { push("touch %d %d", x, y); push("run 4"); push("untouch"); push("run %d", after); }
static void begin(const char *name, int frames) {
    g_cur = g_nstep++; g_step[g_cur].name = name; g_step[g_cur].result = 0; g_deadline = g_frames + (u64)frames; g_sub = 0;
    fprintf(stderr, "[selftest] %s\n", name);
}
static void shot(const char *file) {
    snprintf(g_step[g_cur].pic, sizeof g_step[0].pic, "%s", file);
    push("shots %s%s", g_selftest_dir, file);
}
static void done(int ok, const char *fmt, ...) {
    g_step[g_cur].result = ok;
    va_list ap; va_start(ap, fmt); vsnprintf(g_step[g_cur].note, sizeof g_step[0].note, fmt, ap); va_end(ap);
    fprintf(stderr, "[selftest] %s: %s (%s)\n", g_step[g_cur].name, ok == 1 ? "PASS" : ok == 3 ? "skipped" : "FAIL", g_step[g_cur].note);
    g_phase++; g_sub = 0;
}
static float q12f(u32 v) { return (float)(s32)v / 4096.0f; }
static int in_control(void) {
    extern u8 g_io9[];
    u32 pl = rd32(0x027E0FC8);
    u16 mb, wv, dc; memcpy(&mb, &g_io9[0x6C], 2); memcpy(&wv, &g_io9[0x44], 2); memcpy(&dc, &g_io9[0], 2);
    int faded = ((mb >> 14) & 3) && (mb & 31);
    int cine = (dc & 0x2000) && ((wv >> 8) > 8 || ((wv & 0xFF) < 184 && (wv & 0xFF) > (wv >> 8)));   /* letterboxed (single.c) */
    return gs_mode() == GS_ADVENTURE && pl >= 0x02000000 && pl < 0x02400000 && !gs_msg_halted() && gs_course()[0] &&
           gs_ui_mode() == 1 && !faded && !cine && rd32(0x027E0F94) != 0;
}
int assist_nav_active(void);

static void report(void) {
    char p[1100]; snprintf(p, sizeof p, "%sreport.html", g_selftest_dir);
    FILE *f = fopen(p, "w");
    if (!f) return;
    int pass = 0, fail = 0;
    for (int i = 0; i < g_nstep; i++) { pass += g_step[i].result == 1; fail += g_step[i].result != 1 && g_step[i].result != 3; }
    time_t t = time(NULL); char when[64]; strftime(when, sizeof when, "%Y-%m-%d %H:%M", localtime(&t));
    fprintf(f, "<!doctype html><meta charset=utf-8><title>%s self-test</title>\n"
               "<style>body{font:15px system-ui,sans-serif;margin:24px;background:#f4f1e8;color:#222}"
               "td,th{padding:6px 10px;border-bottom:1px solid #ccc;text-align:left;vertical-align:top}"
               ".p{color:#176b2c;font-weight:600}.f{color:#a3162b;font-weight:600}.s{color:#777}"
               "img{width:480px;border-radius:6px;display:block}</style>\n"
               "<h1>Self-test: %s</h1><p>Version %s, %s. %d passed, %d failed. %s</p><table>\n",
            GAME_PRODUCT, fail ? "something failed" : "all good", ph_version(), when, pass, fail,
            fail ? "Please attach this folder (selftest) and " GAME_LOG_FILE " to a bug report." : "");
    for (int i = 0; i < g_nstep; i++) {
        int r = g_step[i].result;
        fprintf(f, "<tr><td>%s</td><td class=%s>%s</td><td>%s", g_step[i].name, r == 1 ? "p" : r == 3 ? "s" : "f",
                r == 1 ? "pass" : r == 3 ? "skipped" : r == 2 ? "FAIL" : "not reached", g_step[i].note);
        if (g_step[i].pic[0]) fprintf(f, "<img src=\"%s\">", g_step[i].pic);
        fprintf(f, "</td></tr>\n");
    }
    fprintf(f, "</table>\n");
    fclose(f);
    fprintf(stderr, "[selftest] %d passed, %d failed: %s\n", pass, fail, p);
#ifdef _WIN32
    ShellExecuteA(NULL, "open", p, NULL, NULL, SW_SHOWNORMAL);
#endif
}

/* Spirit Tracks: the same checks through ST's own state. Link: *(*(*027E0CE0 + 0x40) + 0x32C), x at
 * +0, z at +8 (20.12; the last two records are in DTCM); in control: adventure, the touch screen in play (UI 1), no message, no fade */
static int st_ptr(u32 v) { return !(v & 3) && ((v >= 0x02000000 && v < 0x02400000) || (v >= 0x027E0000 && v < 0x02800000)); }   /* main RAM or DTCM */
static int st_link_xz(float *x, float *z) {
    u32 a = rd32(0x027E0CE0); if (!st_ptr(a)) return 0;
    u32 b = rd32(a + 0x40); if (!st_ptr(b)) return 0;
    u32 p = rd32(b + 0x32C); if (!st_ptr(p)) return 0;
    *x = q12f(rd32(p)); *z = q12f(rd32(p + 8)); return 1;
}
static int st_in_control(void) {
    extern u8 g_io9[];
    u16 mb; memcpy(&mb, &g_io9[0x6C], 2);
    int faded = ((mb >> 14) & 3) && (mb & 31);
    float x, z;
    if (gs_mode() != GS_ADVENTURE || gs_ui_changing() || gs_msg_halted() || faded) return 0;
    return gs_is_train() ? 1 : gs_ui_mode() == 1 && st_link_xz(&x, &z);   /* (a train save starts at the rail map or the controls) */
}
static void press(const char *assist, int after) { push("assist %s 1", assist); push("run 4"); push("assist %s 0", assist); push("run %d", after); }
static const char *st_line(char *line, size_t n) {
    for (;;) {
        if (g_qi < g_qn) { snprintf(line, n, "%s", g_q[g_qi++]); return line; }
        g_qi = g_qn = 0;
        switch (g_phase) {
        case 0:   /* boot: Start through the opening and the title, Action past any message, to the file list */
            if (g_cur < 0 || g_step[g_cur].result) { begin("Starts and reaches the file screen", 6000); push("run 600"); break; }
            if (gs_mode() == GS_FILESELECT) {
                if (g_sub++ < 3) { push("run 120"); if (gs_msg_halted()) press("action", 30); break; }
                shot("1-files.png"); done(1, "after %llu frames", (unsigned long long)g_frames); break;
            }
            if (g_frames > g_deadline) { shot("1-files.png"); done(2, "never reached the file screen"); g_phase = 99; break; }
            push("keys START"); push("run 4"); push("keys"); push("run 110");
            break;
        case 1:   /* file 1: Action on it, then on its Start and Adventure, until Link is in control */
            if (g_sub == 0) {
                begin("Loads file 1 of your save (a copy)", 4000);
                if (!g_have_save) { done(3, "no save file next to the game yet: play a little, save, and run this again"); g_phase = 7; break; }
                g_sub = 1;
            }
            if (st_in_control()) { if (g_sub++ > 30) { shot("2-field.png"); done(1, "%s %s", gs_is_train() ? "on the train in" : "in", gs_course()); break; } push("run 8"); break; }
            if (g_frames > g_deadline) {
                extern u8 g_io9[]; u16 mb; memcpy(&mb, &g_io9[0x6C], 2); float x, z;
                shot("2-field.png");
                done(2, "no control of Link (%s, mode %d, UI %d%s%s%s%s)", gs_course(), gs_mode(), gs_ui_mode(), gs_ui_changing() ? ", UI changing" : "",
                     gs_msg_halted() ? ", a message" : "", ((mb >> 14) & 3) && (mb & 31) ? ", faded" : "", st_link_xz(&x, &z) ? "" : ", no Link");
                g_phase = 7; break;
            }
            g_sub = 1;
            if (gs_mode() == GS_FILESELECT || gs_msg_halted()) press("action", 60); else push("run 20");
            break;
        case 2:   /* walk (on foot: a train save goes on with the train's own checks off) */
            if (g_sub == 0) {
                begin("Walks with the stick", 600);
                if (gs_is_train()) { done(3, "your save starts on the train: walking and the sword are checked on foot"); g_phase = 4; break; }
                st_link_xz(&g_px, &g_pz);
                g_t0 = SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); g_t0frames = g_frames;
                push("assist walk_y 1"); push("run 45"); push("assist walk_y 0"); push("assist walk_x 1"); push("run 45"); push("assist walk_x 0"); push("run 10");
                g_sub = 1; break;
            } else {
                double t = SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency() - g_t0;
                g_fps_measured = t > 0 ? (double)(g_frames - g_t0frames) / t : 0;
                float x = g_px, z = g_pz; st_link_xz(&x, &z);
                float d = hypotf(x - g_px, z - g_pz);
                shot("3-walk.png");
                done(d > 0.5f ? 1 : 2, "moved %.1f units", d);
            }
            break;
        case 3:   /* sword, spin and roll */
            if (g_sub == 0) {
                begin("Sword slash, spin attack and roll", 600);
                press("slash", 40); press("spin", 60); press("roll", 60);
                g_sub = 1; break;
            }
            shot("4-sword.png");
            done(gs_mode() == GS_ADVENTURE ? 1 : 2, "still playing afterwards: %s", gs_mode() == GS_ADVENTURE ? "yes" : "no");
            break;
        case 4:   /* the Menu bar (touch-screen UI 6) opens and closes */
            if (g_sub == 0) {
                begin("Opens and closes the Menu", 900);
                if (gs_mode() != GS_ADVENTURE) { done(3, "not in play"); break; }
                if (gs_is_train()) { done(3, "on the train (the Menu is checked on foot)"); break; }
                if (!g_t0frames) { g_t0 = SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); g_t0frames = g_frames; }
                press("menu", 80); g_sub = 1; break;
            }
            if (g_sub == 1) { shot("5-menu.png"); g_sub = gs_ui_mode() == 6 ? 2 : 3; press("menu", 80); break; }
            if (g_sub == 2 && gs_ui_mode() != 1 && g_frames < g_deadline) { push("run 20"); break; }
            if (!g_fps_measured) {   /* (no walk: the speed is measured over the Menu instead) */
                double t = SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency() - g_t0;
                g_fps_measured = t > 0 ? (double)(g_frames - g_t0frames) / t : 0;
            }
            done(g_sub == 2 && gs_ui_mode() == 1 ? 1 : 2, g_sub == 2 ? (gs_ui_mode() == 1 ? "opened and closed" : "didn't close") : "didn't open");
            break;
        case 5: g_phase++; break;
        case 6:
            begin("Runs at full speed", 10);
            done(g_fps_measured >= 57 ? 1 : g_fps_measured > 0 ? 2 : 3, g_fps_measured > 0 ? "%.0f frames per second in play (60 is full speed)" : "not measured (on the train)", g_fps_measured);
            break;
        case 7:
            if (g_sub == 0) {
                if (!g_have_save || gs_mode() != GS_ADVENTURE) { g_phase = 8; break; }
                begin("Saves and loads a save state (slot 10)", 600); push("state save 10"); push("run 30"); push("state load 10"); push("run 30"); g_sub = 1; break;
            }
            shot("7-state.png");
            done(gs_mode() == GS_ADVENTURE ? 1 : 2, "the game went on after loading it");
            break;
        default:
            report();
            return NULL;
        }
    }
}

/* the next command for control.c; NULL ends the run (the game then closes) */
const char *selftest_line(void) {
    static char line[160];
    if (!g_game_ph) return st_line(line, sizeof line);
    for (;;) {
        if (g_qi < g_qn) { snprintf(line, sizeof line, "%s", g_q[g_qi++]); return line; }
        g_qi = g_qn = 0;
        switch (g_phase) {
        case 0:   /* boot: tap through the intro and the title until the file screen */
            if (g_cur < 0 || g_step[g_cur].result) begin("Starts and reaches the file screen", 6000);
            if (gs_mode() == GS_FILESELECT) { push("run 90"); shot("1-files.png"); done(1, "after %llu frames", (unsigned long long)g_frames); break; }
            if (g_frames > g_deadline) { shot("1-files.png"); done(2, "never reached the file screen"); g_phase = 99; break; }
            push("run 52"); tap(128, 96, 0);
            break;
        case 1:   /* load file 1 */
            if (g_sub == 0) {
                begin("Loads file 1 of your save (a copy)", 3000);
                if (!g_have_save) { done(3, "no save file next to the game yet: play a little, save, and run this again"); g_phase = 7; break; }
                tap(128, 63, 90); tap(210, 170, 140); tap(128, 81, 30); g_sub = 1; break;
            }
            if (in_control()) { g_sub++; if (g_sub > 30) { shot("2-field.png"); done(1, "%s %s", gs_is_train() ? "on the train in" : "in", gs_course()); break; } push("run 8"); break; }
            if (g_frames > g_deadline) { shot("2-field.png"); done(2, "no control of Link (%s, mode %d)", gs_course(), gs_mode()); g_phase = 7; break; }
            if (gs_msg_halted()) tap(128, 170, 12); else push("run 8");
            break;
        case 2:   /* walk */
            if (g_sub == 0) {
                begin("Walks with the stick", 600);
                g_px = q12f(rd32(0x027E0F94)); g_pz = q12f(rd32(0x027E0F9C));
                g_t0 = SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); g_t0frames = g_frames;
                push("assist walk_y 1"); push("run 45"); push("assist walk_y 0"); push("assist walk_x 1"); push("run 45"); push("assist walk_x 0"); push("run 10");
                g_sub = 1; break;
            } else {
                double t = SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency() - g_t0;
                g_fps_measured = t > 0 ? (double)(g_frames - g_t0frames) / t : 0;
                float d = hypotf(q12f(rd32(0x027E0F94)) - g_px, q12f(rd32(0x027E0F9C)) - g_pz);
                shot("3-walk.png");
                done(d > 0.5f ? 1 : 2, "moved %.1f units", d);
            }
            break;
        case 3:   /* sword and roll */
            if (g_sub == 0) {
                begin("Sword slash, spin attack and roll", 600);
                push("assist slash 1"); push("run 3"); push("assist slash 0"); push("run 40");
                push("assist spin 1"); push("run 3"); push("assist spin 0"); push("run 60");
                push("assist roll 1"); push("run 3"); push("assist roll 0"); push("run 60");
                g_sub = 1; break;
            }
            shot("4-sword.png");
            done(gs_mode() == GS_ADVENTURE ? 1 : 2, "still playing afterwards: %s", gs_mode() == GS_ADVENTURE ? "yes" : "no");
            break;
        case 4:   /* the Menu */
            if (g_sub == 0) { begin("Opens and closes the Menu", 900); push("assist menu 1"); push("run 3"); push("assist menu 0"); push("run 70"); g_sub = 1; break; }
            if (g_sub == 1) {
                shot("5-menu.png");
                g_sub = assist_nav_active() ? 2 : 3;   /* the Menu bar is up: menu focus is on */
                push("assist roll 1"); push("run 3"); push("assist roll 0"); push("run 70");
                push("assist roll 1"); push("run 3"); push("assist roll 0"); push("run 70");
                break;
            }
            done(g_sub == 2 && !assist_nav_active() ? 1 : 2, g_sub == 2 ? (!assist_nav_active() ? "opened and closed" : "didn't close") : "didn't open");
            break;
        case 5:   /* (the map: opened by the Map button in play; its check is left to the test harness) */
            g_phase++;
            break;
        case 6:   /* speed */
            begin("Runs at full speed", 10);
            done(g_fps_measured >= 57 ? 1 : 2, "%.0f frames per second while walking (60 is full speed)", g_fps_measured);
            break;
        case 7:   /* save state round trip */
            if (g_sub == 0) {
                if (!g_have_save || gs_mode() != GS_ADVENTURE) { g_phase = 8; break; }
                begin("Saves and loads a save state (slot 10)", 600); push("state save 10"); push("run 30"); push("state load 10"); push("run 30"); g_sub = 1; break;
            }
            shot("7-state.png");
            done(gs_mode() == GS_ADVENTURE ? 1 : 2, "the game went on after loading it");
            break;
        default:
            report();
            return NULL;
        }
    }
}

/* main.c: --selftest. The run's save: a copy of yours in selftest/ (your own is never written) */
void selftest_setup(char *save, size_t n) {
    g_selftest = 1;
    snprintf(g_selftest_dir, sizeof g_selftest_dir, "%sselftest/", exe_dir());
#ifdef _WIN32
    CreateDirectoryA(g_selftest_dir, NULL);
#else
    { char c[1100]; snprintf(c, sizeof c, "mkdir -p '%s'", g_selftest_dir); if (system(c)) {} }
#endif
    char copy[1100]; snprintf(copy, sizeof copy, "%srun.sav", g_selftest_dir);
    if (save && !strcmp(save, copy)) {   /* already the run's copy (the other revision's program was started with it) */
        FILE *in = fopen(copy, "rb"); g_have_save = 0;
        if (in) { int c; while ((c = fgetc(in)) != EOF) if (c != 0xFF && c != 0) { g_have_save = 1; break; } fclose(in); }
        return;
    }
    FILE *in = save && save[0] ? fopen(save, "rb") : NULL, *out = fopen(copy, "wb");
    g_have_save = 0;
    if (in && out) {
        static unsigned char b[(1 << 20) + 0x10000]; size_t k = fread(b, 1, sizeof b, in);   /* (a 1 MiB save in a .duc is 500 bytes more: the whole file, as ipc_card.c reads it) */
        fwrite(b, 1, k, out);
        for (size_t i = 0; i < k; i++) if (b[i] != 0xFF && b[i] != 0) { g_have_save = 1; break; }
    }
    if (in) fclose(in);
    if (out) fclose(out);
    if (save) snprintf(save, n, "%s", copy);
}

/* ---- Report a bug (Settings > Game) --------------------------------------------------------------------------------
 * One text file with what a bug report needs, written next to the save as bug-report-<date>.txt: the version, which
 * ROM (its game code, revision and SHA-1, never the ROM itself), the computer and graphics card, the settings (paths
 * left out: they name the player's folders), the end of the program's log (st-native.log) and of the frame-time log
 * (perf-log.txt: where each stretch of play's time went). Then the folder opens, and the GitHub "new issue" page with
 * a short summary filled in, so the player only describes what happened and drags the file in. Nothing is sent by
 * the program itself. (Phantom Tracks has the same; asked for 2026-12-19.) */
static void sha1_block(u32 h[5], const u8 *p) {
    u32 w[80];
    for (int i = 0; i < 16; i++) w[i] = (u32)p[4 * i] << 24 | (u32)p[4 * i + 1] << 16 | (u32)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) { u32 v = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = v << 1 | v >> 31; }
    u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        u32 f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        u32 t = (a << 5 | a >> 27) + f + e + k + w[i];
        e = d; d = c; c = b << 30 | b >> 2; b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
static void sha1_hex(const u8 *data, u64 n, char out[41]) {
    u32 h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    u64 i = 0;
    for (; i + 64 <= n; i += 64) sha1_block(h, data + i);
    u8 last[128] = {0}; u64 rem = n - i;
    memcpy(last, data + i, (size_t)rem); last[rem] = 0x80;
    int blocks = rem + 9 > 64 ? 2 : 1; u64 bits = n * 8;
    for (int k = 0; k < 8; k++) last[blocks * 64 - 1 - k] = (u8)(bits >> (8 * k));
    for (int b = 0; b < blocks; b++) sha1_block(h, last + 64 * b);
    for (int k = 0; k < 5; k++) snprintf(out + 8 * k, 9, "%08x", h[k]);
}
/* the first place in [p, end) where needle (n bytes) starts; on Windows letters match in any case */
static const char *find_ci(const char *p, const char *end, const char *needle, size_t n) {
    for (; p + n <= end; p++) {
        size_t k = 0;
        for (; k < n; k++) {
            char a = p[k], b = needle[k];
#ifdef _WIN32
            if (a >= 'A' && a <= 'Z') a += 32; if (b >= 'A' && b <= 'Z') b += 32;
            if (a == '/') a = '\\'; if (b == '/') b = '\\';
#endif
            if (a != b) break;
        }
        if (k == n) return p;
    }
    return NULL;
}
/* a string inside single quotes for the shell: each ' becomes '\'' */
static void sh_quote(char *d, size_t n, const char *s) {
    size_t k = 0; if (n < 3) { if (n) d[0] = 0; return; }
    d[k++] = '\'';
    for (; *s && k + 6 < n; s++) {
        if (*s == '\'') { memcpy(d + k, "'\\''", 4); k += 4; } else d[k++] = *s;
    }
    d[k++] = '\''; d[k] = 0;
}
/* the last `lines` lines of a file into f, under a heading */
static void tail_into(FILE *f, const char *title, const char *path, int lines) {
    const char *base = path, *q;   /* (the file's name only: its folder would name the player) */
    for (q = path; *q; q++) if (*q == '/' || *q == '\\') base = q + 1;
    fprintf(f, "\n==== %s (%s, the last %d lines) ====\n", title, base, lines);
    FILE *in = fopen(path, "rb");
    if (!in) { fprintf(f, "(not there)\n"); return; }
    fseek(in, 0, SEEK_END); long sz = ftell(in);
    if (sz < 0) { fclose(in); fprintf(f, "(not readable)\n"); return; }
    long from = sz > 512 * 1024 ? sz - 512 * 1024 : 0;
    fseek(in, from, SEEK_SET);
    char *buf = malloc((size_t)(sz - from) + 1);
    size_t got = buf ? fread(buf, 1, (size_t)(sz - from), in) : 0;
    fclose(in);
    if (!buf) return;
    buf[got] = 0;
    long k = (long)got, nl = 0;
    while (k > 0 && nl <= lines) { k--; if (buf[k] == '\n') nl++; }
    if (k > 0) k++;
    {   /* (the player's home folder, which names them, is written as ~; fwrite: no new imports, which would move the
         * states' memory) */
#ifdef _WIN32
        const char *home = getenv("USERPROFILE"), *user = getenv("USERNAME");
#else
        const char *home = getenv("HOME"), *user = getenv("USER");
#endif
        /* the home folder becomes "~" and the user's name "(user)" wherever else it shows (another drive, /media/<user>);
         * Windows' names are matched in any case */
        size_t hl = home ? strlen(home) : 0, ul = user ? strlen(user) : 0;
        const char *p = buf + k, *end = buf + got;
        while (p < end) {
            const char *h = hl >= 3 ? find_ci(p, end, home, hl) : NULL, *u = ul >= 3 ? find_ci(p, end, user, ul) : NULL;
            const char *m = h && (!u || h <= u) ? h : u;
            if (!m) { fwrite(p, 1, (size_t)(end - p), f); break; }
            fwrite(p, 1, (size_t)(m - p), f);
            if (m == h) { fwrite("~", 1, 1, f); p = h + hl; } else { fwrite("(user)", 1, 6, f); p = u + ul; }
        }
    }
    if (got && buf[got - 1] != '\n') fputc('\n', f);
    free(buf);
}
static void url_add(char *u, size_t n, const char *s) {   /* percent-encoded, as a URL's query wants */
    size_t k = strlen(u);
    for (; *s && k + 4 < n; s++) {
        u8 c = (u8)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') u[k++] = (char)c;
        else { snprintf(u + k, n - k, "%%%02X", c); k += 3; }
    }
    u[k] = 0;
}
int bug_report(char *msg, size_t n) {
    const char *gl3d_info(void), *save_dir(void), *exe_dir(void);
    int language_ds(void);
    char when[32], whenf[32]; time_t t = time(NULL); struct tm *tm = localtime(&t);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M", tm); strftime(whenf, sizeof whenf, "%Y%m%d-%H%M%S", tm);
    char path[1200]; snprintf(path, sizeof path, "%sbug-report-%s.txt", save_dir(), whenf);
    FILE *f = fopen(path, "w");
    if (!f) { snprintf(msg, n, "Couldn't write the bug report next to the save"); return 0; }
    char sha[41] = "?"; if (g_rom && g_rom_size) sha1_hex(g_rom, g_rom_size, sha);
    char code[5] = "????"; int rev = -1;
    if (g_rom && g_rom_size >= 0x20) { memcpy(code, g_rom + 0xC, 4); rev = g_rom[0x1E]; }
    char os[96] = "?";
#ifdef _WIN32
    {   typedef LONG (WINAPI *Fn)(OSVERSIONINFOW *);
        HMODULE nt = GetModuleHandleA("ntdll.dll"); Fn fn = nt ? (Fn)(void *)GetProcAddress(nt, "RtlGetVersion") : NULL;
        OSVERSIONINFOW v; memset(&v, 0, sizeof v); v.dwOSVersionInfoSize = sizeof v;
        if (fn && !fn(&v)) snprintf(os, sizeof os, "Windows %lu.%lu build %lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
        else snprintf(os, sizeof os, "Windows"); }
#else
    {   FILE *r = fopen("/etc/os-release", "r"); char ln[160];
        snprintf(os, sizeof os, "Linux");
        while (r && fgets(ln, sizeof ln, r)) if (!strncmp(ln, "PRETTY_NAME=", 12)) { char *e = strchr(ln, '\n'); if (e) *e = 0; char *v = ln + 12; if (*v == '"') { v++; e = strchr(v, '"'); if (e) *e = 0; } snprintf(os, sizeof os, "%s", v); }
        if (r) fclose(r); }
#endif
    fprintf(f, "%s bug report, %s\n\n", GAME_PRODUCT, when);
    fprintf(f, "Version:   %s\n", ph_version());
    fprintf(f, "ROM:       %.4s revision %d, SHA-1 %s (the ROM itself is never included)\n", code, rev, sha);
    { const char *language_folder(void); fprintf(f, "Language:  %s\n", language_folder()); }
    {   void cpu_name(char *out, size_t n); char cpu[64] = "?"; cpu_name(cpu, sizeof cpu);
        fprintf(f, "System:    %s, %s\n", os, cpu); }
    fprintf(f, "Graphics:  %s\n", gl3d_info());
    fprintf(f, "Where:     %s (frame %llu)\n", gs_course(), (unsigned long long)g_frames);
    {   /* the settings, as in settings.ini, without the lines that name the player's folders */
        char sp[1200]; snprintf(sp, sizeof sp, "%ssettings.ini", exe_dir());
        FILE *in = fopen(sp, "r"); char ln[600];
        fprintf(f, "\n==== settings.ini (folders left out) ====\n");
        if (!in) fprintf(f, "(not there)\n");
        while (in && fgets(ln, sizeof ln, in)) {
            char *eq = strchr(ln, '='); const char *val = eq ? eq + 1 : ln;   /* (only values that look like paths: "16:9" stays) */
            if (strchr(val, '/') || strchr(val, '\\') || strstr(val, ":\\") || strstr(val, ":/")) { if (eq) { eq[1] = 0; fprintf(f, "%s (a folder)\n", ln); } continue; }
            if (!strncmp(ln, "microphone_device", 17)) { if (eq) { eq[1] = 0; fprintf(f, "%s (a device)\n", ln); } continue; }   /* (its name can name the player) */
            fwrite(ln, 1, strlen(ln), f);
        }
        if (in) fclose(in);
    }
    {   char lp[1200]; snprintf(lp, sizeof lp, "%s" GAME_LOG_FILE, exe_dir()); fflush(stderr); tail_into(f, "the program's log", lp, 300); }
    {   char pp[1200]; snprintf(pp, sizeof pp, "%sperf-log.txt", save_dir()); tail_into(f, "frame times", pp, 120); }
    fclose(f);
    {   const char *b0 = strrchr(path, '/'), *b1 = strrchr(path, '\\'); if (b1 > b0) b0 = b1;   /* (the name only: the log */
        fprintf(stderr, "[report] a bug report: %s (next to the save)\n", b0 ? b0 + 1 : path); }   /* goes into reports) */
    /* GitHub's bug form (.github/ISSUE_TEMPLATE/bug_report.yml), its fields filled in by name (blank issues are off
     * there, so the form's own link); the file holds the rest */
    char url[2400] = "https://github.com/" GAME_REPO "/issues/new?template=bug_report.yml&title=", fld[600];
    url_add(url, sizeof url, "Bug: (what happened)");
    { size_t k = strlen(url); snprintf(url + k, sizeof url - k, "&version="); } url_add(url, sizeof url, ph_version());
    snprintf(fld, sizeof fld, "%s", gl3d_info());
    { size_t k = strlen(url); snprintf(url + k, sizeof url - k, "&hardware="); } url_add(url, sizeof url, fld);
    snprintf(fld, sizeof fld, "bug-report-%s.txt (Settings > Game > Report a bug) is in the folder that just opened: drag it into this box. "
                              "%.4s revision %d, %s.", whenf, code, rev, os);
    { size_t k = strlen(url); snprintf(url + k, sizeof url - k, "&files="); } url_add(url, sizeof url, fld);
    fprintf(stderr, "[report] the bug form: %s\n", url);
#ifdef _WIN32
    {   char sel[1300]; snprintf(sel, sizeof sel, "/select,\"%s\"", path);
        for (char *q = sel; *q; q++) if (*q == '/' && q != sel) *q = '\\';
        ShellExecuteA(NULL, "open", "explorer.exe", sel, NULL, SW_SHOWNORMAL);
        if (!getenv("PH_NO_BROWSER")) ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL); }
#else
    if (!getenv("PH_NO_BROWSER")) {
        char cmd[3200], q[2600];   /* (quoted for the shell: a folder may be named with ' or ;) */
        sh_quote(q, sizeof q, url); snprintf(cmd, sizeof cmd, "xdg-open %s >/dev/null 2>&1 &", q); if (system(cmd)) {}
        sh_quote(q, sizeof q, save_dir()[0] ? save_dir() : "."); snprintf(cmd, sizeof cmd, "xdg-open %s >/dev/null 2>&1 &", q); if (system(cmd)) {}
    }
#endif
    const char *b = strrchr(path, '/'), *b2 = strrchr(path, '\\'); if (b2 > b) b = b2;
    snprintf(msg, n, "Bug report saved: %s", b ? b + 1 : path);
    return 1;
}
