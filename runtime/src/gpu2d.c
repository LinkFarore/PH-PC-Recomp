/* The two 2D graphics engines (A = main, B = sub). Renders whole frames from
 * VRAM/palette/OAM at VBlank into separate 256x192 buffers, one per engine,
 * so the frontend can lay the screens out however it likes.
 * Reference: GBATEK "DS Video"; behaviour cross-checked with melonDS GPU2D. */
#include "rt.h"

u32 g_screen[2][256 * 192];   /* [0] engine A, [1] engine B; 0xAARRGGBB */
u16 g_3d_line[192][256];      /* 3D output (BGR555 | 0x8000 = opaque), from the 3D engine */
u8 g_3d_alpha[192][256];

extern u8 g_extpal_bg[2][0x8000];
extern u8 g_extpal_obj[2][0x2000];
void vram_extpal_build(void);

typedef struct { u16 color; u8 prio; u8 layer; u8 alpha; u8 semi; u8 is3d; } Px;   /* layer: 0-3 BG, 4 OBJ, 5 backdrop */

static inline u16 io16(int e, u32 o) { u16 v; memcpy(&v, &g_io9[(e ? 0x400 : 0) + o], 2); return v; }
static inline u32 io32(int e, u32 o) { u32 v; memcpy(&v, &g_io9[(e ? 0x400 : 0) + o], 4); return v; }
static inline u8 *bgv(int e, u32 off) { return e ? vram_bg_b(off & 0x1FFFF) : vram_bg_a(off & 0x7FFFF); }
static inline u8 *objv(int e, u32 off) { return e ? vram_obj_b(off & 0x1FFFF) : vram_obj_a(off & 0x3FFFF); }
static inline u16 pal(int e, int idx) { u16 v; memcpy(&v, &g_pal[(e ? 0x400 : 0) + idx * 2], 2); return v; }
static inline u16 objpal(int e, int idx) { u16 v; memcpy(&v, &g_pal[(e ? 0x600 : 0x200) + idx * 2], 2); return v; }
static inline u16 rd16v(u8 *p) { u16 v; memcpy(&v, p, 2); return v; }

#define WMAX WIDE_WMAX
/* A line's working state. Lines are drawn in bands on the worker pool, each band
 * with its own (passed along as L, not thread-local: Windows builds emulate
 * thread-local variables with a function call per use, too slow per pixel); the
 * main thread's own holds the frame's column slicing and affine reference points. */
typedef struct {
    Px top[WMAX], bot[WMAX];
    u8 objwin[WMAX];
    s16 xs[WMAX];
    s32 affx[2][2], affy[2][2];   /* internal reference points per engine, BG2/BG3 */
    u16 ocol[WMAX];
    u8 oprio[WMAX], osemi[WMAX], oalpha[WMAX], ohas[WMAX];
} Line2;
static Line2 g_l2_main;
#define MAX_BANDS2 64
static Line2 g_l2_band[MAX_BANDS2];   /* one per band (scratch: the save states skip it) */
#define g_top (L->top)
#define g_bot (L->bot)
#define g_objwin (L->objwin)
#define g_xs (L->xs)
#define g_affx (L->affx)
#define g_affy (L->affy)
#define g_ocol (L->ocol)
#define g_oprio (L->oprio)
#define g_osemi (L->osemi)
#define g_oalpha (L->oalpha)
#define g_ohas (L->ohas)
static int g_job_nobitmap;   /* layer job in progress: skip bitmap sprites/BGs (see below) */

/* ---- render pass geometry ----
 * A pass draws g_W columns. g_xs[X] is the DS column a background/window samples
 * at output column X. The normal pass is the identity over 256 columns. The
 * widescreen pass (g_W = 256 + 2*ext) uses a 9-slice: the outer 8 columns of each
 * side are the DS screen's own edge columns, the next ext columns repeat the 8
 * columns just inside them, and the middle is the screen shifted by ext. Sprites
 * are placed at x + ext + g_objdx[i] (edge-anchored HUD groups move outward), and
 * the 3D layer uses the real wide render when it has the same width. */
static int g_W = 256, g_ext = 0, g_wide3d = 0;
static u8 g_objtop[2][192 * 256];   /* normal pass: final pixel came from a sprite */
static u8 g_objtop_w[2][192 * WMAX];   /* the same for the wide pass */
static u32 g_ana[2][192 * 256];   /* the DS picture recovered from the last wide frame */
static u8 g_ana_mask[2][192 * 256];
static int g_ana_ok[2];
static const u8 *g_seam_mask;       /* pixels the side-fill analysis ignores */
static s16 g_objdx[128];
static s16 g_objdx_e[2][128]; static int g_objdx_ext;
static s16 g_obj_tight[2][128][4];   /* per sprite: box of its opaque texels (cached per frame) */
static u32 g_obj_tight_at[2][128], g_obj_tight_frame = 1;
/* where sprite i of engine e was drawn in the widescreen picture, relative to its DS x */
int gpu2d_obj_wide_dx(int e, int i) { return g_objdx_ext + g_objdx_e[e][i & 127]; }
typedef struct { u16 a0, a1, a2; s16 x; } ExtraObj;   /* filler copies for stretched bars */
static ExtraObj g_extra[64];
static int g_nextra;
/* widescreen side-fill state (defined with the seam logic further down) */
static int g_mirror_l_get(int e), g_mirror_r_get(int e), g_seam_l_get(int e), g_seam_r_get(int e);
static s16 g_flat_row(int e, int side, int y);
extern u16 g_3d_wide[192][WMAX];
extern u8 g_3d_wide_alpha[192][WMAX];
extern int g_3d_wide_ext;

/* Which of two pixels at the same priority is in front: sprites, then BG0..BG3, then
 * the backdrop (layer numbers: 0-3 BG, 4 OBJ, 5 backdrop). */
static inline int layer_rank(int layer) { return layer == 4 ? -1 : layer; }
static inline void put(Line2 *L, int x, u16 color, int prio, int layer, int semi, int alpha) {
    int r = layer_rank(layer);
    if (prio < g_top[x].prio || (prio == g_top[x].prio && r < layer_rank(g_top[x].layer))) {
        g_bot[x] = g_top[x];
        g_top[x] = (Px){color, (u8)prio, (u8)layer, (u8)alpha, (u8)(semi & 1), (u8)(semi >> 1)};
    } else if (prio < g_bot[x].prio || (prio == g_bot[x].prio && r < layer_rank(g_bot[x].layer))) {
        g_bot[x] = (Px){color, (u8)prio, (u8)layer, (u8)alpha, (u8)(semi & 1), (u8)(semi >> 1)};
    }
}

/* ------------------------------------------------------------------ BGs */
static void bg_text(Line2 *L, int e, int bg, int y, u8 *winmask) {
    u16 cnt = io16(e, 0x08 + bg * 2);
    u32 dc = io32(e, 0);
    int prio = cnt & 3;
    u32 charbase = ((cnt >> 2) & 15) * 0x4000 + (e ? 0 : ((dc >> 24) & 7) * 0x10000);
    u32 scrbase = ((cnt >> 8) & 31) * 0x800 + (e ? 0 : ((dc >> 27) & 7) * 0x10000);
    int c256 = cnt & 0x80, size = cnt >> 14;
    int w = (size & 1) ? 512 : 256, hgt = (size & 2) ? 512 : 256;
    int hofs = io16(e, 0x10 + bg * 4) & 0x1FF, vofs = io16(e, 0x12 + bg * 4) & 0x1FF;
    int extpal = (dc >> 30) & 1;
    int slot = bg;
    if (bg < 2 && (cnt & 0x2000)) slot = bg + 2;
    int yy = (y + vofs) & (hgt - 1);
    u32 last_me = ~0u; u16 ent = 0; const u8 *row = NULL;
    for (int x = 0; x < g_W; x++) {
        if (!(winmask[x] & (1 << bg))) continue;
        int xx = (g_xs[x] + hofs) & (w - 1);
        u32 block = 0;
        if (xx >= 256) block += 1;
        if (yy >= 256) block += (w == 512) ? 2 : 1;
        u32 me = scrbase + block * 0x800 + ((yy & 255) >> 3) * 64 + ((xx & 255) >> 3) * 2;
        if (me != last_me) {   /* new tile: map entry and its pixel row (never crosses a VRAM page) */
            last_me = me;
            ent = rd16v(bgv(e, me));
            int tile = ent & 0x3FF, py = yy & 7;
            if (ent & 0x800) py = 7 - py;
            row = c256 ? bgv(e, charbase + tile * 64 + py * 8) : bgv(e, charbase + tile * 32 + py * 4);
        }
        int px = xx & 7;
        if (ent & 0x400) px = 7 - px;
        u16 col;
        if (c256) {
            u8 ci = row[px];
            if (!ci) continue;
            if (extpal) col = rd16v(&g_extpal_bg[e][slot * 0x2000 + ((ent >> 12) * 256 + ci) * 2]);
            else col = pal(e, ci);
        } else {
            u8 b = row[px >> 1];
            u8 ci = (px & 1) ? b >> 4 : b & 15;
            if (!ci) continue;
            col = pal(e, (ent >> 12) * 16 + ci);
        }
        put(L, x, col, prio, bg, 0, 31);
    }
}


static void bg_affine(Line2 *L, int e, int bg, int y, int ext, u8 *winmask) {
    u16 cnt = io16(e, 0x08 + bg * 2);
    u32 dc = io32(e, 0);
    int prio = cnt & 3, size = cnt >> 14, wrap = cnt & 0x2000;
    int k = bg - 2;
    s16 pa = (s16)io16(e, 0x20 + k * 16), pc = (s16)io16(e, 0x24 + k * 16);
    s32 rx = g_affx[e][k], ry = g_affy[e][k];
    u32 charbase = ((cnt >> 2) & 15) * 0x4000 + (e ? 0 : ((dc >> 24) & 7) * 0x10000);
    u32 scrbase = ((cnt >> 8) & 31) * 0x800 + (e ? 0 : ((dc >> 27) & 7) * 0x10000);
    int mode = 0;   /* 0 classic affine 8-bit map, 1 ext tiled 16-bit map, 2 bitmap 256, 3 bitmap direct */
    int w, h;
    if (!ext) { w = h = 128 << size; }
    else if (!(cnt & 0x80)) { mode = 1; w = h = 128 << size; }
    else {
        mode = (cnt & 4) ? 3 : 2;
        static const int bw[4] = {128, 256, 512, 512}, bh[4] = {128, 256, 256, 512};
        w = bw[size]; h = bh[size];
        scrbase = ((cnt >> 8) & 31) * 0x4000;
    }
    s32 rx0 = rx, ry0 = ry;
    for (int x = 0; x < g_W; x++) {
        rx = rx0 + g_xs[x] * pa; ry = ry0 + g_xs[x] * pc;
        if (!(winmask[x] & (1 << bg))) continue;
        int tx = rx >> 8, ty = ry >> 8;
        if (wrap) { tx &= w - 1; ty &= h - 1; }
        else if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
        u16 col;
        if (mode == 0) {
            u8 tile = *bgv(e, scrbase + (ty >> 3) * (w >> 3) + (tx >> 3));
            u8 ci = *bgv(e, charbase + tile * 64 + (ty & 7) * 8 + (tx & 7));
            if (!ci) continue;
            col = pal(e, ci);
        } else if (mode == 1) {
            u16 ent = rd16v(bgv(e, scrbase + ((ty >> 3) * (w >> 3) + (tx >> 3)) * 2));
            int px = tx & 7, py = ty & 7;
            if (ent & 0x400) px = 7 - px;
            if (ent & 0x800) py = 7 - py;
            u8 ci = *bgv(e, charbase + (ent & 0x3FF) * 64 + py * 8 + px);
            if (!ci) continue;
            if ((dc >> 30) & 1) col = rd16v(&g_extpal_bg[e][bg * 0x2000 + ((ent >> 12) * 256 + ci) * 2]);
            else col = pal(e, ci);
        } else if (mode == 2) {
            u8 ci = *bgv(e, scrbase + ty * w + tx);
            if (!ci) continue;
            col = pal(e, ci);
        } else {
            u16 v = rd16v(bgv(e, scrbase + (ty * w + tx) * 2));
            if (!(v & 0x8000)) continue;
            col = v;
        }
        put(L, x, col, prio, bg, 0, 31);
    }
}

