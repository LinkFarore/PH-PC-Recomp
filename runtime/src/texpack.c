/* Texture packs: the game's 3D textures replaced by pictures in the "textures" folder
 * next to the program, found by a hash of the texture's data and palette (so a
 * replacement follows the texture wherever it is in VRAM), and an optional dump of
 * every texture the game draws (textures/dump/<hash>.png) to start a pack from.
 * A replacement may be larger than the original (2x, 4x ...): it is sampled at its
 * own resolution, which is what the high-resolution 3D view shows. */
#ifdef _WIN32
#include <windows.h>   /* before rt.h: arm.h defines a macro named R */
#include <direct.h>
#endif
#include <dirent.h>
#include <sys/stat.h>
#include "rt.h"
#include "settings.h"
#include "texpack.h"
#include <math.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_THREAD_LOCALS   /* (MinGW emulates them: slow, and nothing here needs them) */
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "../third_party/stb_image.h"

int g_tex_packs = 1, g_tex_dump;

#define NSLOT 8192   /* open addressing on the hash */
typedef struct { u64 hash; int state; TexRepl r; } Slot;   /* state: 0 empty, 1 file exists (not loaded), 2 loaded, 3 failed */
static Slot g_slot[NSLOT];
static int g_scanned, g_count;
static u64 g_dumped[NSLOT]; static int g_ndumped;

static Slot *slot(u64 h, int make) {
    for (u32 i = (u32)(h * 0x9E3779B97F4A7C15ull >> 51) & (NSLOT - 1), n = 0; n < NSLOT; i = (i + 1) & (NSLOT - 1), n++) {
        if (g_slot[i].state && g_slot[i].hash == h) return &g_slot[i];
        if (!g_slot[i].state) { if (!make) return NULL; g_slot[i].hash = h; return &g_slot[i]; }
    }
    return NULL;
}
static void scan(void) {
    g_scanned = 1;
    extern int g_control;
    if (g_control && !getenv("PH_TEXTURES")) return;
    char dir[1200];
    const char *e = getenv("PH_TEXTURES");
    if (e) snprintf(dir, sizeof dir, "%s", e); else snprintf(dir, sizeof dir, "%stextures", exe_dir());
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        const char *n = de->d_name;
        if (strlen(n) != 20 || strcasecmp(n + 16, ".png")) continue;
        u64 h = strtoull(n, NULL, 16);
        Slot *s = slot(h, 1);
        if (s && !s->state) { s->state = 1; g_count++; }
    }
    closedir(d);
    if (g_count) LOG(0, "texture pack: %d replacement textures in %s\n", g_count, dir);
}
/* BUILT-IN REPLACEMENTS: textures the port draws itself (nothing from the game's
 * files). The "RUB!" bubble (frozen in ice, gels stuck to Link: the DS asks for the
 * stylus rubbed over him; here the stick shaken left and right, or the walk keys)
 * is three textures: the speech bubble, a sheet with the arrows and the "RUB!" label,
 * and the stylus. The label sheet and the stylus are drawn anew at 4x: the same
 * arrows over "SHAKE!", and a thumbstick (controller prompts) or an arrow key
 * (keyboard prompts) in the stylus's place, sliding as it did. */
