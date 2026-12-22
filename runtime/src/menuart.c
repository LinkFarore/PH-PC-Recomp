/* The settings menu's pieces of art, read from the player's own ROM when the menu first opens: nothing of the game
 * ships with the program. Each piece is one cell of one of the game's menu sprite sets (a NARC holding NCLR palette,
 * NCGR tiles and NCER cells, usually LZ10-packed), put together into a picture (0xAARRGGBB, A 0 or 255) and cut to
 * its drawn pixels. Which cells make which piece is per game: Phantom Hourglass's table is below; Spirit Tracks can
 * add its own (`k_st`); with no table, or any piece missing, single.c draws the plain menu.
 * Backgrounds come the same way from a screen (NSCR). Formats (Nitro SDK): GBATEK's "DS Files - 2D" and the decomp's headers. Written for the port. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "menuart.h"

const u8 *romfs_file(const char *path, u32 *size);
u8 *lz10_decode(const u8 *d, u32 n, u32 *out_n);
extern int g_game_ph;

/* A piece: one cell of a sprite set (cell >= 0), or a background screen (cell -1: the member's NSCR) cropped to
 * cx, cy, cw, ch (cw 0: all); turned (rot 1: a quarter turn clockwise, 3: anticlockwise); then cut to its drawn pixels.
 * l / r / t / b and mx0..my1: how it stretches (menuart.h; mx1 0: the part between the borders). */
typedef struct { const char *file; const char *member; int cell; short cx, cy, cw, ch, rot;
                 short l, r, t, b, mx0, mx1, my0, my1;
                 short ex0, ex1, ey0, ey1;   /* ex1 > 0: a baked word painted out (each row blended across) */
                 const char *scr;            /* a screen or cell set whose name isn't the member's (NULL: the member's) */
                 const char *pal;            /* a palette whose name isn't the member's (NULL: the member's) */
                 short oam1;                 /* > 0: only that sprite of the cell (1 = its first), e.g. an icon on a board */
                 short fix; } ArtSrc;        /* 1: its top border made from its bottom one, flipped (a board framed on three
                                              * sides); 2: its left border from its right one (a panel with a badge there) */
#define OPT "English/Menu/UI_sub/option.bin", "option"
#define FSEL "English/Menu/UI_sub/fileselect.bin", "fileselect"
/* Phantom Hourglass: its own file screen and Options screen (green parchment, wooden planks, the green arrows, the
 * teal and purple buttons), the woven pattern under the battle mode's stage list, Ciela from the Collection. */