static void bg_3d(Line2 *L, int y, u8 *winmask) {
    u16 cnt = io16(0, 0x08);
    int prio = cnt & 3;
    for (int x = 0; x < g_W; x++) {
        if (!(winmask[x] & 1)) continue;
        u16 c; u8 a;
        if (g_wide3d) { c = g_3d_wide[y][x]; a = g_3d_wide_alpha[y][x]; }
        else { c = g_3d_line[y][g_xs[x]]; a = g_3d_alpha[y][g_xs[x]]; }
        if (!(c & 0x8000)) continue;
        put(L, x, c & 0x7FFF, prio, 0, 2, a);
    }
}

/* ------------------------------------------------------------- sprites */
static const int obj_w[4][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}, {8, 8, 8, 8}};
static const int obj_h[4][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}, {8, 8, 8, 8}};
/* Sprite i's opaque texels relative to its top-left corner (menu focus); 0 if none.
 * Affine sprites report their whole box. */
int gpu2d_obj_tight(int e, int i, int *x0, int *y0, int *x1, int *y1) {
    e &= 1; i &= 127;
    s16 *t = g_obj_tight[e][i];
    if (g_obj_tight_at[e][i] != g_obj_tight_frame) {
        g_obj_tight_at[e][i] = g_obj_tight_frame;
        const u8 *oam = &g_oam[e ? 0x400 : 0];
        u16 a0 = rd16v((u8 *)&oam[i * 8]), a1 = rd16v((u8 *)&oam[i * 8 + 2]), a2 = rd16v((u8 *)&oam[i * 8 + 4]);
        int shape = (a0 >> 14) & 3, sz = (a1 >> 14) & 3;
        int w = obj_w[shape][sz], h = obj_h[shape][sz];
        t[0] = t[1] = 999; t[2] = t[3] = -999;
        if ((a0 & 0x100) || ((a0 >> 10) & 3) == 3) { t[0] = 0; t[1] = 0; t[2] = (s16)w; t[3] = (s16)h; if (a0 & 0x200) { t[2] *= 2; t[3] *= 2; } }
        else {
            u32 dc = io32(e, 0);
            int map1d = dc & 0x10, bound = map1d ? 32 << ((dc >> 20) & 3) : 32, c256 = a0 & 0x2000, tile = a2 & 0x3FF;
            for (int ty = 0; ty < h; ty++)
                for (int tx = 0; tx < w; tx++) {
                    u32 tnum; int ci;
                    if (c256) {
                        tnum = map1d ? tile * (bound / 32) + ((ty >> 3) * (w >> 3) + (tx >> 3)) * 2 : (tile & ~1u) + (ty >> 3) * 32 + (tx >> 3) * 2;
                        ci = *objv(e, tnum * 32 + (ty & 7) * 8 + (tx & 7));
                    } else {
                        tnum = map1d ? tile * (bound / 32) + (ty >> 3) * (w >> 3) + (tx >> 3) : tile + (ty >> 3) * 32 + (tx >> 3);
                        u8 b = *objv(e, tnum * 32 + (ty & 7) * 4 + ((tx & 7) >> 1));
                        ci = (tx & 1) ? b >> 4 : b & 15;
                    }
                    if (!ci) continue;
                    int X = (a1 & 0x1000) ? w - 1 - tx : tx, Y = (a1 & 0x2000) ? h - 1 - ty : ty;
                    if (X < t[0]) t[0] = (s16)X; if (X >= t[2]) t[2] = (s16)(X + 1);
                    if (Y < t[1]) t[1] = (s16)Y; if (Y >= t[3]) t[3] = (s16)(Y + 1);
                }
        }
    }
    if (t[2] <= t[0]) return 0;
    *x0 = t[0]; *y0 = t[1]; *x1 = t[2]; *y1 = t[3]; return 1;
} 

/* Sprite i's picture (a plain, non-rotated sprite, as its tiles and palette hold it now):
 * ARGB, transparent texels 0, flips applied; *w x *h. 0 if it is affine or too big. */
int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph) {
    e &= 1; i &= 127;
    const u8 *oam = &g_oam[e ? 0x400 : 0];
    u16 a0 = rd16v((u8 *)&oam[i * 8]), a1 = rd16v((u8 *)&oam[i * 8 + 2]), a2 = rd16v((u8 *)&oam[i * 8 + 4]);
    if ((a0 & 0x100) || ((a0 >> 10) & 3) >= 2) return 0;   /* (affine, window or bitmap) */
    int shape = (a0 >> 14) & 3, sz = (a1 >> 14) & 3, w = obj_w[shape][sz], h = obj_h[shape][sz];
    if (w > maxw || h > maxh) return 0;
    u32 dc = io32(e, 0);
    int map1d = dc & 0x10, bound = map1d ? 32 << ((dc >> 20) & 3) : 32, c256 = a0 & 0x2000, tile = a2 & 0x3FF, palno = a2 >> 12;
    int extpal = (dc >> 31) & 1;
    for (int ty = 0; ty < h; ty++)
        for (int tx = 0; tx < w; tx++) {
            u32 tnum; int ci; u16 col;
            if (c256) {
                tnum = map1d ? tile * (bound / 32) + ((ty >> 3) * (w >> 3) + (tx >> 3)) * 2 : (tile & ~1u) + (ty >> 3) * 32 + (tx >> 3) * 2;
                ci = *objv(e, tnum * 32 + (ty & 7) * 8 + (tx & 7));
                col = ci ? (extpal ? rd16v(&g_extpal_obj[e][(palno * 256 + ci) * 2]) : objpal(e, ci)) : 0;
            } else {
                tnum = map1d ? tile * (bound / 32) + (ty >> 3) * (w >> 3) + (tx >> 3) : tile + (ty >> 3) * 32 + (tx >> 3);
                u8 b = *objv(e, tnum * 32 + (ty & 7) * 4 + ((tx & 7) >> 1));
                ci = (tx & 1) ? b >> 4 : b & 15;
                col = ci ? objpal(e, palno * 16 + ci) : 0;
            }
            int X = (a1 & 0x1000) ? w - 1 - tx : tx, Y = (a1 & 0x2000) ? h - 1 - ty : ty;
            u32 r = (col & 31) * 255 / 31, g = ((col >> 5) & 31) * 255 / 31, bl = ((col >> 10) & 31) * 255 / 31;
            out[Y * w + X] = ci ? 0xFF000000u | r << 16 | g << 8 | bl : 0;
        }
    *pw = w; *ph = h;
    return 1;
}

/* OBJ line buffer: sprites resolve among themselves first (lowest priority
 * value wins, then lowest OAM index); only the winner reaches compositing. */
static inline void obj_put(Line2 *L, int x, u16 col, int prio, int semi, int alpha) {
    if (!g_ohas[x] || prio < g_oprio[x]) {
        g_ohas[x] = 1; g_ocol[x] = col; g_oprio[x] = (u8)prio; g_osemi[x] = (u8)semi; g_oalpha[x] = (u8)alpha;
    }
}

/* sprites the port hides (per engine, a bit per OAM entry; set by assist.c: the
 * file screen's Nintendo WFC Setup button) */
