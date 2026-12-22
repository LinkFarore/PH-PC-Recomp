/* The in-game updater (Windows): asks GitHub for the newest release of the port, and on the
 * player's word downloads its Windows zip and puts the new files next to the running exe.
 *
 *  - check:   GET https://api.github.com/repos/<UPDATE_REPO>/releases/latest (WinHTTP), read
 *             "tag_name" ("v0.9.1") and the asset whose name ends in "-windows-x64.zip".
 *  - install: download that zip, read it (stored or deflate entries; stb_image's inflate),
 *             write every file into the exe's folder. The running exe can't be overwritten but
 *             can be renamed: the exe -> <exe>.old, then the new one is written
 *             (the .old file is removed at the next start). The player's own files are never
 *             touched: settings.ini, saves (*.sav, *.bak), states/, textures/, screenshots/,
 *             the logs. Then the game restarts (program_restart).
 *  Everything runs on a thread of its own; the menu shows update_status().
 *  PH_UPDATE_API=<url> points the check elsewhere (tests: a local fake release, http allowed).
 *  Other systems: the check works the same through SDL? No: only Windows has it; the menu says
 *  where to download instead. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <SDL2/SDL.h>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif
#include "settings.h"
#include "game_names.h"

#ifndef PH_VERSION
#define PH_VERSION "dev"
#endif
#define UPDATE_REPO GAME_REPO   /* game_names.h */

const char *ph_version(void) { return PH_VERSION; }

enum { U_IDLE, U_CHECKING, U_LATEST, U_AVAILABLE, U_DOWNLOADING, U_INSTALLED, U_ERROR, U_NONE, U_LAUNCHER };
static volatile int g_ust = U_IDLE;
/* Started by RecompLauncher (it sets RECOMPLAUNCHER=1 for every game it starts): the launcher installs each release
 * itself, and a game that replaces its own files under it is against its rules, so the game neither checks nor
 * updates itself then (the menu says the launcher does it). */
static int under_launcher(void) { const char *v = getenv("RECOMPLAUNCHER"); return v && !strcmp(v, "1"); }
static char g_tag[32], g_asset[512], g_err[160];
static volatile int g_pct;
static SDL_Thread *g_th;

/* "v1.2.3" vs "1.2.10": >0 when a is newer */
static int vercmp(const char *a, const char *b) {
    while (*a && !isdigit((unsigned char)*a)) a++;
    while (*b && !isdigit((unsigned char)*b)) b++;
    for (int i = 0; i < 4; i++) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x > y ? 1 : -1;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}

#ifdef _WIN32
/* one GET; the body in a malloc'd buffer (redirects followed: GitHub's asset links redirect) */
static char *http_get(const char *url, size_t *len, int progress) {
    wchar_t wurl[1024]; MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 1024);
    URL_COMPONENTS uc; memset(&uc, 0, sizeof uc); uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[1024]; uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) { snprintf(g_err, sizeof g_err, "bad address"); return NULL; }
    HINTERNET s = WinHttpOpen(L"" GAME_EXE "-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"" GAME_EXE "-updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    char *buf = NULL; size_t n = 0, cap = 0; DWORD code = 0, sz = sizeof code;
    if (r && WinHttpSendRequest(r, L"Accept: application/vnd.github+json, application/octet-stream\r\n", (DWORD)-1L, NULL, 0, 0, 0) &&
        WinHttpReceiveResponse(r, NULL)) {
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        DWORD total = 0; sz = sizeof total;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &total, &sz, WINHTTP_NO_HEADER_INDEX);
        for (;;) {
            DWORD avail = 0, got = 0;
            if (!WinHttpQueryDataAvailable(r, &avail) || !avail) break;
            if (n + avail + 1 > cap) { cap = (n + avail + 1) * 2; char *nb = realloc(buf, cap); if (!nb) { free(buf); buf = NULL; break; } buf = nb; }
            if (!WinHttpReadData(r, buf + n, avail, &got) || !got) break;
            n += got;
            if (progress && total) g_pct = (int)(n * 100 / total);
        }
    } else snprintf(g_err, sizeof g_err, "no connection to %ls (error %lu)", host, (unsigned long)GetLastError());
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    if (buf && code != 200) { snprintf(g_err, sizeof g_err, "the server answered %lu", (unsigned long)code); free(buf); buf = NULL; }
    if (buf) { buf[n] = 0; *len = n; }
    return buf;
}
#endif

/* "key": "value" after a given point of a JSON text (enough for GitHub's release record) */
static const char *json_str(const char *j, const char *key, char *out, size_t n) {
    char pat[64]; snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(j, pat);
    if (!p) return NULL;
    p = strchr(p + strlen(pat), ':'); if (!p) return NULL;
    p++; while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return NULL;
    p++; size_t k = 0;
    while (*p && *p != '"' && k + 1 < n) { if (*p == '\\' && p[1]) p++; out[k++] = *p++; }
    out[k] = 0;
    return p;
}

