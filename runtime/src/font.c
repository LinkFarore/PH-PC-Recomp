/* The game's dialogue font (read from the ROM at run time: Phantom Hourglass
 * Font/zeldaDS_15.nftr; Spirit Tracks Font/DSZ2_msg.nftr, stored LZ10-compressed),
 * for the port's own on-screen prompts, so they look like part of the game.
 * NFTR: FINF (line height, section offsets), CGLP (cell size, 2 bpp glyphs: 0 clear,
 * 1-3 coverage), CWDH (left, width, advance per glyph), CMAP (code -> glyph). */
#include "rt.h"
#include "romfs.h"
#include "font.h"

static const u8 *g_f; static u32 g_fn;
static int g_ok = -1;
static u32 g_cglp, g_cwdh, g_cmap;
static int g_cw, g_chh, g_gsz, g_bpp, g_lh;
static u16 g_map[0x10000 / 1];   /* code -> glyph + 1 (0: none), filled for the BMP */
static u8 g_dflt[3];

static u16 f16(u32 o) { u16 v; memcpy(&v, g_f + o, 2); return v; }
static u32 f32(u32 o) { u32 v; memcpy(&v, g_f + o, 4); return v; }

static int init(void) {
    if (g_ok >= 0) return g_ok;
    g_ok = 0;
    g_f = romfs_file("Font/zeldaDS_15.nftr", &g_fn);               /* Phantom Hourglass */
    if (!g_f) g_f = romfs_file("Font/DSZ2_msg.nftr", &g_fn);        /* Spirit Tracks */
    if (g_f && g_fn >= 4 && g_f[0] == 0x10 && memcmp(g_f, "RTFN", 4)) {   /* LZ10-compressed (ST) */
        u32 n = 0; u8 *d = lz10_decode(g_f, g_fn, &n);
        g_f = d; g_fn = d ? n : 0;   /* (kept for the run) */
    }
    if (!g_f || g_fn < 0x40 || memcmp(g_f, "RTFN", 4)) return 0;
    u32 fi = f16(0xC);
    if (memcmp(g_f + fi, "FNIF", 4)) return 0;
    g_lh = g_f[fi + 9];
    memcpy(g_dflt, g_f + fi + 0xC, 3);
    g_cglp = f32(fi + 0x10) - 8; g_cwdh = f32(fi + 0x14) - 8; g_cmap = f32(fi + 0x18) - 8;
    if (g_cglp + 0x10 > g_fn) return 0;
    g_cw = g_f[g_cglp + 8]; g_chh = g_f[g_cglp + 9]; g_gsz = f16(g_cglp + 0xA); g_bpp = g_f[g_cglp + 0xE];
    if (!g_cw || !g_chh || !g_gsz || (g_bpp != 1 && g_bpp != 2 && g_bpp != 4)) return 0;
    for (u32 p = g_cmap, guard = 0; p && p + 0x14 <= g_fn && guard < 256; guard++) {
        u16 a = f16(p + 8), b = f16(p + 10), typ = f16(p + 12); u32 nx = f32(p + 16), q = p + 0x14;
        if (typ == 0) { u16 off = f16(q); for (u32 c = a; c <= b; c++) g_map[c] = (u16)(off + c - a + 1); }
        else if (typ == 1) { for (u32 c = a; c <= b; c++) { u16 g = f16(q + 2 * (c - a)); if (g != 0xFFFF) g_map[c] = (u16)(g + 1); } }
        else { u16 n = f16(q); for (u32 k = 0; k < n; k++) g_map[f16(q + 2 + 4 * k)] = (u16)(f16(q + 4 + 4 * k) + 1); }
        p = nx ? nx - 8 : 0;
    }
    g_ok = 1;
    return 1;
}

static void widths(int g, int *left, int *w, int *adv) {
    for (u32 p = g_cwdh, guard = 0; p && p + 0x10 <= g_fn && guard < 64; guard++) {
        u16 a = f16(p + 8), b = f16(p + 10); u32 nx = f32(p + 12);
        if (g >= a && g <= b) { const u8 *e = g_f + p + 0x10 + 3 * (g - a); *left = (s8)e[0]; *w = e[1]; *adv = e[2]; return; }
        p = nx ? nx - 8 : 0;
    }
    *left = (s8)g_dflt[0]; *w = g_dflt[1]; *adv = g_dflt[2];
}

int font_line_height(void) { return init() ? g_lh : 16; }

int font_glyph(u32 code, FontGlyph *out) {
    if (!init() || code > 0xFFFF || !g_map[code]) return 0;
    int g = g_map[code] - 1;
    u32 base = g_cglp + 0x10 + (u32)g * (u32)g_gsz;
    if (base + (u32)g_gsz > g_fn) return 0;
    out->w = g_cw; out->h = g_chh;
    widths(g, &out->left, &out->width, &out->adv);
    int maxv = (1 << g_bpp) - 1;
    for (int y = 0; y < g_chh && y < 32; y++)
        for (int x = 0; x < g_cw && x < 32; x++) {
            int bit = (y * g_cw + x) * g_bpp;
            int v = (g_f[base + bit / 8] >> (8 - g_bpp - bit % 8)) & maxv;
            out->cov[y * 32 + x] = (u8)(v * 255 / maxv);
        }
    return 1;
}

/* UTF-8 decode one code point */
u32 font_next(const char **s) {
    const u8 *p = (const u8 *)*s;
    u32 c = *p++;
    if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = (c & 7) << 18 | (p[0] & 63u) << 12 | (p[1] & 63u) << 6 | (p[2] & 63u); p += 3; }
    else if (c >= 0xE0 && p[0] && p[1]) { c = (c & 15) << 12 | (p[0] & 63u) << 6 | (p[1] & 63u); p += 2; }
    else if (c >= 0xC0 && p[0]) { c = (c & 31) << 6 | (p[0] & 63u); p += 1; }
    *s = (const char *)p;
    return c;
}

int font_text_width(const char *s) {
    int w = 0; FontGlyph g;
    while (*s) {
        u32 c = font_next(&s);
        if (font_glyph(c, &g)) w += g.adv; else w += 6;
    }
    return w;
}