u32 g_obj_hide[2][4];
int g_dim3d[2];   /* the 3D picture darkened by the port (0..16), e.g. behind the pause screen */
static void render_obj(Line2 *L, int e, int y, u8 *winmask) {
    u32 dc = io32(e, 0);
    const u8 *oam = &g_oam[e ? 0x400 : 0];
    int map1d = dc & 0x10;
    int bound = map1d ? 32 << ((dc >> 20) & 3) : 32;
    int extpal = (dc >> 31) & 1;
    memset(g_objwin, 0, g_W);
    memset(g_ohas, 0, g_W);
    for (int i = 0; i < 128 + g_nextra; i++) {
        u16 a0, a1, a2;
        int xpos;   /* where the sprite's left edge lands in this pass */
        if (i < 128) {
            a0 = rd16v((u8 *)&oam[i * 8]); a1 = rd16v((u8 *)&oam[i * 8 + 2]); a2 = rd16v((u8 *)&oam[i * 8 + 4]);
            int ox = a1 & 0x1FF; if (ox >= 256) ox -= 512;
            xpos = ox + g_ext + g_objdx[i];
        } else {
            const ExtraObj *xo = &g_extra[i - 128];
            a0 = xo->a0; a1 = xo->a1; a2 = xo->a2; xpos = xo->x;
        }
        if (i < 128 && (g_obj_hide[e][i >> 5] >> (i & 31) & 1)) continue;
        int affine = a0 & 0x100;
        if (!affine && (a0 & 0x200)) continue;   /* hidden */
        int shape = (a0 >> 14) & 3, sz = (a1 >> 14) & 3;
        int w = obj_w[shape][sz], h = obj_h[shape][sz];
        int dbl = affine && (a0 & 0x200);
        int bw = dbl ? w * 2 : w, bh = dbl ? h * 2 : h;
        int oy = a0 & 0xFF;
        if (oy >= 192) oy -= 256;
        int ly = y - oy;
        if (ly < 0 || ly >= bh) continue;
        int ox = xpos;
        int mode = (a0 >> 10) & 3;   /* 0 normal, 1 semi-transparent, 2 window, 3 bitmap */
        if (mode == 3 && g_job_nobitmap) continue;
        int c256 = a0 & 0x2000;
        int prio = (a2 >> 10) & 3;
        int palno = a2 >> 12;
        int tile = a2 & 0x3FF;
        s16 pa = 256, pb = 0, pc = 0, pd = 256;
        if (affine) {
            int grp = (a1 >> 9) & 31;
            pa = (s16)rd16v((u8 *)&oam[grp * 32 + 6]); pb = (s16)rd16v((u8 *)&oam[grp * 32 + 14]);
            pc = (s16)rd16v((u8 *)&oam[grp * 32 + 22]); pd = (s16)rd16v((u8 *)&oam[grp * 32 + 30]);
        }
        u32 row_key = ~0u; const u8 *trow = NULL;
        int lx0 = ox < 0 ? -ox : 0, lx1 = ox + bw > g_W ? g_W - ox : bw;
        for (int lx = lx0; lx < lx1; lx++) {
            int x = ox + lx;
            int tx, ty;
            if (affine) {
                int cx = lx - bw / 2, cy = ly - bh / 2;
                tx = ((pa * cx + pb * cy) >> 8) + w / 2;
                ty = ((pc * cx + pd * cy) >> 8) + h / 2;
                if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            } else {
                tx = (a1 & 0x1000) ? w - 1 - lx : lx;
                ty = (a1 & 0x2000) ? h - 1 - ly : ly;
            }
            u16 col;
            int alpha = 31;
            if (mode == 3) {   /* bitmap sprite */
                u32 addr;
                if (dc & 0x40) addr = tile * (((dc >> 22) & 1) ? 256 : 128) + (ty * w + tx) * 2;
                else if (dc & 0x20) addr = ((tile & 0x1F) * 16 + (tile & ~0x1Fu) * 128) + (ty * 256 + tx) * 2;
                else addr = ((tile & 0x0F) * 16 + (tile & ~0x0Fu) * 128) + (ty * 128 + tx) * 2;
                u16 v = rd16v(objv(e, addr));
                if (!(v & 0x8000)) continue;
                col = v;
                alpha = palno;
            } else if (!affine) {
                /* tiled, not rotated: the 8-pixel row of the current tile is fetched once */
                u32 key = (u32)(ty << 16) | (u32)(tx >> 3);
                if (key != row_key) {
                    row_key = key;
                    u32 tnum;
                    if (c256) {
                        if (map1d) tnum = tile * (bound / 32) + ((ty >> 3) * (w >> 3) + (tx >> 3)) * 2;
                        else tnum = (tile & ~1u) + (ty >> 3) * 32 + (tx >> 3) * 2;
                        trow = objv(e, tnum * 32 + (ty & 7) * 8);
                    } else {
                        if (map1d) tnum = tile * (bound / 32) + (ty >> 3) * (w >> 3) + (tx >> 3);
                        else tnum = tile + (ty >> 3) * 32 + (tx >> 3);
                        trow = objv(e, tnum * 32 + (ty & 7) * 4);
                    }
                }
                u8 ci = c256 ? trow[tx & 7] : ((tx & 1) ? trow[(tx & 7) >> 1] >> 4 : trow[(tx & 7) >> 1] & 15);
                if (!ci) continue;
                if (mode == 2) { g_objwin[x] = 1; continue; }
                col = c256 ? (extpal ? rd16v(&g_extpal_obj[e][(palno * 256 + ci) * 2]) : objpal(e, ci)) : objpal(e, palno * 16 + ci);
            } else {
                u32 tnum, addr;
                if (c256) {
                    if (map1d) tnum = tile * (bound / 32) + ((ty >> 3) * (w >> 3) + (tx >> 3)) * 2;
                    else tnum = (tile & ~1u) + (ty >> 3) * 32 + (tx >> 3) * 2;
                    addr = tnum * 32 + (ty & 7) * 8 + (tx & 7);
                    u8 ci = *objv(e, addr);
                    if (!ci) continue;
                    if (mode == 2) { g_objwin[x] = 1; continue; }
                    col = extpal ? rd16v(&g_extpal_obj[e][(palno * 256 + ci) * 2]) : objpal(e, ci);
                } else {
                    if (map1d) tnum = tile * (bound / 32) + (ty >> 3) * (w >> 3) + (tx >> 3);
                    else tnum = tile + (ty >> 3) * 32 + (tx >> 3);
                    addr = tnum * 32 + (ty & 7) * 4 + ((tx & 7) >> 1);
                    u8 b = *objv(e, addr);
                    u8 ci = (tx & 1) ? b >> 4 : b & 15;
                    if (!ci) continue;
                    if (mode == 2) { g_objwin[x] = 1; continue; }
                    col = objpal(e, palno * 16 + ci);
                }
            }
            obj_put(L, x, col, prio, mode == 1 || mode == 3, alpha);
        }
    }
    for (int x = 0; x < g_W; x++)
        if (g_ohas[x] && (winmask[x] & 0x10)) put(L, x, g_ocol[x], g_oprio[x], 4, g_osemi[x], g_oalpha[x]);
}

/* -------------------------------------------------------------- windows */
static void build_winmask(Line2 *L, int e, int y, u8 *mask) {
    u32 dc = io32(e, 0);
    if (!(dc & 0xE000)) { memset(mask, 0x3F, g_W); return; }
    u16 winin = io16(e, 0x48), winout = io16(e, 0x4A);
    for (int x = 0; x < g_W; x++) mask[x] = winout & 0x3F;
    if ((dc & 0x8000) && g_objwin[0] + 1) {
        for (int x = 0; x < g_W; x++) if (g_objwin[x]) mask[x] = (winout >> 8) & 0x3F;
    }
    for (int w = 1; w >= 0; w--) {
        if (!(dc & (0x2000 << w))) continue;
        u16 h = io16(e, 0x40 + w * 2), v = io16(e, 0x44 + w * 2);
        int x1 = h >> 8, x2 = h & 0xFF, y1 = v >> 8, y2 = v & 0xFF;
        int iny = (y1 <= y2) ? (y >= y1 && y < y2) : (y >= y1 || y < y2);
        if (!iny) continue;
        /* a window spanning (nearly) the whole DS width (cutscene letterbox: x 1..255)
         * means the whole picture, so it spans the widescreen picture too */
        int full = g_W > 256 && x1 <= 8 && x2 >= 248 && x1 < x2;
        for (int X = 0; X < g_W; X++) {
            int x = full ? 128 : g_xs[X];
            int inx = (x1 <= x2) ? (x >= x1 && x < x2) : (x >= x1 || x < x2);
            if (inx) mask[X] = (winin >> (w * 8)) & 0x3F;
        }
    }
}

/* ------------------------------------------------------------- compose */
static inline u32 rgb(u16 c) {
    u32 r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2);
}
static inline u16 blend(u16 a, u16 b, int ea, int eb) {
    int r = ((a & 31) * ea + (b & 31) * eb) >> 4, g = (((a >> 5) & 31) * ea + ((b >> 5) & 31) * eb) >> 4;
    int bl = (((a >> 10) & 31) * ea + ((b >> 10) & 31) * eb) >> 4;
    if (r > 31) r = 31; if (g > 31) g = 31; if (bl > 31) bl = 31;
    return (u16)(r | g << 5 | bl << 10);
}
static inline u16 bright(u16 c, int ev, int up) {
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    if (up) { r += ((31 - r) * ev) >> 4; g += ((31 - g) * ev) >> 4; b += ((31 - b) * ev) >> 4; }
    else { r -= (r * ev) >> 4; g -= (g * ev) >> 4; b -= (b * ev) >> 4; }
    return (u16)(r | g << 5 | b << 10);
}

static int g_layer_mask = -1;   /* debug: PH_LAYERS=hex mask (bits 0-3 BG, 4 OBJ) per engine */

/* Layer jobs: the single-screen compositor asks for pictures of chosen layers of one
 * engine (bits 0-3 BG0-3, bit 4 OBJ), at the DS width or the widescreen width, with
 * the backdrop transparent (alpha 0). They are rendered with the frame. */
#include "layers.h"
/* (g_ljobs / g_nljobs live in single.c, outside the save states' memory: they point at single.c's pictures, which a
 * later build may move; the compositor asks again every frame) */
static int g_job_layers = 0x1F, g_job_transparent;

/* ---- the high-resolution 3D view ----
 * While engine A's picture for the presentation is drawn (g_mark_on), each pixel
 * notes whether it shows the 3D layer and how: 1 the 3D colour (maybe brightened /
 * darkened), 2 the 3D colour blended by its own alpha with what is under it, 3 blended
 * by the BLDALPHA factors. gpu2d_hd_picture then rebuilds that picture at the 3D
 * engine's high resolution, taking those pixels from the high-resolution render. */