static const ArtSrc k_ph[MA_N] = {
    [MA_BACKDROP]  = {"Menu/Bg/woodBg.bin", "woodBg", -1, 0, 192, 8, 8},               /* one 8x8 of the wood screen's waves, tiled */
    [MA_BOARD]     = {"Menu/Bg/fileselectBg.bin", "fileselectBg", -1, 0, 0, 256, 192},  /* stretched whole: no seams */
    [MA_HEADER]    = {OPT, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 24, 101, 5, 26},    /* the "Options" plank, its word painted out */
    [MA_TAB]       = {FSEL, 36, 0, 0, 0, 0, 0, 6, 9, 6, 9, 0, 0, 0, 0, 32, 127, 9, 29},  /* the teal button too (all pages alike) */
    [MA_TAB_SEL]   = {FSEL, 36, 0, 0, 0, 0, 0, 6, 9, 6, 9, 0, 0, 0, 0, 32, 127, 9, 29},  /* the teal button ("Adventure") */
    [MA_BACKBAR]   = {FSEL, 7, 0, 0, 0, 0, 0, 4, 7, 4, 7, 0, 0, 0, 0, 9, 51, 4, 21},     /* the purple one ("Copy") */
    [MA_STRIP]     = {OPT, 9, 0, 0, 0, 0, 0, 4, 4, 4, 5, 0, 0, 0, 0, 18, 61, 4, 27},
    [MA_ARROW_L]   = {OPT, 6}, [MA_ARROW_R] = {OPT, 8},                                    /* the pale arrows */
    [MA_ARROW_LS]  = {OPT, 5}, [MA_ARROW_RS] = {OPT, 7},                                   /* the dark green ones */
    [MA_POINTER]   = {"English/Menu/UI_sub/cltItemD.bin", "cltItemD", 0},                  /* Ciela */
    [MA_HELP]      = {OPT, 22, 0, 0, 0, 0, 0, 4, 4, 4, 4},                                 /* the white lined card (Mic Test's) */
    [MA_HELPICON]  = {FSEL, 11},                                                           /* a little fairy */
    [MA_SCROLL_UP] = {OPT, 7, 0, 0, 0, 0, 3}, [MA_SCROLL_DN] = {OPT, 7, 0, 0, 0, 0, 1},   /* the green arrow turned */
    [MA_THUMB]     = {OPT, 9, 0, 0, 0, 0, 1, 5, 4, 4, 4, 0, 0, 0, 0, 18, 61, 4, 27},      /* a plank stood on end */
    [MA_RETURN]    = {FSEL, 5},                                                            /* the red return arrow */
};
#undef OPT
#undef FSEL
static const MenuStyle k_ph_style = {
    .label = 0xFF4A3008u, .label_rim = 0xFFE4F0B4u, .label_sel = 0xFF2A1A04u, .label_sel_rim = 0xFFFFFBD8u,
    .value = 0xFFFFF070u, .value_rim = 0xFF3A2406u, .title = 0xFF6A3A10u, .title_rim = 0xFFFFF6C8u,
    .tab = 0xFFE8F8F8u, .tab_rim = 0xFF1E3E44u, .tab_sel = 0xFFFFFFFFu, .tab_sel_rim = 0xFF1E3E44u,
    .back = 0xFFFFFFFFu, .back_rim = 0xFF1C1E52u, .help = 0xFF3A3A44u, .help_title = 0xFF1E1E26u,
    .band = 0x00000000u, .band_sel = 0x80F8FF9Cu, .track = 0xFF5A6A1Cu, .hint = 0xFFFFF4D6u, .hint_rim = 0xFF3A2406u,
    .pointer_h = 0.9f,
};
/* Spirit Tracks: its own file screen and Options screen (the wood board, its strips and arrows, the header bar), the
 * file screen's bars as pages (green Adventure for the open one, brown Options, purple Battle for Back) and its sword as
 * the pointer, the green zig-zag behind the file screen, the Collection list's scroll bar. */
#define SEL "Screen/Layout/SelectM.bin"
#define STOPT SEL, "Option"
static const ArtSrc k_st[MA_N] = {
    [MA_BACKDROP]  = {"Screen/Bg/Select.bin", "SelectBG", -1, 0, 12, 256, 168, .scr = "Select3"},   /* mirrored (style) */
    [MA_BOARD]     = {STOPT, 1, .l = 24, .r = 24, .t = 24, .b = 24,                                  /* its strips and icons */
                      .ex0 = 9, .ex1 = 240, .ey0 = 19, .ey1 = 137},                                  /* painted out */
    [MA_HEADER]    = {STOPT, 0, .l = 26, .r = 26},
    [MA_TAB]       = {SEL, "SelectC", 3, .l = 12, .r = 12, .pal = "SelectM"},                          /* brown (Options) */
    [MA_TAB_SEL]   = {SEL, "SelectC", 0, .l = 18, .r = 18, .t = 8, .b = 8, .pal = "SelectM"},          /* green (Adventure) */
    [MA_BACKBAR]   = {SEL, "SelectC", 1, .l = 18, .r = 18, .t = 8, .b = 8, .pal = "SelectM"},          /* purple (Battle) */
    [MA_STRIP]     = {STOPT, 1, 105, 39, 128, 19, .l = 8, .r = 8},                                    /* the board's value strip */
    [MA_ARROW_L]   = {STOPT, 2}, [MA_ARROW_R] = {STOPT, 3},                                            /* yellow */
    [MA_ARROW_LS]  = {STOPT, 4}, [MA_ARROW_RS] = {STOPT, 5},                                           /* orange */
    [MA_POINTER]   = {SEL, "SelectC", 4, .pal = "SelectM"},                                            /* the sword */
    [MA_HELP]      = {SEL, "SelectA", 1, .l = 20, .r = 20, .pal = "SelectM"},                          /* a file's plaque */
    [MA_HELPICON]  = {STOPT, 1, .oam1 = 3},                                                            /* the board's speech bubble */
    [MA_SCROLL_UP] = {"Screen/Layout/ListM.bin", "ListM", 2}, [MA_SCROLL_DN] = {"Screen/Layout/ListM.bin", "ListM", 3},
    [MA_THUMB]     = {"Screen/Layout/ListM.bin", "ListM", 8, .t = 6, .b = 6,                           /* its grip lines */
                      .ex0 = 4, .ex1 = 17, .ey0 = 4, .ey1 = 16},                                           /* painted out */
    [MA_RETURN]    = {SEL, "BackSel", 0, .pal = "SelectM"},
};
#undef STOPT
#undef SEL
static const MenuStyle k_st_style = {
    .label = 0xFFFFFFFFu, .label_rim = 0xFF2A1000u, .label_sel = 0xFFFFF070u, .label_sel_rim = 0xFF2A1000u,
    .value = 0xFFFFFFFFu, .value_rim = 0xFF1E0A00u, .title = 0xFFFFFFFFu, .title_rim = 0xFF1A0E04u,
    .tab = 0xFFFFFFFFu, .tab_rim = 0xFF3A1A08u, .tab_sel = 0xFFFFFFFFu, .tab_sel_rim = 0xFF1C4008u,
    .back = 0xFFFFFFFFu, .back_rim = 0xFF34105Au, .help = 0xFF4A2808u, .help_title = 0xFF2A1404u,
    .band = 0xFF733108u, .band_sel = 0xFF8C4410u, .track = 0xFF203830u, .hint = 0xFFFFFFFFu, .hint_rim = 0xFF1E3A10u,
    .pointer_h = 1.35f, .backdrop_mirror = 1,
};
static MenuPic g_pic[MA_N];
static int g_state;   /* 0 not tried, 1 loaded, -1 missing */