#define H_RUB_LABEL 0x82fd5ff86f8c9913ull   /* 64x64: arrows (y 11-25), RUB! (y 43-58) */
#define H_RUB_PEN   0xb9a075e5ca9b96fcull   /* 32x64: the stylus (x 6-26, y 10-54) */
static const u8 k_glyph[][7] = {   /* 5x7, rows top first, bit 4 = left */
    ['S' - 'A'] = {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E},
    ['H' - 'A'] = {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
    ['A' - 'A'] = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
    ['K' - 'A'] = {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11},
    ['E' - 'A'] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F},
};
static const u8 k_bang[7] = {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04};
static inline u32 rgba(int r, int g, int b, int a) { return (u32)r | (u32)g << 8 | (u32)b << 16 | (u32)a << 24; }
static void put(TexRepl *t, int x, int y, u32 c) { if (x >= 0 && y >= 0 && x < t->w && y < t->h) t->rgba[y * t->w + x] = c; }
static void disc(TexRepl *t, float cx, float cy, float rx, float ry, u32 c) {
    for (int y = (int)(cy - ry) - 1; y <= (int)(cy + ry) + 1; y++)
        for (int x = (int)(cx - rx) - 1; x <= (int)(cx + rx) + 1; x++) {
            float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
            if (dx * dx + dy * dy <= 1.0f) put(t, x, y, c);
        }
}
static void rrect(TexRepl *t, int x0, int y0, int x1, int y1, int r, u32 c) {
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        int dx = x < x0 + r ? x0 + r - x : x >= x1 - r ? x - (x1 - r - 1) : 0, dy = y < y0 + r ? y0 + r - y : y >= y1 - r ? y - (y1 - r - 1) : 0;
        if (dx * dx + dy * dy <= r * r) put(t, x, y, c);
    }
}
static void tri(TexRepl *t, float ax, float ay, float bx, float by, float cx, float cy, u32 c) {
    int x0 = (int)fminf(ax, fminf(bx, cx)), x1 = (int)fmaxf(ax, fmaxf(bx, cx)), y0 = (int)fminf(ay, fminf(by, cy)), y1 = (int)fmaxf(ay, fmaxf(by, cy));
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        float px = x + 0.5f, py = y + 0.5f;
        float d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by), d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy), d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay);
        if (!(((d1 < 0) || (d2 < 0) || (d3 < 0)) && ((d1 > 0) || (d2 > 0) || (d3 > 0)))) put(t, x, y, c);
    }
}
static void arrows(TexRepl *t, int s, float y0, float y1, float x0, float x1, u32 c) {   /* a double arrow, in texel units of the original */
    float my = (y0 + y1) * 0.5f * s, hh = (y1 - y0) * 0.5f * s, head = 11.0f * s;
    tri(t, x0 * s, my, x0 * s + head, my - hh, x0 * s + head, my + hh, c);
    tri(t, x1 * s, my, x1 * s - head, my - hh, x1 * s - head, my + hh, c);
    for (int y = (int)(my - hh * 0.4f); y < (int)(my + hh * 0.4f); y++) for (int x = (int)(x0 * s + head - 1); x < (int)(x1 * s - head + 1); x++) put(t, x, y, c);
}
static void label_text(TexRepl *t, const char *s, int cx, int top, int sc, u32 fg) {
    int n = (int)strlen(s), w = n * 6 * sc - sc - (s[n - 1] == '!' ? 3 * sc : 0), x = cx - w / 2;
    for (int i = 0; i < n; i++, x += 6 * sc) {
        if (s[i] == '!') x -= 2 * sc;   /* (its glyph is centred in its cell: closer to the word) */
        const u8 *g = s[i] == '!' ? k_bang : k_glyph[s[i] - 'A'];
        for (int r = 0; r < 7; r++) for (int c = 0; c < 5; c++)
            if (g[r] >> (4 - c) & 1) for (int yy = 0; yy < sc; yy++) for (int xx = 0; xx < sc; xx++) put(t, x + c * sc + xx, top + r * sc + yy, fg);
    }
}
static const TexRepl *builtin(u64 h) {
    static TexRepl label, pen_pad, pen_key; static int made;
    if (!made) {
        made = 1;
        const int S = 4;
        label.w = label.h = 64 * S; label.rgba = calloc((size_t)label.w * label.h, 4);
        pen_pad.w = pen_key.w = 32 * S; pen_pad.h = pen_key.h = 64 * S;
        pen_pad.rgba = calloc((size_t)pen_pad.w * pen_pad.h, 4); pen_key.rgba = calloc((size_t)pen_key.w * pen_key.h, 4);
        if (label.rgba) {
            arrows(&label, S, 11, 25, 1, 60, rgba(255, 199, 128, 255));
            rrect(&label, 3 * S, 42 * S, 61 * S, 60 * S, 3 * S, rgba(104, 44, 14, 255));      /* the label's brown plate */
            label_text(&label, "SHAKE!", 32 * S, 51 * S - 21, 6, rgba(255, 248, 236, 255));   /* 6 px a texel row: 42 px tall, 210 wide */
        }
        if (pen_pad.rgba) {   /* a thumbstick seen from above at a slant: base, shaft, cap */
            TexRepl *t = &pen_pad;
            disc(t, 16 * S, 46 * S, 10 * S, 5 * S, rgba(40, 40, 46, 255));
            for (int y = 30 * S; y < 46 * S; y++) for (int x = 13 * S; x < 19 * S; x++) put(t, x, y, rgba(58, 58, 66, 255));
            disc(t, 16 * S, 26 * S, 10 * S, 7 * S, rgba(30, 30, 36, 255));
            disc(t, 16 * S, 25 * S, 9 * S, 6 * S, rgba(92, 92, 104, 255));
            disc(t, 16 * S, 24.5f * S, 6 * S, 4 * S, rgba(122, 122, 136, 255));
        }
        if (pen_key.rgba) {   /* a key with the left / right arrows */
            TexRepl *t = &pen_key;
            rrect(t, 5 * S, 18 * S, 27 * S, 44 * S, 3 * S, rgba(60, 60, 68, 255));
            rrect(t, 6 * S, 18 * S, 26 * S, 41 * S, 3 * S, rgba(236, 236, 240, 255));
            tri(t, 8 * S, 29.5f * S, 14 * S, 25 * S, 14 * S, 34 * S, rgba(50, 50, 58, 255));
            tri(t, 24 * S, 29.5f * S, 18 * S, 25 * S, 18 * S, 34 * S, rgba(50, 50, 58, 255));
        }
    }
    int dialogue_scheme(void);
    if (h == H_RUB_LABEL && label.rgba) return &label;
    if (h == H_RUB_PEN) return dialogue_scheme() == 0 ? (pen_key.rgba ? &pen_key : NULL) : (pen_pad.rgba ? &pen_pad : NULL);
    return NULL;
}
const TexRepl *texpack_find(u64 h) {
    { const TexRepl *b = builtin(h); if (b) return b; }
    if (!g_tex_packs) return NULL;
    if (!g_scanned) scan();
    if (!g_count) return NULL;
    Slot *s = slot(h, 0);
    if (!s || s->state == 3) return NULL;
    if (s->state == 1) {
        char p[1300];
        const char *e = getenv("PH_TEXTURES");
        if (e) snprintf(p, sizeof p, "%s/%016llx.png", e, (unsigned long long)h);
        else snprintf(p, sizeof p, "%stextures/%016llx.png", exe_dir(), (unsigned long long)h);
        int w, hh, n;
        u8 *px = stbi_load(p, &w, &hh, &n, 4);
        if (!px) { s->state = 3; LOG(0, "texture pack: cannot read %s\n", p); return NULL; }
        s->r.w = w; s->r.h = hh;
        s->r.rgba = (u32 *)px;   /* bytes R G B A */
        s->state = 2;
    }
    return &s->r;
}
int texpack_dumped(u64 h) {
    for (int i = 0; i < g_ndumped; i++) if (g_dumped[i] == h) return 1;
    return 0;
}
void texpack_dump(u64 h, const u32 *argb, int w, int hh) {
    if (g_ndumped >= NSLOT || texpack_dumped(h)) return;
    g_dumped[g_ndumped++] = h;
    char dir[1200], p[1300];
    const char *e = getenv("PH_TEXTURES");
    if (e) snprintf(dir, sizeof dir, "%s/dump", e); else snprintf(dir, sizeof dir, "%stextures/dump", exe_dir());
    char parent[1200]; snprintf(parent, sizeof parent, "%s", dir); parent[strlen(parent) - 5] = 0;
#ifdef _WIN32
    _mkdir(parent); _mkdir(dir);
#else
    mkdir(parent, 0755); mkdir(dir, 0755);
#endif
    snprintf(p, sizeof p, "%s/%016llx.png", dir, (unsigned long long)h);
    struct stat st; if (stat(p, &st) == 0) return;
    int write_png_alpha(const char *path, const u32 *argb, int w, int h);
    write_png_alpha(p, argb, w, hh);
}