static int g_mark_on, g_mark_w, g_mark_ext, g_mark_wide3d;
static u8 g_mk_kind[192 * WMAX], g_mk_eva[192 * WMAX], g_mk_evb[192 * WMAX], g_mk_br[192 * WMAX];
static u16 g_mk_below[192 * WMAX], g_mk_mb[192];
static void render_line(Line2 *L, int e, int y, u32 *out) {
    u32 dc = io32(e, 0);
    u8 *objtop = g_ext ? &g_objtop_w[e][y * g_W] : &g_objtop[e][y * 256];
    memset(objtop, 0, g_W);
    if (g_ext) {   /* flat-fill sides: every extension column samples this row's dominant colour */
        int sL = g_seam_l_get(e), eR = g_seam_r_get(e);
        if (g_mirror_l_get(e)) { s16 c = g_flat_row(e, 0, y); for (int X = sL; X < sL + g_ext; X++) g_xs[X] = c; }
        if (g_mirror_r_get(e)) { s16 c = g_flat_row(e, 1, y); for (int X = eR + g_ext; X < eR + 2 * g_ext; X++) g_xs[X] = c; }
    }
    if (g_layer_mask < 0) { const char *m = getenv("PH_LAYERS"); g_layer_mask = m ? (int)strtol(m, 0, 16) : 0x1F1F; }
    dc &= ~((u32)(~(g_layer_mask >> (e * 8)) & 0x1F) << 8);
    dc &= ~((u32)(~g_job_layers & 0x1F) << 8);
    { static int force = -1; if (force < 0) { const char *m = getenv("PH_FORCEBG"); force = m ? (int)strtol(m, 0, 16) : 0; }
      dc |= (u32)((force >> (e * 8)) & 0x1F) << 8; }
    int dispmode = (dc >> 16) & 3;
    if (dispmode == 0) { for (int x = 0; x < g_W; x++) out[x] = 0xFFFFFFFF; return; }
    if (e == 0 && dispmode == 2) {   /* VRAM display: an LCDC bank as a bitmap */
        int bank = (dc >> 18) & 3;
        for (int x = 0; x < g_W; x++) out[x] = rgb(rd16v(&g_vram[bank][(y * 256 + g_xs[x]) * 2]));
        return;
    }
    if (dc & 0x80) { for (int x = 0; x < g_W; x++) out[x] = 0xFFFFFFFF; return; }   /* forced blank */
    u16 back = pal(e, 0);
    u8 mask[WMAX];
    memset(mask, 0x3F, g_W);
    if ((dc & 0x9000) == 0x9000) {   /* OBJ window in use: a first sprite pass fills g_objwin */
        for (int x = 0; x < g_W; x++) { g_top[x] = (Px){back, 4, 5, 31, 0, 0}; g_bot[x] = g_top[x]; }
        render_obj(L, e, y, mask);
    } else memset(g_objwin, 0, g_W);
    build_winmask(L, e, y, mask);
    for (int x = 0; x < g_W; x++) { g_top[x] = (Px){back, 4, 5, 31, 0, 0}; g_bot[x] = g_top[x]; }
    int mode = dc & 7;
    for (int bg = 3; bg >= 0; bg--) {
        if (!(dc & (0x100 << bg))) continue;
        if (bg == 0 && e == 0 && (dc & 8)) { bg_3d(L, y, mask); continue; }
        int kind = 0;   /* 0 text, 1 affine, 2 extended */
        if (bg == 2) kind = (mode == 2 || mode == 4) ? 1 : (mode == 5 ? 2 : 0);
        if (bg == 3) kind = (mode == 1 || mode == 2) ? 1 : (mode >= 3 && mode <= 5) ? 2 : 0;
        if (mode == 6 && e == 0) { if (bg == 2) kind = 2; else if (bg != 0) continue; }
        if (kind == 2 && g_job_nobitmap && (io16(e, 0x08 + bg * 2) & 0x80)) continue;   /* bitmap BG */
        if (kind == 0) bg_text(L, e, bg, y, mask);
        else bg_affine(L, e, bg, y, kind == 2, mask);
    }
    if (dc & 0x1000) render_obj(L, e, y, mask);
    u16 bldcnt = io16(e, 0x50), bldalpha = io16(e, 0x52), bldy = io16(e, 0x54);
    int effect = (bldcnt >> 6) & 3;
    int eva = bldalpha & 31, evb = (bldalpha >> 8) & 31, evy = bldy & 31;
    if (eva > 16) eva = 16; if (evb > 16) evb = 16; if (evy > 16) evy = 16;
    u16 mb = io16(e, 0x6C);
    int dim_bg = -1;   /* with the port's dim on: the scene's own layer (3D, or the lowest background: the pause screen's captured field) */
    if (g_dim3d[e]) { int lp = -1; for (int bg = 0; bg < 4; bg++) if ((dc & (0x100u << bg)) && !(bg == 0 && e == 0 && (dc & 8)) && (int)(io16(e, 8 + bg * 2) & 3) >= lp) { lp = io16(e, 8 + bg * 2) & 3; dim_bg = bg; } }
    for (int x = 0; x < g_W; x++) {
        Px t = g_top[x], b = g_bot[x];
        u16 c = t.color;
        int over_bd = -1;   /* a layer job without the backdrop: how much of a blended pixel is the top layer (0..16), where only the backdrop is under it */
        int t1 = (bldcnt >> t.layer) & 1, t2 = (bldcnt >> (8 + b.layer)) & 1;
        int winfx = mask[x] & 0x20;
        if (t.is3d && t.alpha < 31 && t2) {
            int a = t.alpha;
            int r = ((t.color & 31) * (a + 1) + (b.color & 31) * (31 - a)) >> 5;
            int g = (((t.color >> 5) & 31) * (a + 1) + ((b.color >> 5) & 31) * (31 - a)) >> 5;
            int bb = (((t.color >> 10) & 31) * (a + 1) + ((b.color >> 10) & 31) * (31 - a)) >> 5;
            c = (u16)(r | g << 5 | bb << 10);
        } else if (t.semi && t2) {
            int ea = t.layer == 4 && t.alpha < 31 ? t.alpha + 1 : eva;
            c = blend(t.color, b.color, ea, t.layer == 4 && t.alpha < 31 ? 16 - (t.alpha + 1) : evb);
            if (b.layer == 5) over_bd = ea;
        } else if (winfx && t1) {
            if (effect == 1 && t2) { c = blend(t.color, b.color, eva, evb); if (b.layer == 5) over_bd = eva; }
            else if (effect == 2) c = bright(t.color, evy, 1);
            else if (effect == 3) c = bright(t.color, evy, 0);
        }
        if (g_mark_on) {
            int i = y * WMAX + x, k = 0, br = 0;
            if (t.is3d) {
                if (t.alpha < 31 && t2) k = 2;
                else if (winfx && t1 && effect == 1 && t2) k = 3;
                else { k = 1; if (winfx && t1 && (effect == 2 || effect == 3)) br = (effect == 2 ? 0x20 : 0x40) | evy; }
                g_mk_below[i] = b.color; g_mk_eva[i] = (u8)eva; g_mk_evb[i] = (u8)evb;
            }
            g_mk_kind[i] = (u8)k; g_mk_br[i] = (u8)br;
            if (x == 0) g_mk_mb[y] = mb;
        }
        if (g_dim3d[e] && ((t.is3d && !(t.alpha < 31 && t2)) || (!t.is3d && t.layer == dim_bg))) {   /* the port's dim (the pause screen, assist.c) */
            c = bright(c, g_dim3d[e], 0);
            if (g_mark_on) { int i = y * WMAX + x; if (g_mk_kind[i] == 1 && !g_mk_br[i]) g_mk_br[i] = (u8)(0x40 | g_dim3d[e]); }
        }
        int mmode = (mb >> 14) & 3, mf = mb & 31;
        if (mf > 16) mf = 16;
        if (mmode == 1) c = bright(c, mf, 1);
        else if (mmode == 2) c = bright(c, mf, 0);
        /* (a layer blended over the bare backdrop, like Spirit Tracks' fade sheet on the touch screen, at
         * 0% while nothing fades: in a job the backdrop is see-through, so the layer keeps its own share) */
        if (g_job_transparent && over_bd >= 0) {
            u32 a = over_bd >= 16 ? 255u : (u32)over_bd * 255u / 16u;
            u16 tc = t.color;
            if (mmode == 1) tc = bright(tc, mf, 1); else if (mmode == 2) tc = bright(tc, mf, 0);
            out[x] = a ? (rgb(tc) & 0x00FFFFFF) | a << 24 : (rgb(c) & 0x00FFFFFF);
        } else
        out[x] = (g_job_transparent && t.layer == 5) ? (rgb(c) & 0x00FFFFFF) : rgb(c);
        if (t.layer == 4) objtop[x] = 1;
    }
}

static void reset_affine(int e) {
    Line2 *L = &g_l2_main;
    for (int k = 0; k < 2; k++) {
        u32 xr = io32(e, 0x28 + k * 16), yr = io32(e, 0x2C + k * 16);
        g_affx[e][k] = (s32)(xr << 4) >> 4;
        g_affy[e][k] = (s32)(yr << 4) >> 4;
    }
}
/* The lines of a picture are drawn in bands on the worker pool: each band starts
 * from this thread's column slicing and the affine reference points advanced to
 * its first line (they only step by the per-line increments within a frame). */
typedef struct { int e; u32 *out; int stride; const s16 *xs; s32 ax[2], ay[2]; } EngJob;
static void engine_band(void *ctx, int k, int n) {
    const EngJob *J = ctx;
    int e = J->e, y0 = 192 * k / n, y1 = 192 * (k + 1) / n;
    Line2 *L = &g_l2_band[k];
    memcpy(g_xs, J->xs, sizeof g_xs);
    for (int b = 0; b < 2; b++) {
        g_affx[e][b] = J->ax[b] + y0 * (s16)io16(e, 0x22 + b * 16);
        g_affy[e][b] = J->ay[b] + y0 * (s16)io16(e, 0x26 + b * 16);
    }
    for (int y = y0; y < y1; y++) {
        render_line(L, e, y, &J->out[y * J->stride]);
        for (int b = 0; b < 2; b++) {
            g_affx[e][b] += (s16)io16(e, 0x22 + b * 16);
            g_affy[e][b] += (s16)io16(e, 0x26 + b * 16);
        }
    }
}
void pool_run(void (*fn)(void *, int, int), void *ctx);
int pool_size(void);
void pool_run_n(void (*fn)(void *, int, int), void *ctx, int bands);
static void render_engine(int e, u32 *out, int stride) {
    reset_affine(e);
    Line2 *L = &g_l2_main;
    EngJob J = {e, out, stride, g_xs, {g_affx[e][0], g_affx[e][1]}, {g_affy[e][0], g_affy[e][1]}};
    int n = pool_size() * 2; if (n > MAX_BANDS2) n = MAX_BANDS2;
    pool_run_n(engine_band, &J, n);
}

/* ---- widescreen HUD layout ----
 * Sprites are grouped into clusters of touching/overlapping rectangles. A cluster
 * that sits against the left edge (and stays in the left half) moves left by ext;
 * likewise on the right. A cluster spanning the whole width near the top or bottom
 * (a bar) is split: members in the left half move left, members in the right half
 * move right, and the gaps are filled with copies of its most repeated piece.
 * Everything else (dialogue boxes, centred menus) stays centred. Moved rectangles
 * are recorded so touches on them map back to where the game expects them. */
typedef struct { s16 x0, y0, x1, y1, dx; } HudRect;
static HudRect g_hud[2][128];
static int g_nhud[2];
u32 g_screen_wide[2][192 * WIDE_WMAX];
int g_screen_wide_w = 256, g_screen_wide_ext = 0;

static int uf_find(int *par, int v) { while (par[v] != v) v = par[v] = par[par[v]]; return v; }