static u32 le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static u32 le16(const u8 *p) { return p[0] | p[1] << 8; }
/* a Nitro file's section by its tag (stored reversed: "TTLP" for PLTT) */
static const u8 *section(const u8 *d, u32 n, const char *tag, u32 *sz) {
    if (n < 16) return NULL;
    u32 off = le16(d + 12), cnt = le16(d + 14);
    for (u32 i = 0; i < cnt && off <= n && n - off >= 8; i++) {
        u32 s = le32(d + off + 4);
        if (s > n - off) s = n - off;   /* (never past the file: every read below stays inside the section) */
        if (d[off] == tag[3] && d[off + 1] == tag[2] && d[off + 2] == tag[1] && d[off + 3] == tag[0]) { *sz = s; return d + off; }
        if (s < 8) break;
        off += s;
    }
    return NULL;
}
/* a NARC's member whose name starts with prefix and ends with ext (any case) */
static const u8 *narc_named(const u8 *d, u32 n, const char *prefix, const char *ext, u32 *size) {
    if (n < 16 || memcmp(d, "NARC", 4)) return NULL;
    u32 off = le16(d + 12), btaf = 0, btnf = 0, gmif = 0;
    for (int i = 0; i < 3 && off <= n && n - off >= 8; i++) {
        u32 s = le32(d + off + 4);
        if (!memcmp(d + off, "BTAF", 4)) btaf = off; else if (!memcmp(d + off, "BTNF", 4)) btnf = off; else if (!memcmp(d + off, "GMIF", 4)) gmif = off;
        if (s < 8 || s > n - off) break;
        off += s;
    }
    if (!btaf || !btnf || !gmif || btaf + 12 > n || btnf + 12 > n || gmif + 8 > n) return NULL;
    u32 cnt = le16(d + btaf + 8); u64 q = (u64)btnf + 8 + le32(d + btnf + 8);
    for (u32 k = 0; k < cnt && q < n; k++) {
        u32 L = d[q++]; if (!L) break;
        if (L & 0x80) { q += (L & 0x7F) + 2; k--; continue; }   /* (a folder) */
        if (q + L > n) return NULL;
        char nm[64]; u32 l = L < 63 ? L : 63; memcpy(nm, d + q, l); nm[l] = 0; q += L;
        size_t pl = strlen(prefix), el = strlen(ext), nl = strlen(nm);
        if (nl < pl + el || strncmp(nm, prefix, pl) || nm[pl] != '.') continue;
        int ok = 1; for (size_t j = 0; j < el; j++) { char a = nm[nl - el + j], b = ext[j]; if ((a | 32) != (b | 32)) ok = 0; }
        if (!ok) continue;
        if ((u64)btaf + 20 + 8ull * k > n) return NULL;
        u32 a0 = le32(d + btaf + 12 + 8 * k), a1 = le32(d + btaf + 16 + 8 * k);
        if ((u64)gmif + 8 + a1 > n || a1 < a0) return NULL;
        *size = a1 - a0; return d + gmif + 8 + a0;
    }
    return NULL;
}
/* (for itemicons.c: a train part's model inside its archive) */
const u8 *menuart_narc_member(const u8 *d, u32 n, const char *prefix, const char *ext, u32 *size) { return narc_named(d, n, prefix, ext, size); }
static const u8 *unpack(const u8 *d, u32 n, u32 *out_n, u8 **owned) {
    *owned = NULL;
    if (n >= 4 && d[0] == 0x10) { *owned = lz10_decode(d, n, out_n); return *owned; }
    *out_n = n; return d;
}
static const int k_sz[3][4][2] = { {{8,8},{16,16},{32,32},{64,64}}, {{16,8},{32,8},{32,16},{64,32}}, {{8,16},{8,32},{16,32},{32,64}} };