static int do_check(void) {
#ifdef _WIN32
    const char *api = getenv("PH_UPDATE_API");
    char url[512]; snprintf(url, sizeof url, "%s", api && *api ? api : "https://api.github.com/repos/" UPDATE_REPO "/releases/latest");
    size_t n; char *j = http_get(url, &n, 0);
    if (!j) return U_ERROR;
    g_tag[0] = g_asset[0] = 0;
    json_str(j, "tag_name", g_tag, sizeof g_tag);
    for (const char *p = j; (p = strstr(p, "\"browser_download_url\"")); p++) {
        char u[512];
        if (json_str(p, "browser_download_url", u, sizeof u)) {
            size_t l = strlen(u);
            if (l > 16 && !strcmp(u + l - 16, "-windows-x64.zip")) { snprintf(g_asset, sizeof g_asset, "%s", u); break; }
        }
    }
    free(j);
    if (!g_tag[0]) { snprintf(g_err, sizeof g_err, "no release found"); return U_ERROR; }
    if (vercmp(g_tag, PH_VERSION) <= 0) return U_LATEST;
    if (!g_asset[0]) { snprintf(g_err, sizeof g_err, "%s has no Windows download", g_tag); return U_ERROR; }
    return U_AVAILABLE;
#else
    snprintf(g_err, sizeof g_err, "updates here: github.com/" UPDATE_REPO "/releases");
    return U_NONE;
#endif
}

#ifdef _WIN32
char *stbi_zlib_decode_noheader_malloc(const char *buffer, int len, int *outlen);
static int keep_players(const char *name) {   /* the player's own files: never replaced */
    static const char *keep[] = {"settings.ini", "states/", "states-2/", "states-3/", "textures/", "screenshots/", GAME_LOG_FILE,
                                 "input-log.txt", "pointer-log.txt", "perf-log.txt", "save-log.txt"};
    for (unsigned i = 0; i < sizeof keep / sizeof keep[0]; i++) if (!strncmp(name, keep[i], strlen(keep[i]))) return 1;
    size_t l = strlen(name);
    return (l > 4 && (!strcmp(name + l - 4, ".sav") || !strcmp(name + l - 4, ".bak") || !strcmp(name + l - 4, ".dsv"))) ||
           !strncmp(name, "crash-", 6);
}
static void make_dirs_for(const char *path) {
    char d[1024]; snprintf(d, sizeof d, "%s", path);
    for (char *p = d; *p; p++) if (*p == '/' || *p == '\\') { char c = *p; *p = 0; CreateDirectoryA(d, NULL); *p = c; }
}
static int install_zip(const unsigned char *z, size_t n) {
    /* the end of the central directory */
    size_t e = n >= 22 ? n - 22 : 0;
    while (e > 0 && !(z[e] == 'P' && z[e + 1] == 'K' && z[e + 2] == 5 && z[e + 3] == 6)) e--;
    if (z[e] != 'P') { snprintf(g_err, sizeof g_err, "the download isn't a zip"); return 0; }
    unsigned cnt = z[e + 10] | z[e + 11] << 8;
    size_t cd = z[e + 16] | z[e + 17] << 8 | z[e + 18] << 16 | (size_t)z[e + 19] << 24;
    /* a top folder that every entry shares ("PH-PC-Recomp-v0.9.1/") is dropped */
    char prefix[256] = ""; int same = 1;
    for (int pass = 0; pass < 2; pass++) {
        size_t p = cd;
        for (unsigned i = 0; i < cnt; i++) {
            if (p + 46 > n || memcmp(z + p, "PK\1\2", 4)) { snprintf(g_err, sizeof g_err, "the zip is damaged"); return 0; }
            unsigned meth = z[p + 10] | z[p + 11] << 8, nl = z[p + 28] | z[p + 29] << 8, xl = z[p + 30] | z[p + 31] << 8, cl = z[p + 32] | z[p + 33] << 8;
            size_t csz = z[p + 20] | z[p + 21] << 8 | z[p + 22] << 16 | (size_t)z[p + 23] << 24;
            size_t usz = z[p + 24] | z[p + 25] << 8 | z[p + 26] << 16 | (size_t)z[p + 27] << 24;
            size_t lo = z[p + 42] | z[p + 43] << 8 | z[p + 44] << 16 | (size_t)z[p + 45] << 24;
            char name[512]; if (nl >= sizeof name) nl = sizeof name - 1;
            memcpy(name, z + p + 46, nl); name[nl] = 0;
            for (char *q = name; *q; q++) if (*q == '\\') *q = '/';
            p += 46 + nl + xl + cl;
            if (pass == 0) {
                char *sl = strchr(name, '/');
                if (!sl) same = 0;
                else if (!prefix[0]) { size_t k = (size_t)(sl - name) + 1; if (k < sizeof prefix) { memcpy(prefix, name, k); prefix[k] = 0; } }
                else if (strncmp(name, prefix, strlen(prefix))) same = 0;
                continue;
            }
            const char *rel = same && prefix[0] ? name + strlen(prefix) : name;
            if (!*rel || rel[strlen(rel) - 1] == '/' || strstr(rel, "..") || keep_players(rel)) continue;
            if (lo + 30 > n) continue;
            size_t data = lo + 30 + (z[lo + 26] | z[lo + 27] << 8) + (z[lo + 28] | z[lo + 29] << 8);
            if (data + csz > n) { snprintf(g_err, sizeof g_err, "the zip is damaged"); return 0; }
            char *out = NULL; int olen = 0;
            if (meth == 0) { out = malloc(csz ? csz : 1); if (out) memcpy(out, z + data, csz); olen = (int)csz; }
            else if (meth == 8) out = stbi_zlib_decode_noheader_malloc((const char *)z + data, (int)csz, &olen);
            if (!out || (size_t)olen != usz) { free(out); snprintf(g_err, sizeof g_err, "couldn't unpack %s", rel); return 0; }
            char dst[1024]; snprintf(dst, sizeof dst, "%s%s", exe_dir(), rel);
            for (char *q = dst; *q; q++) if (*q == '/') *q = '\\';
            make_dirs_for(dst);
            size_t l = strlen(rel);
            if (l > 4 && (!_stricmp(rel + l - 4, ".exe") || !_stricmp(rel + l - 4, ".dll"))) {   /* in use: move it aside first */
                char old[1100]; snprintf(old, sizeof old, "%s.old", dst);
                DeleteFileA(old); MoveFileA(dst, old);
            }
            FILE *f = fopen(dst, "wb");
            int ok = f && fwrite(out, 1, (size_t)olen, f) == (size_t)olen;
            if (f) fclose(f);
            free(out);
            if (!ok) { snprintf(g_err, sizeof g_err, "couldn't write %s", rel); return 0; }
        }
    }
    return 1;
}
#endif