static short g_anch[2][32][5]; static int g_nanch[2];   /* the edge-anchored HUD groups of the last layout, per engine */
static void obj_layout(int e, int ext) {
    const u8 *oam = &g_oam[e ? 0x400 : 0];
    memset(g_objdx, 0, sizeof g_objdx);
    g_nextra = 0; g_nhud[e] = 0;
    if (ext <= 0) return;
    int x0[128], y0[128], x1[128], y1[128], vis[128], par[128], root[128];
    for (int i = 0; i < 128; i++) {
        u16 a0 = rd16v((u8 *)&oam[i * 8]), a1 = rd16v((u8 *)&oam[i * 8 + 2]);
        int affine = a0 & 0x100;
        vis[i] = 0; par[i] = i;
        if (!affine && (a0 & 0x200)) continue;
        int shape = (a0 >> 14) & 3, sz = (a1 >> 14) & 3;
        if (shape == 3) continue;
        int w = obj_w[shape][sz], h = obj_h[shape][sz];
        if (affine && (a0 & 0x200)) { w *= 2; h *= 2; }
        int oy = a0 & 0xFF; if (oy >= 192) oy -= 256;
        int ox = a1 & 0x1FF; if (ox >= 256) ox -= 512;
        if (oy + h <= 0 || oy >= 192) continue;
        /* wholly beside the DS screen (HUD buttons slid out for a cutscene): keep it
         * beyond the edge of the wider picture too, or the extra columns reveal it */
        if (ox + w <= 0) { g_objdx[i] = (s16)-ext; continue; }
        if (ox >= 256) { g_objdx[i] = (s16)ext; continue; }
        vis[i] = 1; x0[i] = ox; y0[i] = oy; x1[i] = ox + w; y1[i] = oy + h;
    }
    /* union-find over touching rectangles (1 px tolerance). First only sprites with
     * the same palette (one HUD element), then touching groups of different palettes
     * as long as the result stays HUD-sized: a dialogue box that overlaps the Menu
     * button doesn't swallow it. */
    int pal[128], gy0[128], gy1[128], gx0[128], gx1[128];
    for (int i = 0; i < 128; i++) pal[i] = rd16v((u8 *)&oam[i * 8 + 4]) >> 12;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) for (int i = 0; i < 128; i++) if (vis[i]) {   /* group heights after pass 0 */
            int r = uf_find(par, i);
            if (r == i) { gy0[r] = y0[i]; gy1[r] = y1[i]; gx0[r] = x0[i]; gx1[r] = x1[i]; }
        }
        if (pass) for (int i = 0; i < 128; i++) if (vis[i]) {
            int r = uf_find(par, i);
            if (y0[i] < gy0[r]) gy0[r] = y0[i];
            if (y1[i] > gy1[r]) gy1[r] = y1[i];
            if (x0[i] < gx0[r]) gx0[r] = x0[i];
            if (x1[i] > gx1[r]) gx1[r] = x1[i];
        }
        for (int i = 0; i < 128; i++) {
            if (!vis[i]) continue;
            for (int j = i + 1; j < 128; j++) {
                if (!vis[j]) continue;
                if (!(x0[i] <= x1[j] + 4 && x0[j] <= x1[i] + 4 && y0[i] <= y1[j] + 1 && y0[j] <= y1[i] + 1)) continue;
                int a = uf_find(par, i), b = uf_find(par, j);
                if (a == b) continue;
                if (!pass) { if (pal[i] == pal[j]) par[b] = a; continue; }
                int ny0 = gy0[a] < gy0[b] ? gy0[a] : gy0[b], ny1 = gy1[a] > gy1[b] ? gy1[a] : gy1[b];
                /* a HUD-sized group against the screen edge (Menu, Items, hearts) never
                 * joins a bigger one of another palette (a dialogue box over it) */
                int ea = gy1[a] - gy0[a] <= 64 && (gx0[a] <= 1 || gx1[a] >= 255);
                int eb = gy1[b] - gy0[b] <= 64 && (gx0[b] <= 1 || gx1[b] >= 255);
                /* ... unless both sit against the same edge and neither reaches past the middle: then they
                 * are pieces of one side panel (Spirit Tracks' gear box: its lever is a small piece of
                 * another palette; split, the lever slid out to the wide edge and left the box behind) */
                int same_side = (gx1[a] >= 255 && gx1[b] >= 255 && gx0[a] >= 128 && gx0[b] >= 128) ||
                                (gx0[a] <= 1 && gx0[b] <= 1 && gx1[a] <= 128 && gx1[b] <= 128);
                if (ny1 - ny0 > 64 && (ea || eb) && !same_side) continue;
                par[b] = a; gy0[a] = ny0; gy1[a] = ny1;
                if (gx0[b] < gx0[a]) gx0[a] = gx0[b];
                if (gx1[b] > gx1[a]) gx1[a] = gx1[b];
            }
        }
    }
    int cx0[128], cy0[128], cx1[128], cy1[128], cn[128];
    short anch[32][5]; int nanch = 0;   /* (this frame's edge-anchored groups, for the next frame) */
    memset(cn, 0, sizeof cn);
    for (int i = 0; i < 128; i++) {
        if (!vis[i]) continue;
        int r = root[i] = uf_find(par, i);
        if (!cn[r]) { cx0[r] = x0[i]; cy0[r] = y0[i]; cx1[r] = x1[i]; cy1[r] = y1[i]; }
        else {
            if (x0[i] < cx0[r]) cx0[r] = x0[i];
            if (y0[i] < cy0[r]) cy0[r] = y0[i];
            if (x1[i] > cx1[r]) cx1[r] = x1[i];
            if (y1[i] > cy1[r]) cy1[r] = y1[i];
        }
        cn[r]++;
    }
    for (int r = 0; r < 128; r++) {
        if (!cn[r]) continue;
        int kind = 0;   /* 0 stay, 1 left, 2 right, 3 bar */
        int small = cy1[r] - cy0[r] <= 64;   /* HUD items; tall side panels stay with the screen */
        /* a panel the DS cuts at its edge (it runs past the screen: Spirit Tracks' gear box) is anchored
         * to that edge, tall or not: it moves with the edge of the wider picture, cut the same way */
        if (cx1[r] > 256 && cx0[r] >= 128) kind = 2;
        else if (cx0[r] < 0 && cx1[r] <= 128) kind = 1;
        else if (small && cx0[r] <= 8 && cx1[r] <= 128) kind = 1;
        else if (small && cx1[r] >= 248 && cx0[r] >= 128) kind = 2;
        else if (cx0[r] <= 4 && cx1[r] >= 252 && cy1[r] - cy0[r] <= 48 && (cy1[r] >= 176 || cy0[r] <= 16)) kind = 3;
        /* a piece that swings or slides near an edge (Spirit Tracks' whistle cord) stays anchored to the
         * edge it was anchored to last frame while it is still on that side, or it jumps by the whole
         * extension each time it crosses the line */
        if (!kind && cy1[r] - cy0[r] <= 128)   /* (the cord pulled long is taller than a HUD item) */
            for (int k = 0; k < g_nanch[e]; k++) {
                const short *q = g_anch[e][k];
                if (cx0[r] > q[2] + 8 || q[0] > cx1[r] + 8 || cy0[r] > q[3] + 8 || q[1] > cy1[r] + 8) continue;
                if (q[4] == 2 && cx0[r] >= 128 && cx1[r] >= 196) kind = 2;
                else if (q[4] == 1 && cx1[r] <= 128 && cx0[r] <= 60) kind = 1;
                if (kind) break;
            }
        if (kind == 1 || kind == 2) if (nanch < 32) { short *q = anch[nanch++]; q[0] = (short)cx0[r]; q[1] = (short)cy0[r]; q[2] = (short)cx1[r]; q[3] = (short)cy1[r]; q[4] = (short)kind; }
        if (!kind) continue;
        /* bars: the background pieces (the most repeated piece and the end caps) move
         * by half; the rest (buttons with their labels) are regrouped and each group
         * moves as a unit, or stays if it straddles the middle */
        int sub[128], bg_piece[128];
        if (kind == 3) {
            int rep_tile = -1, rep_n = 1;
            for (int i = 0; i < 128; i++) {
                if (!vis[i] || root[i] != r) continue;
                int n = 0;
                for (int j = 0; j < 128; j++)
                    if (vis[j] && root[j] == r && rd16v((u8 *)&oam[j * 8 + 4]) == rd16v((u8 *)&oam[i * 8 + 4])) n++;
                if (n > rep_n) { rep_n = n; rep_tile = rd16v((u8 *)&oam[i * 8 + 4]); }
            }
            for (int i = 0; i < 128; i++) {
                sub[i] = i;
                bg_piece[i] = vis[i] && root[i] == r &&
                              (rd16v((u8 *)&oam[i * 8 + 4]) == rep_tile || x0[i] <= 0 || x1[i] >= 256);
            }
            for (int i = 0; i < 128; i++) {
                if (!vis[i] || root[i] != r || bg_piece[i]) continue;
                for (int j = i + 1; j < 128; j++) {
                    if (!vis[j] || root[j] != r || bg_piece[j]) continue;
                    if (x0[i] <= x1[j] + 4 && x0[j] <= x1[i] + 4 && y0[i] <= y1[j] + 1 && y0[j] <= y1[i] + 1) {
                        int a = uf_find(sub, i), b = uf_find(sub, j);
                        if (a != b) sub[b] = a;
                    }
                }
            }
        }
        /* bars are cut once, at the column nearest the middle that no piece straddles
         * (a seam between two of the bar's pieces): everything left of it slides left,
         * the rest right, and the opening is filled with the bar's surface below. (Moving
         * pieces one by one tore the item bar apart: its bottle panel's end cap went
         * left, the panel stayed, and the world showed between.) */
        /* (a seam between two pieces of one palette is inside one panel or button: the sea's
         * Menu bar early in the game is two panels, green (Save .. Sea Chart, to x 143) and
         * blue (the Slate, empty slots); cut at 134, inside Sea Chart's label, its last
         * letters went right with the blue half and the world showed beside them. A seam
         * with the same palette on both sides costs 1 a pair, a piece cut through 100) */
        int cut = -1;
        if (kind == 3) {
            int bestc = 128, bestn = 1 << 30;
            for (int k = 0; k <= 64 && bestn; k++)
                for (int sgn = -1; sgn <= 1; sgn += 2) {
                    int c = 128 + sgn * k, n = 0;
                    for (int i = 0; i < 128; i++) {
                        if (!vis[i] || root[i] != r) continue;
                        if (x0[i] < c && x1[i] > c) { n += 100; continue; }
                        if (x1[i] < c - 1 || x1[i] > c) continue;
                        for (int j = 0; j < 128; j++)
                            if (vis[j] && root[j] == r && j != i && x0[j] >= c && x0[j] <= c + 1 && pal[j] == pal[i] &&
                                y0[j] < y1[i] && y0[i] < y1[j]) n++;
                    }
                    if (n < bestn) { bestn = n; bestc = c; }
                    if (!k) break;
                }
            cut = bestc;
        }
        /* two panels meet at the cut (each its own palette: the sea bar's green and blue halves):
         * the left one's end cap goes right with the other panel, and the opening is filled
         * with the left panel's surface, so each panel keeps its frame and the left one is
         * the one widened (filled with the right one's surface, it looked like a third panel) */
        int lpal = -1;
        if (cut >= 0) {
            int pn[2][16] = {{0}};
            for (int i = 0; i < 128; i++) if (vis[i] && root[i] == r) { if (x1[i] <= cut) pn[0][pal[i]]++; else if (x0[i] >= cut) pn[1][pal[i]]++; }
            int lp = 0, rp = 0;
            for (int k = 1; k < 16; k++) { if (pn[0][k] > pn[0][lp]) lp = k; if (pn[1][k] > pn[1][rp]) rp = k; }
            int adj = 0;   /* (and nothing of the left panel's palette goes on past the cut) */
            for (int i = 0; i < 128; i++) if (vis[i] && root[i] == r && pal[i] == lp && x0[i] >= cut) adj = 1;
            if (lp != rp && pn[0][lp] >= 2 && pn[1][rp] >= 2 && !adj) lpal = lp;
        }
        for (int i = 0; i < 128; i++) {
            if (!vis[i] || root[i] != r) continue;
            int dx = 0;
            if (kind == 1) dx = -ext;
            else if (kind == 2) dx = ext;
            else if (cut >= 0) {
                dx = x0[i] + x1[i] < 2 * cut ? -ext : ext;
                if (lpal >= 0 && pal[i] == lpal && x1[i] >= cut - 2 && x1[i] <= cut) dx = ext;   /* (the left panel's end, with the right one) */
            }
            else if (bg_piece[i]) dx = x1[i] <= 128 ? -ext : x0[i] >= 128 ? ext : 0;
            else {
                int g = uf_find(sub, i), gx0 = 999, gx1 = -999;
                for (int j = 0; j < 128; j++)
                    if (vis[j] && root[j] == r && !bg_piece[j] && uf_find(sub, j) == g) {
                        if (x0[j] < gx0) gx0 = x0[j];
                        if (x1[j] > gx1) gx1 = x1[j];
                    }
                dx = gx1 <= 128 ? -ext : gx0 >= 128 ? ext : 0;
            }
            g_objdx[i] = (s16)dx;
            if (dx && g_nhud[e] < 128)
                g_hud[e][g_nhud[e]++] = (HudRect){(s16)(x0[i] + ext + dx), (s16)y0[i], (s16)(x1[i] + ext + dx), (s16)y1[i], (s16)dx};
        }
        if (kind != 3) continue;
        int extra0 = g_nextra;
        /* bar: on each row of pieces (the bar's body, its top edge, ...), the most
         * repeated piece there (same tile/palette/size) fills the gaps the split left.
         * (Only the body's row was filled before: the top edge showed holes, e.g. by
         * the Menu bar's Collection and Sea Chart.) */
        int done_y[16], done_t[16], ndone = 0;
        for (int pass = 0; pass < 16; pass++) {
            int best = -1, bestn = 1;
            for (int i = 0; i < 128; i++) {
                if (!vis[i] || root[i] != r || (lpal >= 0 && pal[i] != lpal)) continue;
                int seen = 0;
                for (int k = 0; k < ndone; k++) if (done_y[k] == y0[i] * 256 + (y1[i] - y0[i]) && done_t[k] == rd16v((u8 *)&oam[i * 8 + 4])) seen = 1;
                if (seen) continue;
                int n = 0;
                for (int j = 0; j < 128; j++)
                    if (vis[j] && root[j] == r && y0[j] == y0[i] && x1[j] - x0[j] == x1[i] - x0[i] &&
                        y1[j] - y0[j] == y1[i] - y0[i] && rd16v((u8 *)&oam[j * 8 + 4]) == rd16v((u8 *)&oam[i * 8 + 4])) n++;
                if (n > bestn) { bestn = n; best = i; }
            }
            if (best < 0) break;
            done_t[ndone] = rd16v((u8 *)&oam[best * 8 + 4]);   /* (each repeated piece of a row: the item bar has two, its slots and its frame) */
            done_y[ndone++] = y0[best] * 256 + (y1[best] - y0[best]);
            int pw = x1[best] - x0[best];
            /* a row of the bar's own surface: its repeated piece spans a good part of the
             * bar (the Menu bar's body and top edge). A few repeated things on a row
             * (the item bar's bottles, an item's backing, digits) are not surface and
             * copies of them would be stamped into the gaps. */
            if (bestn * pw * 100 < 40 * (lpal >= 0 ? cut - cx0[r] : cx1[r] - cx0[r])) continue;   /* (two panels: the left one's width) */
            {   /* copies go at the piece's own spacing (the item bar's body pieces are
                 * 32 wide but repeat every 25: stamped at 32, the world showed between) */
                int xs[128], nx = 0, bt = rd16v((u8 *)&oam[best * 8 + 4]);
                for (int i = 0; i < 128; i++)
                    if (vis[i] && root[i] == r && y0[i] == y0[best] && y1[i] == y1[best] && rd16v((u8 *)&oam[i * 8 + 4]) == bt) xs[nx++] = x0[i];
                for (int i = 1; i < nx; i++) for (int j = i; j > 0 && xs[j - 1] > xs[j]; j--) { int t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t; }
                int d[128], nd = 0;
                for (int i = 1; i < nx; i++) if (xs[i] - xs[i - 1] >= 4) d[nd++] = xs[i] - xs[i - 1];
                for (int i = 1; i < nd; i++) for (int j = i; j > 0 && d[j - 1] > d[j]; j--) { int t = d[j]; d[j] = d[j - 1]; d[j - 1] = t; }
                if (nd && d[nd / 2] < pw) pw = d[nd / 2];
            }
            static u8 cover[WMAX];
            memset(cover, 0, sizeof cover);
            int lo = WMAX, hi = 0;
            for (int i = 0; i < 128; i++) {
                if (!vis[i] || root[i] != r || y1[i] <= y0[best] || y0[i] >= y1[best]) continue;
                int a = x0[i] + ext + g_objdx[i], b = x1[i] + ext + g_objdx[i];
                if (a < lo) lo = a;
                if (b > hi) hi = b;
                /* only the row's own pieces count as covering it: a button over the bar
                 * (Collection's bag) doesn't fill the bar behind it */
                if (y0[i] != y0[best] || y1[i] != y1[best]) continue;
                /* (and of those only the same piece: another piece's box on the row may be
                 * see-through where this one would show, the item bar's frame by its slots) */
                if (rd16v((u8 *)&oam[i * 8 + 4]) != rd16v((u8 *)&oam[best * 8 + 4])) continue;
                for (int x = a < 0 ? 0 : a; x < b && x < WMAX; x++) cover[x] = 1;
            }
            for (int x = lo < 0 ? 0 : lo; x < hi && x < WMAX && g_nextra < 64; x++) {
                if (cover[x]) continue;
                /* (a copy overlaps the one before as the game's own pieces do: a piece's edge
                 * column (the sea bar's green body has one) is then under its neighbour, as on
                 * the DS, where the first-listed piece covers the next one's edge) */
                int ov = (x1[best] - x0[best]) - pw;
                g_extra[g_nextra++] = (ExtraObj){rd16v((u8 *)&oam[best * 8]), rd16v((u8 *)&oam[best * 8 + 2]),
                                                 rd16v((u8 *)&oam[best * 8 + 4]), (s16)(x - (ov > 0 ? ov : 0))};
                for (int k = x; k < x + pw && k < WMAX; k++) cover[k] = 1;
            }
        }
        /* the opening still bare on the bar's middle row (a bar without a repeated
         * surface piece: the item bar, one set of pieces per slot)? Then it is filled
         * with copies of the slot next to the cut, its surface only (the palette that
         * covers most of the bar: item icons and digits are left out). */
        { static int lg = -1; if (lg < 0) lg = getenv("PH_BARLOG") != NULL;
          if (lg && cut >= 0) { static u64 last; extern u64 g_frames; if (g_frames - last >= 60) { last = g_frames;
            fprintf(stderr, "[bar] e%d cut %d ext %d box %d,%d-%d,%d\n", e, cut, ext, cx0[r], cy0[r], cx1[r], cy1[r]);
            for (int i = 0; i < 128; i++) if (vis[i] && root[i] == r) fprintf(stderr, "  #%d %d,%d-%d,%d pal %d tile %d dx %d\n", i, x0[i], y0[i], x1[i], y1[i], pal[i], rd16v((u8 *)&oam[i * 8 + 4]) & 0x3FF, g_objdx[i]); } } }
        if (cut >= 0) {
            int my = (cy0[r] + cy1[r]) / 2, g0 = cut, g1 = cut + 2 * ext, bare = 0;
            static u8 cov2[WMAX];
            memset(cov2, 0, sizeof cov2);
            for (int i = 0; i < 128; i++) {
                if (!vis[i] || root[i] != r || y0[i] > my || y1[i] <= my) continue;
                int a = x0[i] + ext + g_objdx[i], b = x1[i] + ext + g_objdx[i];
                for (int x = a < 0 ? 0 : a; x < b && x < WMAX; x++) cov2[x] = 1;
            }
            for (int k = extra0; k < g_nextra; k++) {
                const ExtraObj *xo = &g_extra[k];
                int sh = (xo->a0 >> 14) & 3, sz = (xo->a1 >> 14) & 3, w = obj_w[sh][sz], h = obj_h[sh][sz];
                int oy = xo->a0 & 0xFF; if (oy >= 192) oy -= 256;
                if (oy > my || oy + h <= my) continue;
                for (int x = xo->x < 0 ? 0 : xo->x; x < xo->x + w && x < WMAX; x++) cov2[x] = 1;
            }
            for (int x = g0; x < g1 && x < WMAX; x++) bare += !cov2[x];
            if (bare * 5 > (g1 - g0)) {
                int area[16] = {0}, surf = 0;
                for (int i = 0; i < 128; i++) if (vis[i] && root[i] == r) area[pal[i]] += (x1[i] - x0[i]) * (y1[i] - y0[i]);
                for (int p = 1; p < 16; p++) if (area[p] > area[surf]) surf = p;
                /* the slot left of the cut: its surface pieces that end at the cut */
                int P = 999;
                for (int i = 0; i < 128; i++)
                    if (vis[i] && root[i] == r && pal[i] == surf && x1[i] == cut && x1[i] - x0[i] < P) P = x1[i] - x0[i];
                if (P >= 4 && P < 999) {
                    g_nextra = extra0;   /* (the row fill's stamps go) */
                    int n0 = g_nextra;
                    for (int i = 0; i < 128 && g_nextra < 64; i++) {
                        if (!vis[i] || root[i] != r || pal[i] != surf || x0[i] < cut - P || x1[i] > cut) continue;
                        for (int k = 1; x0[i] + k * P < g1 && g_nextra < 64; k++)
                            g_extra[g_nextra++] = (ExtraObj){rd16v((u8 *)&oam[i * 8]), rd16v((u8 *)&oam[i * 8 + 2]),
                                                             rd16v((u8 *)&oam[i * 8 + 4]), (s16)(x0[i] + k * P)};
                    }
                    (void)n0;
                }
            }
        }
    }
    memcpy(g_anch[e], anch, sizeof anch); g_nanch[e] = nanch;
}