static u32 c16_argb(u32 c16) {
    u32 r = (c16 & 31) * 255 / 31, g = (c16 >> 5 & 31) * 255 / 31, b = (c16 >> 10 & 31) * 255 / 31;
    return 0xFF000000u | r << 16 | g << 8 | b;
}
/* one 8x8 tile's pixel (0: clear) */
static int tile_px(const u8 *tiles, u32 tsize, int b8, u32 unit, int in) {
    u32 off = unit * 32;
    if (b8) return off + in < tsize ? tiles[off + in] : 0;
    if (off + in / 2 >= tsize) return 0;
    u8 bb = tiles[off + in / 2]; return in & 1 ? bb >> 4 : bb & 15;
}
/* the piece as drawn (a cell, or a screen), before cropping: *W x *H, NULL if not found */
static u32 *draw_src(const ArtSrc *s, int *W, int *H) {
    u32 fn; const u8 *f = romfs_file(s->file, &fn); if (!f) return NULL;
    u8 *own; u32 an; const u8 *a = unpack(f, fn, &an, &own); if (!a) return NULL;
    u32 *px = NULL; u8 *o1 = NULL, *o2 = NULL, *o3 = NULL;
    u32 ln, gn, cn; const u8 *l = narc_named(a, an, s->pal ? s->pal : s->member, "nclr", &ln), *g = narc_named(a, an, s->member, "ncgr", &gn),
                              *c = narc_named(a, an, s->scr ? s->scr : s->member, s->cell < 0 ? "nscr" : "ncer", &cn);
    if (l && g && c) {
        l = unpack(l, ln, &ln, &o1); g = unpack(g, gn, &gn, &o2); c = unpack(c, cn, &cn, &o3);
        u32 ps, gs, cs; const u8 *P = l ? section(l, ln, "PLTT", &ps) : NULL, *G = g ? section(g, gn, "CHAR", &gs) : NULL,
                                  *C = c ? section(c, cn, s->cell < 0 ? "SCRN" : "CEBK", &cs) : NULL;
        /* (each size and offset below is the file's own: kept inside its section, so a bad dump can't read past it) */
        if (P && G && C && ps >= 24 && gs >= 32 && cs >= 20 && le32(P + 20) < ps - 8 && le32(G + 28) < gs - 8) {
            u32 psize = le32(P + 16), poff = le32(P + 20); const u8 *pal = P + 8 + poff;
            if (psize > ps - 8 - poff) psize = ps - 8 - poff;
            u32 ncol = psize / 2;
            int b8 = le32(G + 12) == 4; u32 tsize = le32(G + 24), toff = le32(G + 28); const u8 *tiles = G + 8 + toff;
            if (tsize > gs - 8 - toff) tsize = gs - 8 - toff;
            if (s->cell < 0) {   /* a background screen: 16-bit entries (tile, flips, palette) */
                int w = (int)le16(C + 8), h = (int)le16(C + 10); u32 size = le32(C + 16); const u8 *e = C + 20;
                if (size > cs - 20) size = cs - 20;
                if (w > 0 && h > 0 && w <= 1024 && h <= 1024 && (px = calloc((size_t)w * h, 4))) {
                    *W = w; *H = h;
                    for (int k = 0; k < (w / 8) * (h / 8) && (u32)k * 2 + 1 < size; k++) {
                        u32 v = le16(e + 2 * k), t = v & 0x3FF, hf = v >> 10 & 1, vf = v >> 11 & 1, pi = v >> 12;
                        int tx = k % (w / 8) * 8, ty = k / (w / 8) * 8;
                        for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
                            int ci = tile_px(tiles, tsize, b8, b8 ? t * 2 : t, yy * 8 + xx); if (!ci) continue;
                            u32 cc = b8 ? (u32)ci : pi * 16 + (u32)ci; if (cc >= ncol) continue;
                            px[(ty + (vf ? 7 - yy : yy)) * w + tx + (hf ? 7 - xx : xx)] = c16_argb(le16(pal + 2 * cc));
                        }
                    }
                }
            } else {
                u32 ncell = le16(C + 8), ext = le16(C + 10), coff = le32(C + 12), mapf = le32(C + 16);
                u32 ent = ext == 1 ? 16 : 8; u64 tab = 8 + (u64)coff, oam0 = tab + (u64)ncell * ent;
                const u8 *base = C + tab, *oams = C + oam0;
                u32 noam = 0, oo = 0;
                if ((u32)s->cell < ncell && oam0 <= cs) {
                    noam = le16(base + s->cell * ent); oo = le32(base + s->cell * ent + 4);
                    if (oam0 + oo + 6ull * noam > cs) noam = 0;   /* (its sprite list runs past the file) */
                }
                if (noam) {
                    int x0 = 9999, y0 = 9999, x1 = -9999, y1 = -9999;
                    for (u32 k = 0; k < noam; k++) {
                        if (s->oam1 > 0 && k != (u32)s->oam1 - 1) continue;
                        const u8 *o = oams + oo + k * 6; u32 a0 = le16(o), a1 = le16(o + 2);
                        int y = (int)(a0 & 0xFF); if (y >= 128) y -= 256;
                        int x = (int)(a1 & 0x1FF); if (x >= 256) x -= 512;
                        int sh = a0 >> 14, sz = a1 >> 14; if (sh > 2) continue;
                        int w = k_sz[sh][sz][0], h = k_sz[sh][sz][1];
                        if (x < x0) x0 = x; if (y < y0) y0 = y; if (x + w > x1) x1 = x + w; if (y + h > y1) y1 = y + h;
                    }
                    int w0 = x1 - x0, h0 = y1 - y0;
                    if (w0 > 0 && h0 > 0 && w0 <= 1024 && h0 <= 1024 && (px = calloc((size_t)w0 * h0, 4))) {
                        *W = w0; *H = h0;
                        for (int k = (int)noam - 1; k >= 0; k--) {   /* (the first OAM entry is on top) */
                            if (s->oam1 > 0 && k != s->oam1 - 1) continue;
                            const u8 *o = oams + oo + k * 6; u32 a0 = le16(o), a1 = le16(o + 2), a2 = le16(o + 4);
                            int y = (int)(a0 & 0xFF); if (y >= 128) y -= 256;
                            int x = (int)(a1 & 0x1FF); if (x >= 256) x -= 512;
                            int sh = a0 >> 14, sz = a1 >> 14; if (sh > 2) continue;
                            int w = k_sz[sh][sz][0], h = k_sz[sh][sz][1], hf = a1 >> 12 & 1, vf = a1 >> 13 & 1, pi = a2 >> 12;
                            u32 t = (a2 & 0x3FF) << (mapf & 3), tw = (u32)w / 8;   /* (in 32-byte units; 1D mapping) */
                            for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < w; xx++) {
                                u32 idx = (u32)yy / 8 * tw + (u32)xx / 8;
                                int ci = tile_px(tiles, tsize, b8, t + idx * (b8 ? 2 : 1), (yy & 7) * 8 + (xx & 7)); if (!ci) continue;
                                u32 cc = b8 ? (u32)ci : (u32)pi * 16 + (u32)ci; if (cc >= ncol) continue;
                                int X = x - x0 + (hf ? w - 1 - xx : xx), Y = y - y0 + (vf ? h - 1 - yy : yy);
                                if (X >= 0 && Y >= 0 && X < w0 && Y < h0) px[Y * w0 + X] = c16_argb(le16(pal + 2 * cc));
                            }
                        }
                    }
                }
            }
        }
    }
    free(o1); free(o2); free(o3); free(own);
    return px;
}
/* a piece: drawn, cropped, cut to its drawn pixels, turned; with how it stretches */
static int load_piece(const ArtSrc *s, MenuPic *out) {
    int W = 0, H = 0; u32 *px = draw_src(s, &W, &H);
    if (!px) return 0;
    int cx0 = 0, cy0 = 0, cx1 = W - 1, cy1 = H - 1;
    if (s->cw > 0) { cx0 = s->cx < 0 ? 0 : s->cx; cy0 = s->cy < 0 ? 0 : s->cy; cx1 = s->cx + s->cw - 1; cy1 = s->cy + s->ch - 1;
                     if (cx1 >= W) cx1 = W - 1; if (cy1 >= H) cy1 = H - 1; }
    int tx0 = cx1 + 1, ty0 = cy1 + 1, tx1 = -1, ty1 = -1;   /* cut to the drawn pixels */
    for (int yy = cy0; yy <= cy1; yy++) for (int xx = cx0; xx <= cx1; xx++) if (px[yy * W + xx] >> 24) {
        if (xx < tx0) tx0 = xx; if (xx > tx1) tx1 = xx; if (yy < ty0) ty0 = yy; if (yy > ty1) ty1 = yy; }
    if (tx1 < tx0) { free(px); return 0; }
    int w = tx1 - tx0 + 1, h = ty1 - ty0 + 1, rot = s->rot & 3;
    if (s->fix == 1 && s->b > 0 && 2 * s->b <= h)        /* the top border from the bottom one, flipped */
        for (int yy = 0; yy < s->b; yy++) memcpy(px + (ty0 + yy) * W + tx0, px + (ty0 + h - 1 - yy) * W + tx0, (size_t)w * 4);
    if (s->fix == 2 && s->r > 0 && 2 * s->r <= w)        /* the left border from the right one, flipped */
        for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < s->r; xx++) px[(ty0 + yy) * W + tx0 + xx] = px[(ty0 + yy) * W + tx0 + w - 1 - xx];
    if (s->ex1 > s->ex0 && s->ex0 >= 1 && s->ex1 < w - 1 && s->ey1 < h)   /* paint out a baked word: each row blended from */
        for (int yy = s->ey0; yy <= s->ey1; yy++) {                       /* the pixels just left and right of it */
            u32 *row = px + (yy + ty0) * W + tx0, a = row[s->ex0 - 1], b = row[s->ex1 + 1];
            int n = s->ex1 - s->ex0 + 2;
            for (int xx = s->ex0; xx <= s->ex1; xx++) {
                int f = (xx - s->ex0 + 1) * 256 / n, g = 256 - f;
                u32 c = 0xFF000000u;
                for (int sh = 0; sh < 24; sh += 8) c |= ((((a >> sh) & 255) * g + ((b >> sh) & 255) * f) >> 8) << sh;
                row[xx] = c;
            }
        }
    int ow = rot & 1 ? h : w, oh = rot & 1 ? w : h;
    u32 *q = malloc((size_t)ow * oh * 4);
    if (!q) { free(px); return 0; }
    for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < w; xx++) {
        int X = xx, Y = yy;
        if (rot == 1) { X = h - 1 - yy; Y = xx; } else if (rot == 2) { X = w - 1 - xx; Y = h - 1 - yy; } else if (rot == 3) { X = yy; Y = w - 1 - xx; }
        q[Y * ow + X] = px[(yy + ty0) * W + xx + tx0];
    }
    free(px);
    *out = (MenuPic){q, ow, oh, s->l, s->r, s->t, s->b, s->mx0, s->mx1, s->my0, s->my1};
    if (out->l + out->r >= ow) out->l = out->r = 0;
    if (out->t + out->b >= oh) out->t = out->b = 0;
    if (out->mx1 <= out->mx0 || out->mx1 > ow) { out->mx0 = out->l; out->mx1 = ow - out->r; }
    if (out->my1 <= out->my0 || out->my1 > oh) { out->my0 = out->t; out->my1 = oh - out->b; }
    return 1;
}