static int update_thread(void *arg) {
    int install = arg != NULL;
    int st = do_check();
    if (!install || st != U_AVAILABLE) { g_ust = st; return 0; }
#ifdef _WIN32
    g_ust = U_DOWNLOADING; g_pct = 0;
    size_t n; char *z = http_get(g_asset, &n, 1);
    if (!z) { g_ust = U_ERROR; return 0; }
    int ok = install_zip((const unsigned char *)z, n);
    free(z);
    g_ust = ok ? U_INSTALLED : U_ERROR;
#endif
    return 0;
}
static void start(int install) {
    if (under_launcher()) { g_ust = U_LAUNCHER; return; }
    if (g_ust == U_CHECKING || g_ust == U_DOWNLOADING) return;
    if (g_th) { SDL_WaitThread(g_th, NULL); g_th = NULL; }
    g_ust = install ? U_DOWNLOADING : U_CHECKING; g_err[0] = 0;
    g_th = SDL_CreateThread(update_thread, "update", install ? (void *)1 : NULL);
    if (!g_th) { g_ust = U_ERROR; snprintf(g_err, sizeof g_err, "couldn't start"); }
}
void update_check(void) { start(0); }
void update_install(void) { start(1); }
int update_state(void) { return g_ust; }
int update_ready(void) { return g_ust == U_INSTALLED; }
/* a line for the menu */
const char *update_status(void) {
    static char b[200];
    switch (g_ust) {
    case U_IDLE: return under_launcher() ? "RecompLauncher keeps the game up to date" : "Check now";
    case U_CHECKING: return "Checking...";
    case U_LATEST: snprintf(b, sizeof b, "Up to date (%s)", PH_VERSION); return b;
    case U_AVAILABLE: snprintf(b, sizeof b, "Install %s", g_tag); return b;
    case U_DOWNLOADING: snprintf(b, sizeof b, "Downloading %s... %d%%", g_tag, g_pct); return b;
    case U_INSTALLED: snprintf(b, sizeof b, "%s installed: Enter restarts", g_tag); return b;
    case U_NONE: return "Download new versions from GitHub";
    case U_LAUNCHER: return "RecompLauncher keeps the game up to date";
    default: snprintf(b, sizeof b, "Couldn't: %s", g_err); return b;
    }
}
/* at start: the old exe left by an update goes; a quiet check when the setting allows */
void update_startup(void) {
#ifdef _WIN32
    char p[1100];
    {   /* every *.old an update left (the exe or exes, SDL2.dll) */
        WIN32_FIND_DATAA fd; snprintf(p, sizeof p, "%s*.old", exe_dir());
        HANDLE h = FindFirstFileA(p, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do { char q[1400]; snprintf(q, sizeof q, "%s%s", exe_dir(), fd.cFileName); DeleteFileA(q); } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    {   /* unicorn.dll: the CPU library up to ST 0.9.1 / PH 0.9.6; the program no longer loads it, and an update leaves it behind */
        snprintf(p, sizeof p, "%sunicorn.dll", exe_dir());
        if (DeleteFileA(p)) fprintf(stderr, "removed unicorn.dll (no longer needed)\n");
    }
    extern int g_control;
    if (!g_control && !under_launcher() && setting_int("check_for_updates", 1)) update_check();
#endif
}