/* 9-slice seams per engine: columns [0, sL) stay at the far left, [sL, sL+pL) is
 * repeated across the left extension, [sL, eR) is the middle, [eR-pR, eR) is
 * repeated on the right and [eR, 256) stays at the far right. */
static int g_seam_l[2] = {8, 8}, g_seam_r[2] = {248, 248}, g_per_l[2] = {8, 8}, g_per_r[2] = {8, 8};
static int g_mirror_l[2], g_mirror_r[2];   /* no seamless strip: flat fill instead of repeat */
static s16 g_flat_l[2][192], g_flat_r[2][192]; /* per row: the column holding that row's dominant colour */

/* For each row, a column in [x0, x1) to fill the extension with: the strip's overall
 * background colour wherever the row contains it (so islands or icons that reach
 * the edge don't smear outward), otherwise the row's own most common colour (e.g.
 * rows that are all border). */
static void flat_columns(const u32 *img, int x0, int x1, s16 *out) {
    /* the most common colour in the whole strip */
    u32 bg = img[x0]; int bgn = 0;
    for (int t = 0; t < 64; t++) {   /* sample candidates from a spread of positions */
        int y = (t * 3) % 192, x = x0 + (t * 7) % (x1 - x0);
        u32 c = img[y * 256 + x]; int n = 0;
        if (g_seam_mask && g_seam_mask[y * 256 + x]) continue;
        for (int yy = 0; yy < 192; yy += 4)
            for (int xx = x0; xx < x1; xx += 2) n += img[yy * 256 + xx] == c && !(g_seam_mask && g_seam_mask[yy * 256 + xx]);
        if (n > bgn) { bgn = n; bg = c; }
    }
    for (int y = 0; y < 192; y++) {
        int pick = -1;
        for (int x = x0; x < x1 && pick < 0; x++)
            if (img[y * 256 + x] == bg && !(g_seam_mask && g_seam_mask[y * 256 + x])) pick = x;
        for (int x = 0; x < 256 && pick < 0; x++)   /* the backdrop colour elsewhere on the row */
            if (img[y * 256 + x] == bg && !(g_seam_mask && g_seam_mask[y * 256 + x])) pick = x;
        if (pick < 0) {   /* a shade close to it (striped or dithered backdrops), strip first */
            int bd = 61;
            for (int pass = 0; pass < 2 && pick < 0; pass++)
                for (int x = pass ? 0 : x0; x < (pass ? 256 : x1); x++) {
                    if (g_seam_mask && g_seam_mask[y * 256 + x]) continue;
                    u32 c = img[y * 256 + x];
                    int d = abs((int)(c & 0xFF) - (int)(bg & 0xFF)) + abs((int)((c >> 8) & 0xFF) - (int)((bg >> 8) & 0xFF)) +
                            abs((int)((c >> 16) & 0xFF) - (int)((bg >> 16) & 0xFF));
                    if (d < bd) { bd = d; pick = x; }
                }
        }
        if (pick < 0) {
            int bestn = 0; pick = x0;
            for (int x = x0; x < x1; x++) {
                if (g_seam_mask && g_seam_mask[y * 256 + x]) continue;
                int n = 0;
                for (int k = x0; k < x1; k++) n += img[y * 256 + k] == img[y * 256 + x] && !(g_seam_mask && g_seam_mask[y * 256 + k]);
                if (n > bestn) { bestn = n; pick = x; }
            }
        }
        out[y] = (s16)pick;
    }
}