int menuart_load(void) {
    if (g_state) return g_state > 0;
    const ArtSrc *t = g_game_ph ? k_ph : k_st;
    if (!t[0].file) { g_state = -1; return 0; }
    ArtSrc bg = t[MA_BACKDROP]; static char bf[160], bm[64];   /* (tests: PH_MENUBG=file,member,x,y,w,h picks another backdrop) */
    { const char *e = getenv("PH_MENUBG"); int x, y, w, h; static char bs[64];
      if (e && sscanf(e, "%159[^,],%63[^,],%d,%d,%d,%d,%63s", bf, bm, &x, &y, &w, &h, bs) >= 6)
          bg = (ArtSrc){bf, bm, -1, (short)x, (short)y, (short)w, (short)h, .scr = bs[0] ? bs : NULL}; }
    for (int i = 0; i < MA_N; i++)
        if (!t[i].file || !load_piece(i == MA_BACKDROP ? &bg : &t[i], &g_pic[i])) {
            fprintf(stderr, "[menu] the game's art for the settings menu wasn't found (piece %d): the plain menu is used\n", i);
            for (int j = 0; j < i; j++) { free(g_pic[j].px); g_pic[j].px = NULL; }
            g_state = -1; return 0;
        }
    g_state = 1; return 1;
}
const MenuStyle *menuart_style(void) { return g_game_ph ? &k_ph_style : &k_st_style; }
const MenuPic *menuart(int id) { return g_state > 0 && id >= 0 && id < MA_N ? &g_pic[id] : NULL; }