/* How well the picture repeats with period p over [s, s+p) (lower = more seamless),
 * as the mean per-channel difference between column x and x+p (dir=+1) or x-p. */
static s64 seam_err(const u32 *img, int s, int p, int dir) {
    s64 err = 0, n = 0;
    for (int y = 0; y < 192; y += 2)
        for (int k = 0; k < p; k++) {
            int x = dir > 0 ? s + k : s - 1 - k, x2 = x + dir * p;
            if (x2 < 0 || x2 > 255) continue;
            if (g_seam_mask && (g_seam_mask[y * 256 + x] || g_seam_mask[y * 256 + x2])) continue;
            u32 a = img[y * 256 + x], b = img[y * 256 + x2];
            err += llabs((s64)(a & 0xFF) - (s64)(b & 0xFF)) + llabs((s64)((a >> 8) & 0xFF) - (s64)((b >> 8) & 0xFF)) +
                   llabs((s64)((a >> 16) & 0xFF) - (s64)((b >> 16) & 0xFF));
            n += 3;
        }
    return n ? err * 100 / n : 1 << 30;   /* hundredths of a level */
}

/* Pick, for each side, the strip nearest the edge whose content tiles seamlessly
 * (a repeating background texture), so the extension continues the backdrop
 * instead of smearing artwork. Sticky: the previous choice is kept while it is
 * still nearly as good, so the layout doesn't flicker. */
static void choose_seams(int e, const u32 *img, const u8 *mask) {
    static const int periods[3] = {8, 16, 32};
    g_seam_mask = mask;   /* judge the backgrounds, not the sprites over them */
    for (int side = 0; side < 2; side++) {
        int dir = side ? -1 : 1;
        int *seam = side ? &g_seam_r[e] : &g_seam_l[e], *per = side ? &g_per_r[e] : &g_per_l[e];
        s64 cur = seam_err(img, *seam, *per, dir);
        s64 best = (s64)1 << 40; int bs = *seam, bp = *per;
        for (int off = 8; off <= 72; off += 8) {
            int sx = side ? 256 - off : off;
            for (int k = 0; k < 3; k++) {
                s64 er = seam_err(img, sx, periods[k], dir);
                er = er + off * 4 + periods[k];   /* prefer strips near the edge, short periods */
                if (er < best) { best = er; bs = sx; bp = periods[k]; }
            }
        }
        if (best < cur * 3 / 4 || cur > 800) { *seam = bs; *per = bp; }
        /* nothing tiles cleanly (painted artwork rather than a tiled texture): fill each
         * row with its dominant colour from the 24 columns inside the edge strip */
        int *mir = side ? &g_mirror_r[e] : &g_mirror_l[e];
        s64 now = seam_err(img, *seam, *per, dir);
        if (now > 800) {
            *mir = 1; *seam = side ? 248 : 8; *per = 8;
            /* the strip next to the edge, or further in when sprites (a toolbar) cover it */
            int x0 = 8;
            for (int t = 8; t <= 80; t += 24) {
                int free = 0;
                for (int y = 0; y < 192; y += 4)
                    for (int k = t; k < t + 24; k += 2) free += !mask[y * 256 + (side ? 255 - k : k)];
                if (free * 2 >= 48 * 12) { x0 = t; break; }
            }
            if (side) flat_columns(img, 256 - x0 - 24, 256 - x0, g_flat_r[e]); else flat_columns(img, x0, x0 + 24, g_flat_l[e]);
        } else *mir = 0;
    }
}

static int g_mirror_l_get(int e) { return g_mirror_l[e]; }
static int g_mirror_r_get(int e) { return g_mirror_r[e]; }
static int g_seam_l_get(int e) { return g_seam_l[e]; }
static int g_seam_r_get(int e) { return g_seam_r[e]; }
static s16 g_flat_row(int e, int side, int y) { return side ? g_flat_r[e][y] : g_flat_l[e][y]; }

static void build_slice(int e, int ext) {
    Line2 *L = &g_l2_main;
    int sL = g_seam_l[e], eR = g_seam_r[e], pL = g_per_l[e], pR = g_per_r[e];
    int W = 256 + 2 * ext;
    for (int X = 0; X < W; X++) {
        int xs;
        if (!ext) xs = X;
        else if (X < sL) xs = X;
        else if (X < sL + ext) {   /* left fill, phase anchored at the content so that join is seamless */
            int d = sL + ext - 1 - X;
            xs = sL + (pL - 1 - d % pL);   /* flat-fill rows are patched per line */
        }
        else if (X < eR + ext) xs = X - ext;
        else if (X < eR + 2 * ext) {
            int d = X - eR - ext;
            xs = eR - pR + d % pR;
        }
        else xs = X - 2 * ext;
        g_xs[X] = (s16)xs;
    }
}

/* Output column on engine e's wide picture -> the DS touch column the game expects. */
int gpu2d_wide_to_ds(int e, int X, int Y) {
    int ext = g_screen_wide_ext, sL = g_seam_l[e], eR = g_seam_r[e];
    for (int i = 0; i < g_nhud[e]; i++) {
        const HudRect *h = &g_hud[e][i];
        if (X >= h->x0 && X < h->x1 && Y >= h->y0 && Y < h->y1) {
            int x = X - ext - h->dx;
            return x < 0 ? 0 : x > 255 ? 255 : x;
        }
    }
    if (!ext) return X < 0 ? 0 : X > 255 ? 255 : X;
    if (X < sL) return X < 0 ? 0 : X;
    if (X < sL + ext) return sL;
    if (X < eR + ext) return X - ext;
    if (X < eR + 2 * ext) return eR - 1;
    int x = X - 2 * ext;
    return x > 255 ? 255 : x;
}

static void run_layer_jobs(int e, int wide) {
    for (int k = 0; k < g_nljobs; k++) {
        LayerJob *j = &g_ljobs[k];
        if (j->engine != e || j->wide != wide || j->done) continue;
        g_job_layers = j->layers; g_job_transparent = !j->opaque; g_job_nobitmap = j->nobitmap;
        render_engine(e, j->out, g_W);
        j->w = g_W; j->ext = g_ext; j->done = 1;
        g_job_layers = 0x1F; g_job_transparent = 0; g_job_nobitmap = 0;
    }
}
static void run_normal_jobs(void) {
    /* DS-width jobs, and widescreen jobs when widescreen is off this frame */
    g_W = 256; g_ext = 0; g_wide3d = 0; g_nextra = 0;
    build_slice(0, 0);
    memset(g_objdx, 0, sizeof g_objdx);
    for (int e = 0; e < 2; e++) {
        run_layer_jobs(e, 0);
        for (int k = 0; k < g_nljobs; k++) if (g_ljobs[k].engine == e && !g_ljobs[k].done) {
            LayerJob *j = &g_ljobs[k];
            g_job_layers = j->layers; g_job_transparent = !j->opaque; g_job_nobitmap = j->nobitmap;
            render_engine(e, j->out, 256);
            j->w = 256; j->ext = 0; j->done = 1;
            g_job_layers = 0x1F; g_job_transparent = 0; g_job_nobitmap = 0;
        }
    }
}

/* the harness's DS-shaped screenshot in widescreen (where the normal pass is skipped):
 * the two screens as the DS shows them, from the state the last frame left */
void gpu2d_render_normal_now(void) {
    int W = g_W, ext = g_ext, w3 = g_wide3d, nx = g_nextra;
    g_W = 256; g_ext = 0; g_wide3d = 0; g_nextra = 0;
    build_slice(0, 0);
    memset(g_objdx, 0, sizeof g_objdx);
    for (int e = 0; e < 2; e++) render_engine(e, g_screen[e], 256);
    g_W = W; g_ext = ext; g_wide3d = w3; g_nextra = nx;
}
int gpu_a_on_top(void);
void gpu2d_render_frame(void) {
    extern u64 g_last_capture_frame;
    extern int g_wide_ext;
    vram_extpal_build();
    g_obj_tight_frame++;
    if (g_layer_mask < 0) { const char *m = getenv("PH_LAYERS"); g_layer_mask = m ? (int)strtol(m, 0, 16) : 0x1F1F; }
    /* normal pass: exactly what the DS shows (also what display capture reads). In
     * widescreen nothing shows it, so it is skipped unless capture is in use. */
    u32 capcnt; memcpy(&capcnt, &g_io9[0x64], 4);
    int capture_recent = (capcnt & 0x80000000u) ||
                         (g_last_capture_frame != ~0ull && g_frames - g_last_capture_frame < 8);
    int need_normal = !g_wide_ext || capture_recent;
    g_W = 256; g_ext = 0; g_wide3d = 0; g_nextra = 0;
    build_slice(0, 0);
    memset(g_objdx, 0, sizeof g_objdx);
    if (need_normal) for (int e = 0; e < 2; e++) {
        g_mark_on = e == 0; render_engine(e, g_screen[e], 256); g_mark_on = 0;
        if (e == 0) { g_mark_w = 256; g_mark_ext = 0; g_mark_wide3d = 0; }
    }
    for (int k = 0; k < g_nljobs; k++) g_ljobs[k].done = 0;
    /* widescreen pass. Scenes with 3D on both screens alternate engine A between
     * them every frame (display capture); those stay at normal width. */
    int ext = g_wide_ext;
    /* (the single-screen compositor composes those scenes itself and still wants the
     * widescreen HUD layout) */
    extern int g_single;
    if (capture_recent && !g_single) ext = 0;
    g_screen_wide_ext = ext; g_screen_wide_w = 256 + 2 * ext;
    g_nhud[0] = g_nhud[1] = 0;
    if (!ext) { g_objdx_ext = 0; memset(g_objdx_e, 0, sizeof g_objdx_e); run_normal_jobs(); return; }
    g_W = 256 + 2 * ext; g_ext = ext;
    for (int e = 0; e < 2; e++) {
        g_wide3d = e == 0 && g_3d_wide_ext == ext;
        /* side-fill analysis on the DS picture: this frame's normal pass if one ran,
         * otherwise the one recovered from the previous wide frame (one frame behind) */
        if (need_normal) choose_seams(e, g_screen[e], g_objtop[e]);
        else if (g_ana_ok[e] && (g_frames & 1) == (u64)e) choose_seams(e, g_ana[e], g_ana_mask[e]);   /* engines take turns */
        build_slice(e, ext);
        obj_layout(e, ext);
        memcpy(g_objdx_e[e], g_objdx, sizeof g_objdx); g_objdx_ext = ext;
        /* the single-screen compositor never shows the top screen's widescreen
         * picture (it uses layer renders of that screen), so it isn't drawn */
        { extern int g_wide_touch_off;
          if (g_single && (e == (gpu_a_on_top() ? 0 : 1) || g_wide_touch_off)) continue; }
        g_mark_on = e == 0; render_engine(e, g_screen_wide[e], g_W); g_mark_on = 0;
        if (e == 0) { g_mark_w = g_W; g_mark_ext = g_ext; g_mark_wide3d = g_wide3d; }
        /* every DS column appears unchanged in the wide picture: columns before the left
         * seam at the start, the centre shifted by ext, the rest shifted by 2*ext */
        int sL = g_seam_l[e], eR = g_seam_r[e], W = g_W;
        if ((g_frames & 1) != (u64)(1 - e)) continue;   /* only needed by the next frame's turn */
        for (int y = 0; y < 192; y++) {
            const u32 *src = &g_screen_wide[e][y * W];
            const u8 *ms = &g_objtop_w[e][y * W];
            u32 *dst = &g_ana[e][y * 256];
            u8 *md = &g_ana_mask[e][y * 256];
            for (int x = 0; x < 256; x++) {
                int X = x < sL ? x : x < eR ? x + ext : x + 2 * ext;
                dst[x] = src[X]; md[x] = ms[X];
            }
        }
        g_ana_ok[e] = 1;
    }
    for (int e = 0; e < 2; e++) {   /* widescreen layer jobs need this engine's slicing */
        g_wide3d = e == 0 && g_3d_wide_ext == ext;
        build_slice(e, ext);
        obj_layout(e, ext);
        run_layer_jobs(e, 1);
    }
    g_W = 256; g_ext = 0; g_wide3d = 0; g_nextra = 0;
    memset(g_objdx, 0, sizeof g_objdx);
    run_normal_jobs();
}

/* The engine-A picture rebuilt at the 3D engine's high resolution (see g_mark_on);
 * NULL when there is none this frame (1x, or the 3D picture doesn't line up). */
extern int g_hd_front, g_3d_hd_w[2], g_3d_hd_s[2], g_3d_hd_ext[2];
extern u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX];
extern u8 g_3d_hd_alpha[2][192 * HD_SMAX][448 * HD_SMAX];
typedef struct { const u32 *src; u32 *pic; int f, S, W; } HdJob;
static void hd_band(void *ctx, int k, int n) {
    const HdJob *J = ctx;
    const u32 *src = J->src; u32 *pic = J->pic; int f = J->f, S = J->S, W = J->W, PW = W * S;
    for (int y = 192 * k / n; y < 192 * (k + 1) / n; y++) {
        u16 mb = g_mk_mb[y];
        int mmode = (mb >> 14) & 3, mf = mb & 31; if (mf > 16) mf = 16;
        for (int x = 0; x < W; x++) {
            int i = y * WMAX + x, k = g_mk_kind[i];
            u32 lo = src[y * W + x];
            if (!k) {
                for (int j = 0; j < S; j++) { u32 *d = &pic[(y * S + j) * PW + x * S]; for (int q = 0; q < S; q++) d[q] = lo; }
                continue;
            }
            u16 below = g_mk_below[i];
            int br = g_mk_br[i];
            for (int j = 0; j < S; j++)
                for (int q = 0; q < S; q++) {
                    u16 h = g_3d_hd[f][y * S + j][x * S + q];
                    int a = g_3d_hd_alpha[f][y * S + j][x * S + q];
                    u16 c;
                    if (!(h & 0x8000)) c = below;   /* the 3D doesn't cover this part of the pixel */
                    else if (k == 2 || (k == 1 && a < 31 && a > 0)) {
                        c = h & 0x7FFF;
                        if (a < 31) {
                            int r = ((c & 31) * (a + 1) + (below & 31) * (31 - a)) >> 5;
                            int g = (((c >> 5) & 31) * (a + 1) + ((below >> 5) & 31) * (31 - a)) >> 5;
                            int bb = (((c >> 10) & 31) * (a + 1) + ((below >> 10) & 31) * (31 - a)) >> 5;
                            c = (u16)(r | g << 5 | bb << 10);
                        }
                    } else if (k == 3) c = blend(h & 0x7FFF, below, g_mk_eva[i], g_mk_evb[i]);
                    else c = h & 0x7FFF;
                    if (br) c = bright(c, br & 31, (br & 0x20) != 0);
                    if (mmode == 1) c = bright(c, mf, 1);
                    else if (mmode == 2) c = bright(c, mf, 0);
                    pic[(y * S + j) * PW + x * S + q] = rgb(c);
                }
        }
    }
}
void pool_run(void (*fn)(void *, int, int), void *ctx);
static u32 g_hd_pic[192 * HD_SMAX * 448 * HD_SMAX];
static u8 g_hd_mk[192 * WMAX * 4], g_hd_bl[192 * WMAX * 4];   /* (scratch: the save states skip them) */
int gpu2d_scratch_regions(void **ptr, size_t *size, int max) {
    int n = 0;
    if (n < max) { ptr[n] = g_hd_pic; size[n] = sizeof g_hd_pic; n++; }
    if (n < max) { ptr[n] = g_l2_band; size[n] = sizeof g_l2_band; n++; }
    if (n < max) { ptr[n] = g_hd_mk; size[n] = sizeof g_hd_mk; n++; }
    if (n < max) { ptr[n] = g_hd_bl; size[n] = sizeof g_hd_bl; n++; }
    return n;
}
/* The same picture built on the graphics card from the 3D it kept there (gl3d.c
 * glshow_hd_compose): 1 when there is one this frame. The notes go up as two small
 * pictures: mk = kind, brightness step, the two blend factors; bl = the colour
 * below (low, high byte), the line's master brightness factor and mode. */
#include "gpu3d_poly.h"
#include "interp3d.h"
static const u32 *g_sub_src; static int g_sub_W, g_sub_ext, g_sub_ok;   /* the last composition's 2D (for the pictures in between) */
static u64 g_sub_frame;   /* ... and its frame (the frontend makes them after the count moved on) */
double frontend_present_frac(void);   /* frontend_sdl.c: when the picture made now will be seen, in frames since this one began */
/* frame interpolation (interp3d.c): the 3D picture for a moment `frac` of a frame into this one,
 * as an output picture of gl3d (the shown one, the newest, or 2: drawn in between) */
static int interp_slot(double frac) {
    extern int g_3d_hd_card[2], g_3d_hd_s[2], g_3d_hd_w[2], g_3d_hd_ext[2], g_hd_back;
    int k = interp3d_show(frac);
    static int dbg = -1; if (dbg < 0) dbg = getenv("PH_INTERPDBG") != NULL;
    if (dbg) fprintf(stderr, "[interp] frame %llu iv %d age %d frac %.2f -> %d\n", (unsigned long long)g_frames, interp3d_interval(), interp3d_age(), frac, k);
    int f = g_hd_front, b = g_hd_back;
    if (k == 1 && g_3d_hd_card[b] && g_3d_hd_s[b] == g_3d_hd_s[f] && g_3d_hd_w[b] == g_3d_hd_w[f] && g_3d_hd_ext[b] == g_3d_hd_ext[f]) return b;
    if (k == 2) return 2;
    return f;
}
int gpu2d_hd_gl(int *w, int *h, int *scale) {
    extern u64 g_hd_used; g_hd_used = g_frames;   /* wanted: keep rendering it */
    g_sub_ok = 0;
    if (!glshow_active() || !g_mark_w) { if (getenv("PH_GLDBG")) fprintf(stderr, "[show] hd: active %d mark_w %d\n", glshow_active(), g_mark_w); return 0; }
    int W = g_mark_w, ext = 0;
    const u32 *src = g_screen[0];
    if (W > 256) { if (!g_mark_wide3d) return 0; src = g_screen_wide[0]; ext = g_mark_ext; }
    { extern int g_3d_hd_card[2]; if (!g_3d_hd_card[g_hd_front]) return 0; }
    u8 *mk = g_hd_mk, *bl = g_hd_bl;
    for (int y = 0; y < 192; y++) {
        u16 mb = g_mk_mb[y];
        int mmode = (mb >> 14) & 3, mf = mb & 31; if (mf > 16) mf = 16;
        u8 *m = &mk[(size_t)y * W * 4], *b = &bl[(size_t)y * W * 4];
        for (int x = 0; x < W; x++) {
            int i = y * WMAX + x;
            m[x * 4] = g_mk_kind[i]; m[x * 4 + 1] = g_mk_br[i]; m[x * 4 + 2] = g_mk_eva[i]; m[x * 4 + 3] = g_mk_evb[i];
            b[x * 4] = (u8)g_mk_below[i]; b[x * 4 + 1] = (u8)(g_mk_below[i] >> 8); b[x * 4 + 2] = (u8)mf; b[x * 4 + 3] = (u8)mmode;
        }
    }
    g_sub_src = src; g_sub_W = W; g_sub_ext = ext; g_sub_ok = 1; g_sub_frame = g_frames;
    int slot = g_frame_rate ? interp_slot(frontend_present_frac()) : g_hd_front;
    return glshow_hd_compose(slot, src, W, ext, mk, bl, w, h, scale);
}
/* A picture between two frames (the frontend at more than 60 pictures a second): `frac` of a
 * frame after the one composed last; the same 2D. 1 when it was made (then shown with
 * glshow_hd_draw as usual). */
int gpu2d_hd_gl_sub(double frac) {
    if (!g_sub_ok || !g_frame_rate) return 0;
    int w, h, sc;
    frac -= (double)(g_frames - g_sub_frame);   /* (frac counts from the composed frame) */
    return glshow_hd_compose(interp_slot(frac), g_sub_src, g_sub_W, g_sub_ext, g_hd_mk, g_hd_bl, &w, &h, &sc);
}
const u32 *gpu2d_hd_picture(int *w, int *h, int *scale) {
    u32 *pic = g_hd_pic;
    extern u64 g_hd_used; g_hd_used = g_frames;   /* wanted: keep rendering it */
    gpu3d_hd_need();                              /* ... and bring it back to memory */
    int f = g_hd_front, S = g_3d_hd_s[f];
    if (S < 2 || !g_mark_w) return NULL;
    const u32 *src;
    if (g_mark_w > 256) {   /* the widescreen picture: 3D columns are the picture's columns */
        if (!g_mark_wide3d || g_3d_hd_ext[f] != g_mark_ext || g_3d_hd_w[f] != g_mark_w * S) return NULL;
        src = g_screen_wide[0];
    } else {
        if (g_3d_hd_ext[f] != 0 || g_3d_hd_w[f] != 256 * S) return NULL;
        src = g_screen[0];
    }
    int W = g_mark_w, PW = W * S;
    HdJob J = {src, pic, f, S, W};
    pool_run(hd_band, &J);
    *w = PW; *h = 192 * S; *scale = S;
    return pic;
}

/* POWCNT1 bit 15: engine A on the top screen (declared above) */
int gpu_a_on_top(void) { return (g_io9[0x305] & 0x80) != 0; }