/* ------------------------------------------------------------ Spirit Tracks' train screens */
/* The pieces of the game's own train screens: the Collection's train page (the train parchment, the green-framed tray,
 * the Train plate, the lined card, the brown triangle backdrop), the Factory screen's part tabs, list strips, ticks, scroll
 * bar, payment panel with its treasures and digits, OK and Quit bars, the Trading Post's cream wall, red window and brick
 * plate. Drawn from the player's ROM like the menu's. */
#define FM "Screen/Layout/FactoryM.bin"
#define FS "Screen/Layout/FactoryS.bin", "FactoryS"
static ArtSrc k_train[TA_N] = {
    [TA_BG_TRI]   = {"Screen/Bg/CollectBG.bin", "CollectBG", -1, .scr = "CollectM3"},
    [TA_PARCH]    = {"Screen/Bg/FactoryBG.bin", "FactoryBG", -1, 4, 8, 244, 170, .scr = "FactoryS2", .pal = "CollectBG"},
    [TA_TRAY]     = {"Screen/Bg/FactoryBG.bin", "CollectBG", -1, 6, 41, 214, 121, .scr = "FactoryM2"},
    [TA_WALL]     = {"Screen/Bg/LbTr.bin", "LbtrBG", -1, 0, 16, 256, 174, .scr = "LbtrS3"},
    [TA_WINDOW]   = {"Screen/Bg/LbTr.bin", "LbtrBG", -1, 0, 26, 248, 150, .scr = "LbtrM3"},
    [TA_PLATE]    = {FS, 0}, [TA_CARD] = {FS, 1},
    [TA_BRICK]    = {"Screen/Layout/LbTrS.bin", "LbTrS", 0},
    [TA_STRIP]    = {FM, "FactoryM_B", 10, .pal = "FactoryM"}, [TA_STRIP_SEL] = {FM, "FactoryM_B", 11, .pal = "FactoryM"},
    [TA_STRIP_OFF] = {FM, "FactoryM_B", 12, .pal = "FactoryM"},
    [TA_ONTRAIN]  = {FM, "FactoryM_B", 13, .pal = "FactoryM"}, [TA_OWNED] = {FM, "FactoryM_B", 14, .pal = "FactoryM"},
    [TA_UP]       = {FM, "FactoryM_B", 0, .pal = "FactoryM"}, [TA_DOWN] = {FM, "FactoryM_B", 1, .pal = "FactoryM"},
    [TA_THUMB]    = {FM, "FactoryM_B", 6, .pal = "FactoryM"}, [TA_TRACK] = {FM, "FactoryM_B", 9, .pal = "FactoryM"},
    [TA_PAY]      = {FM, "MateList", 0},
    [TA_OK]       = {FM, "Selection", 0, .pal = "FactoryM"}, [TA_QUIT] = {FM, "Selection", 1, .pal = "FactoryM"},
    [TA_BACK]     = {FM, "FactoryM_A", 0, .pal = "FactoryM"},
};
static MenuPic g_tpic[TA_N]; static int g_tstate;
int menuart_train_load(void) {
    if (g_tstate) return g_tstate > 0;
    for (int i = 0; i < 4; i++) {   /* (the four part tabs: brown 4-7, the open one's orange 8-11) */
        k_train[TA_TAB0 + i] = (ArtSrc){FM, "FactoryM_A", 4 + i, .pal = "FactoryM"};
        k_train[TA_TABS0 + i] = (ArtSrc){FM, "FactoryM_A", 8 + i, .pal = "FactoryM"};
    }
    for (int i = 0; i < 16; i++) k_train[TA_TREASURE0 + i] = (ArtSrc){FM, "MateList", 1 + i};
    for (int i = 0; i < 10; i++) { k_train[TA_DIGIT0 + i] = (ArtSrc){FM, "MateList", 17 + i}; k_train[TA_DIGITO0 + i] = (ArtSrc){FM, "MateList", 27 + i}; }
    for (int i = 0; i < TA_N; i++)
        if (!k_train[i].file || !load_piece(&k_train[i], &g_tpic[i])) {
            fprintf(stderr, "[train] the game's art for the train boards wasn't found (piece %d): the DS's screens are shown\n", i);
            for (int j = 0; j < i; j++) { free(g_tpic[j].px); g_tpic[j].px = NULL; }
            g_tstate = -1; return 0;
        }
    g_tstate = 1; return 1;
}
const MenuPic *menuart_train(int id) { return g_tstate > 0 && id >= 0 && id < TA_N ? &g_tpic[id] : NULL; }
#undef FM
#undef FS

/* ------------------------------------------------------------ Phantom Hourglass's shipyard */
/* The pieces of the game's own Customize screen and the Collection's ship page: the cork board and the grey cloth
 * panel (the Collection's ship backgrounds), the gold frame round the ship (the top screen's), the kinds' teal tiles
 * and silhouettes, the list's lavender and yellow strips, its header, the "on your ship" mark, the green digits and
 * the cross before a count. Drawn from the player's ROM like the menu's. */
#define SD "Menu/UI_sub/cltShipD.bin", "cltShipD"
static ArtSrc k_ship[SA_N] = {
    [SA_CORK]    = {"Menu/Bg/cltComBgD.bin", "collectCommonBg", -1, 0, 4, 256, 160, .scr = "collectShipbuildBg"},
    [SA_CLOTH]   = {"Menu/Bg/cltComBgD.bin", "collectCommonBg", -1, 2, 16, 252, 72, .scr = "collectShipTreasureBg"},
    [SA_FRAME]   = {"Menu/UI_main/shipbuildM.bin", "shipbuildM", 0},
    [SA_TILE]    = {SD, 3}, [SA_STRIP] = {SD, 40}, [SA_STRIP_SEL] = {SD, 17}, [SA_HEADER] = {SD, 20},
    [SA_ONSHIP]  = {SD, 7}, [SA_TIMES] = {SD, 5},
};
static MenuPic g_spic[SA_N]; static int g_sstate;
int menuart_ship_load(void) {
    if (g_sstate) return g_sstate > 0;
    static const u8 sil[8] = {8, 9, 10, 11, 12, 13, 14, 15};   /* (the kinds' silhouettes, in the game's ShipPart order) */
    for (int i = 0; i < 8; i++) k_ship[SA_KIND0 + i] = (ArtSrc){SD, sil[i]};
    for (int i = 0; i < 10; i++) k_ship[SA_DIGIT0 + i] = (ArtSrc){SD, 25 + i};
    for (int i = 0; i < SA_N; i++)
        if (!k_ship[i].file || !load_piece(&k_ship[i], &g_spic[i])) {
            fprintf(stderr, "[ship] the game's art for the shipyard board wasn't found (piece %d): the DS's screens are shown\n", i);
            for (int j = 0; j < i; j++) { free(g_spic[j].px); g_spic[j].px = NULL; }
            g_sstate = -1; return 0;
        }
    g_sstate = 1; return 1;
}
const MenuPic *menuart_ship(int id) { return g_sstate > 0 && id >= 0 && id < SA_N ? &g_spic[id] : NULL; }
#undef SD
