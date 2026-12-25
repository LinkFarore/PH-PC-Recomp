/* Single-screen presentation (docs/single-screen-design.md).
 *
 * Every frame the two DS screens are turned into one picture (the canvas) by
 * looking at what the game is doing: the touch screen is the main view; the other
 * screen becomes a minimap, a text box, a picture-in-picture, half of a stitched
 * tall view, and so on. single_touch() maps a point on the canvas back to the DS
 * touch screen.
 */
#include <math.h>
#include "region.h"
#include "rt.h"
#include "layers.h"
#include "single.h"
#include "gamestate.h"
#include "perf.h"
#include "gpu3d_poly.h"
#include "keybind.h"
#include "padbind.h"
#include "assist.h"
#include "font.h"
#include "dialogue.h"
#include "hud_icons.h"
#include "menuart.h"   /* (the train boards need it early; the menu's look includes it again below) */

extern u32 g_screen[2][256 * 192];
extern u32 g_screen_wide[2][192 * WIDE_WMAX];
extern int g_screen_wide_w, g_screen_wide_ext;
extern u64 g_last_capture_frame;
int gpu_a_on_top(void);
int gpu2d_wide_to_ds(int e, int X, int Y);

int g_single = 0;                 /* single-screen mode on */
int g_wide_touch_off;             /* the touch screen's widescreen picture isn't used (gpu2d) */
static int g_cw, g_ch;            /* canvas size */
static u32 *g_canvas;
static int g_peek;                /* map peek shown (M / R3 held a moment) */
static int g_peek_key; static u64 g_peek_since;   /* the key itself */
static int g_mini_hidden;          /* corner map switched off (a tap of M / R3) */
static float g_mini_fade = 1;      /* 1 shown .. 0.2: faded while Link is under it */
static const char *g_ctx_name = "-";

/* what the last composed frame put where (for input) */
typedef struct { float x, y, s; int w, h; int engine; int wide; } Placed;
static Placed g_touch_place;      /* the touch screen picture */
static int g_touch_ok;
/* pieces of the touch screen drawn somewhere else (menu corner buttons): DS rect -> canvas */
typedef struct { int x0, y0, x1, y1; float dx, dy, s; } Moved;
static Moved g_moved[4]; static int g_nmoved;

/* ------------------------------------------------------------- layer jobs */
static u32 g_job_top[512 * 192];        /* the non-touch screen at DS width, opaque */
static u32 g_job_touch[512 * 192];      /* the touch screen at DS width, opaque */
static u32 g_job_a2d[512 * 192];        /* engine A's 2D layers only (no 3D), transparent */
static u32 g_job_b2d[512 * 192];        /* engine B's layers without capture bitmaps, transparent */
static u32 g_job_hud[768 * 192];        /* engine A's 2D layers at the widescreen width (HUD at the edges) */
static u32 g_job_dbg[512 * 192];
static u32 g_job_bgl[4][256 * 192];   /* the touch screen's backgrounds one by one (menu focus) */
static u32 g_job_objl[256 * 192];     /* ... and its sprites alone (Spirit Tracks' menu focus) */
/* file select: the shared background (touch engine BG2, widescreen) and each screen's content */
static u32 g_job_fs_bg[768 * 192], g_job_fs_top[512 * 192], g_job_fs_touch[512 * 192];
static int g_want_fs;
/* two-screen menus: each screen's backdrop layer and its content */
static u32 g_job_mb[2][256 * 192], g_job_mc[2][256 * 192];   /* [0] other screen, [1] touch screen */
static u32 g_job_mobj[256 * 192];                              /* the touch screen's sprites */
static int g_want_menu, g_menu_bg[2] = {-1, -1};
/* The backdrop of a 2D screen: its lowest-priority background (the DS draws it below
 * everything else); -1 if none. */
static int bg_layer(int e) {
    u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
    int best = -1, bp = -1;
    for (int bg = 0; bg < 4; bg++) {
        if (!(dc & (0x100u << bg)) || (e == 0 && bg == 0 && (dc & 8))) continue;
        u16 cnt; memcpy(&cnt, &g_io9[(e ? 0x400 : 0) + 8 + bg * 2], 2);
        if ((cnt & 3) >= bp) { bp = cnt & 3; best = bg; }
    }
    return best;
}
static int g_dbg_e = -1, g_dbg_mask;
void single_debug_job(int e, int mask) { g_dbg_e = e; g_dbg_mask = mask; }
const u32 *single_debug_out(void) { return g_job_dbg; }
/* which layer renders the next frame needs (each is a full extra 2D render) */
enum { NEED_TOUCH = 1, NEED_A2D = 2, NEED_B2D = 4, NEED_HUD = 8, NEED_TOP = 16, NEED_FLUTE = 32 };
static u32 g_job_flute[512 * 192];   /* Spirit Tracks' flute: engine A's 2D (the pipes) at the widescreen width, transparent */
static int g_need = ~0;
/* the layer jobs gpu2d.c renders (layers.h): defined here, outside the save states' memory (they point at this
 * file's pictures, which a later build may move; asked for again every frame) */
LayerJob g_ljobs[MAX_LAYER_JOBS];
int g_nljobs;
static void request_jobs(int top_engine) {
    g_nljobs = 0;
    if (g_dbg_e >= 0) g_ljobs[g_nljobs++] = (LayerJob){g_dbg_e, g_dbg_mask, 0, 0, 0, g_job_dbg, 0, 0, 0};
    if (g_need & NEED_TOP) g_ljobs[g_nljobs++] = (LayerJob){top_engine, 0x1F, 0, 1, 0, g_job_top, 0, 0, 0};
    if (g_need & NEED_TOUCH) g_ljobs[g_nljobs++] = (LayerJob){1 - top_engine, 0x1F, 0, 1, 0, g_job_touch, 0, 0, 0};
    if (g_need & NEED_A2D) g_ljobs[g_nljobs++] = (LayerJob){0, 0x1E, 0, 0, 0, g_job_a2d, 0, 0, 0};
    if (g_need & NEED_B2D) g_ljobs[g_nljobs++] = (LayerJob){1, 0x1F, 0, 0, 1, g_job_b2d, 0, 0, 0};
    if (g_need & NEED_HUD) g_ljobs[g_nljobs++] = (LayerJob){0, 0x1E, 1, 0, 1, g_job_hud, 0, 0, 0};
    if (g_need & NEED_FLUTE) g_ljobs[g_nljobs++] = (LayerJob){0, 0x1E, 1, 0, 0, g_job_flute, 0, 0, 0};
    if (g_want_menu && g_nljobs + 5 <= MAX_LAYER_JOBS) {
        for (int k = 0; k < 2; k++) {
            int e = k ? 1 - top_engine : top_engine, bg = g_menu_bg[k] = bg_layer(e);
            if (bg < 0) continue;
            int content = 0x1F & ~(1 << bg);
            u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
            if (e == 0 && (dc & 8)) content &= ~1;
            g_ljobs[g_nljobs++] = (LayerJob){e, 1 << bg, 0, 0, 0, g_job_mb[k], 0, 0, 0};
            g_ljobs[g_nljobs++] = (LayerJob){e, content, 0, 0, 1, g_job_mc[k], 0, 0, 0};
        }
        g_ljobs[g_nljobs++] = (LayerJob){1 - top_engine, 0x10, 0, 0, 1, g_job_mobj, 0, 0, 0};
    }
    if (g_want_fs && g_nljobs + 3 <= MAX_LAYER_JOBS) {
        /* the board: Phantom Hourglass's wood is the touch screen's BG2; Spirit Tracks' green
         * triangle pattern (zigzag edges) its BG3, with the file panels as sprites on top */
        int board = g_game_ph ? 0x04 : 0x08;
        g_ljobs[g_nljobs++] = (LayerJob){1 - top_engine, board, 0, 1, 0, g_job_fs_bg, 0, 0, 0};
        /* the top screen's picture: Phantom Hourglass's logo; Spirit Tracks' carved stone frieze,
         * scrolling past over a green ornament, shown whole in a fixed frame (a window onto it) */
        /* (Spirit Tracks: all four backgrounds. The frieze is two layers, BG2 and BG1, the second carrying the part that
         * has come round; without BG2 the window showed one piece sliding off into the ornament behind, playtest
         * 2026-12-21: "cuts off partway rather than wrapping like how it does on the DS") */
        g_ljobs[g_nljobs++] = (LayerJob){top_engine, g_game_ph ? 0x1B : 0x1F, 0, 0, 0, g_job_fs_top, 0, 0, 0};
        g_ljobs[g_nljobs++] = (LayerJob){1 - top_engine, 0x1F & ~board & ~(g_game_ph ? 0 : 0x04), 0, 0, 0, g_job_fs_touch, 0, 0, 0};
    }
    if (assist_nav_active() && g_nljobs + 4 <= MAX_LAYER_JOBS) {   /* menu buttons drawn as backgrounds */
        u32 dc; memcpy(&dc, &g_io9[(1 - top_engine) ? 0x400 : 0], 4);
        for (int bg = 0; bg < 4; bg++)
            if ((dc & (0x100u << bg)) && !(bg == 0 && (1 - top_engine) == 0 && (dc & 8)))
                g_ljobs[g_nljobs++] = (LayerJob){1 - top_engine, 1 << bg, 0, 0, 1, g_job_bgl[bg], 0, 0, 0};
        if (!g_game_ph && g_nljobs < MAX_LAYER_JOBS) g_ljobs[g_nljobs++] = (LayerJob){1 - top_engine, 0x10, 0, 0, 1, g_job_objl, 0, 0, 0};
    }
}
/* the touch screen's backgrounds as last rendered: read by the button finder during
 * the game's frame, after the compositor has already asked for the next renders */
static int g_bgl_ok[4], g_objl_ok;
const u32 *single_bg_layer(int bg) { return g_bgl_ok[bg & 3] ? g_job_bgl[bg & 3] : NULL; }
const u32 *single_obj_layer(void) { return g_objl_ok ? g_job_objl : NULL; }
static void note_bg_layers(void) {
    g_objl_ok = 0;
    for (int k = 0; k < g_nljobs; k++) if (g_ljobs[k].out == g_job_objl) g_objl_ok = g_ljobs[k].done;
    for (int bg = 0; bg < 4; bg++) {
        g_bgl_ok[bg] = 0;
        for (int k = 0; k < g_nljobs; k++) if (g_ljobs[k].out == g_job_bgl[bg]) g_bgl_ok[bg] = g_ljobs[k].done;
    }
}
const u32 *single_debug_menu(int k) { return k < 2 ? g_job_mb[k] : k < 4 ? g_job_mc[k - 2] : g_job_mobj; }
const u32 *single_debug_fsbg(int *w) { int job_width(const u32 *); *w = job_width(g_job_fs_bg); return g_job_fs_bg; }
int job_width(const u32 *out) {
    for (int k = 0; k < g_nljobs; k++) if (g_ljobs[k].out == out) return g_ljobs[k].done ? g_ljobs[k].w : 0;
    return 0;
}
/* bounding box of the visible pixels of a transparent 256x192 job; 0 if empty */
static int content_box(const u32 *img, int *x0, int *y0, int *x1, int *y1) {
    int a = 256, b = 192, c = -1, d = -1;
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++)
        if (img[y * 256 + x] >> 24) { if (x < a) a = x; if (x > c) c = x; if (y < b) b = y; if (y > d) d = y; }
    if (c < 0) return 0;
    *x0 = a; *y0 = b; *x1 = c + 1; *y1 = d + 1; return 1;
}

/* Fraction (0..100) of engine A's screen its 2D layers cover: a menu panel covers
 * nearly all of it, the game view only has the HUD. */
static int a_2d_coverage(void) {
    int n = 0;
    for (int y = 0; y < 192; y += 2) for (int x = 0; x < 256; x += 2) n += (g_job_a2d[y * 256 + x] >> 24) != 0;
    return n * 100 / (128 * 96);
}

/* ------------------------------------------------------------- what changed
 * Over the main picture the canvas is mostly empty (hearts, a corner map, two
 * buttons), yet it used to be cleared and handed to the window whole every frame:
 * tens of megabytes at 1440p. Every draw notes where it lands, in bands of 16
 * rows and for each half of the width: the next frame clears only that, and the
 * window is given only what differs from what it holds (single_overlay_dirty). */
#define DROWS 16
#define DBANDS 256
typedef struct { short x0, x1; } DSpan;   /* x1 <= x0: nothing */
static DSpan g_dnow[2][DBANDS], g_dacc[2][DBANDS], g_dshown[2][DBANDS];   /* this frame; since the last hand-over; as handed over */
static int g_dnow_all, g_dacc_all = 1, g_dshown_all = 1, g_dtrack;
static inline void span_add(DSpan *d, int x0, int x1) {
    if (d->x1 <= d->x0) { d->x0 = (short)x0; d->x1 = (short)x1; }
    else { if (x0 < d->x0) d->x0 = (short)x0; if (x1 > d->x1) d->x1 = (short)x1; }
}
static void touched(int x0, int y0, int x1, int y1) {
    if (!g_dtrack || g_dnow_all) return;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > g_cw) x1 = g_cw; if (y1 > g_ch) y1 = g_ch;
    if (x0 >= x1 || y0 >= y1) return;
    int mid = g_cw / 2, b0 = y0 / DROWS, b1 = (y1 - 1) / DROWS;
    if (b1 >= DBANDS) { g_dnow_all = 1; return; }
    for (int b = b0; b <= b1; b++) {
        if (x0 < mid) span_add(&g_dnow[0][b], x0, x1 < mid ? x1 : mid);
        if (x1 > mid) span_add(&g_dnow[1][b], x0 > mid ? x0 : mid, x1);
    }
}
static void touched_all(void) { if (g_dtrack) g_dnow_all = 1; }
/* a new frame: wipe what the last one drew (to transparent), and start noting */
static int g_canvas_kept;   /* the canvas holds a kept picture (canvas_restore): wipe all of it */
static void canvas_begin(int transparent) {
    int nb = (g_ch + DROWS - 1) / DROWS;
    if (g_canvas_kept) { g_canvas_kept = 0; g_dnow_all = 1; g_dacc_all = 1; }
    if (!transparent || g_dnow_all || nb > DBANDS) {
        if (transparent) memset(g_canvas, 0, (size_t)g_cw * g_ch * 4);
        else for (int i = 0; i < g_cw * g_ch; i++) g_canvas[i] = 0xFF000000u;
    } else
        for (int hlf = 0; hlf < 2; hlf++) for (int b = 0; b < nb; b++) {
            DSpan d = g_dnow[hlf][b];
            if (d.x1 <= d.x0) continue;
            int ya = b * DROWS, yb = ya + DROWS > g_ch ? g_ch : ya + DROWS;
            for (int y = ya; y < yb; y++) memset(&g_canvas[(size_t)y * g_cw + d.x0], 0, (size_t)(d.x1 - d.x0) * 4);
        }
    memset(g_dnow, 0, sizeof g_dnow);
    g_dnow_all = !transparent;
    g_dtrack = 1;
}
/* A scene whose picture is the same from frame to frame but for a few pieces (the shop
 * ledger) keeps its unchanging part in `kept` (a whole canvas): a new frame then puts
 * back only what the last frame drew, from there, instead of wiping and redrawing. */
static void canvas_restore(const u32 *kept) {
    int nb = (g_ch + DROWS - 1) / DROWS;
    if (g_dnow_all || nb > DBANDS) memcpy(g_canvas, kept, (size_t)g_cw * g_ch * 4);
    else
        for (int hlf = 0; hlf < 2; hlf++) for (int b = 0; b < nb; b++) {
            DSpan d = g_dnow[hlf][b];
            if (d.x1 <= d.x0) continue;
            int ya = b * DROWS, yb = ya + DROWS > g_ch ? g_ch : ya + DROWS;
            for (int y = ya; y < yb; y++) memcpy(&g_canvas[(size_t)y * g_cw + d.x0], &kept[(size_t)y * g_cw + d.x0], (size_t)(d.x1 - d.x0) * 4);
        }
    int all = g_dnow_all;
    memset(g_dnow, 0, sizeof g_dnow);
    g_dnow_all = 0;
    g_dtrack = 1;
    g_canvas_kept = 1;
    if (all) touched_all();
}
static void canvas_end(void) {
    g_dtrack = 0;
    if (g_dnow_all) g_dacc_all = 1;
    else for (int hlf = 0; hlf < 2; hlf++) for (int b = 0; b < DBANDS; b++) { DSpan d = g_dnow[hlf][b]; if (d.x1 > d.x0) span_add(&g_dacc[hlf][b], d.x0, d.x1); }
}
/* For the window: the rectangles (x, y, w, h) of the overlay that may differ from
 * what it was last given; -1: all of it. Runs of bands become one rectangle each. */
int single_overlay_dirty(int (*r)[4], int max) {
    int all = g_dacc_all || g_dshown_all, n = 0, nb = (g_ch + DROWS - 1) / DROWS;
    if (nb > DBANDS) all = 1;
    for (int hlf = 0; hlf < 2 && !all; hlf++) {
        int run = -1, x0 = 0, x1 = 0;
        for (int b = 0; b <= nb; b++) {
            DSpan d = {0, 0};
            if (b < nb) { d = g_dacc[hlf][b]; DSpan e = g_dshown[hlf][b]; if (e.x1 > e.x0) span_add(&d, e.x0, e.x1); }
            if (d.x1 > d.x0) {
                if (run < 0) { run = b; x0 = d.x0; x1 = d.x1; } else { if (d.x0 < x0) x0 = d.x0; if (d.x1 > x1) x1 = d.x1; }
            } else if (run >= 0) {
                if (n >= max) { all = 1; break; }
                int ya = run * DROWS, yb = b * DROWS > g_ch ? g_ch : b * DROWS;
                r[n][0] = x0; r[n][1] = ya; r[n][2] = x1 - x0; r[n][3] = yb - ya; n++;
                run = -1;
            }
        }
    }
    memcpy(g_dshown, g_dnow, sizeof g_dshown); g_dshown_all = g_dnow_all;
    memset(g_dacc, 0, sizeof g_dacc); g_dacc_all = 0;
    { static int off = -1; if (off < 0) off = getenv("PH_NODIRTY") != NULL; if (off) return -1; }   /* (testing: everything, every time) */
    return all ? -1 : n;
}

/* ------------------------------------------------------------- drawing */
/* The canvas is premultiplied ARGB: drawing starts from transparent (0) when the
 * main picture is its own layer (see place_main), and blending every byte, alpha
 * included, is then exactly "over". On an opaque canvas alpha stays 0xFF. */
static inline u32 lerp_px(u32 a, u32 b, int t /* 0..256 */) {
    u32 rb = ((a & 0xFF00FF) * (256 - t) + (b & 0xFF00FF) * t) >> 8 & 0xFF00FF;
    u32 ag = (((a >> 8) & 0xFF00FF) * (256 - t) + ((b >> 8) & 0xFF00FF) * t) & 0xFF00FF00u;
    return ag | rb;
}
static inline u32 mix(u32 dst, u32 src, int a /* 0..256 */) { return lerp_px(dst, src, a); }

/* Draw src (sw x sh, crop cx,cy,cw,ch) into the canvas rectangle dx,dy,dw,dh.
 * Nearest-neighbour when scaling up by a whole number, bilinear otherwise.
 * alpha: 0..256 overall opacity; radius: rounded corners (canvas px), 0 = square;
 * circle: draw as an ellipse filling the rectangle; srcalpha: honour the source's
 * alpha byte (layer jobs with a transparent backdrop). */
/* draws rows [ya, yb) of a blit (see blit); every cache is this call's own, so
 * bands of rows can run on several threads */
typedef struct {
    const u32 *src; int sw, cx, cy, cw, ch;
    float dx, dy, dw, dh, sy, radius; int alpha, circle, srcalpha, nearest, x0, x1, y0, y1;
    const int *ca, *cb, *ct;
} BlitJob;
static void blit_rows(const BlitJob *J, int ya, int yb) {
    const u32 *src = J->src; int sw = J->sw, cx = J->cx, cy = J->cy, cw = J->cw, ch = J->ch;
    float dx = J->dx, dy = J->dy, dw = J->dw, dh = J->dh, sy = J->sy, radius = J->radius;
    int alpha = J->alpha, circle = J->circle, srcalpha = J->srcalpha, nearest = J->nearest, x0 = J->x0, x1 = J->x1;
    const int *ca = J->ca, *cb = J->cb, *ct = J->ct;
    (void)cw;
    int shaped = circle || radius > 0;
    /* plain bilinear: each source row is resampled to canvas columns once */
    u32 *hrow[2], hbuf[2][4096]; hrow[0] = hbuf[0]; hrow[1] = hbuf[1];   /* (on the stack: bands run on several threads) */
    int hkey[2] = {-1, -1};
    const u32 *last_row = NULL; int last_any = 0;
    int fast0 = !nearest && !srcalpha;
    int solid = J->cw == 1 && J->ch == 1 && !srcalpha;   /* fill(): one colour */
    u32 sc = solid ? src[cy * sw + cx] | 0xFF000000u : 0;
    for (int y = ya; y < yb; y++) {
        float pyr = y + 0.5f - dy;
        /* rounded corners only touch the top and bottom rows */
        int fast = fast0 && (!shaped || (!circle && pyr >= radius && pyr <= dh - radius));
        if (solid && fast) {
            u32 *row = &g_canvas[y * g_cw];
            if (alpha >= 256) for (int x = x0; x < x1; x++) row[x] = sc;
            else for (int x = x0; x < x1; x++) row[x] = mix(row[x], sc, alpha);
            continue;
        }
        int ay, by, ty;
        if (nearest) {
            int iy = (int)((y - dy) * sy);
            ay = by = iy < 0 ? 0 : iy >= ch ? ch - 1 : iy; ty = 0;
        } else {
            float fy = (y + 0.5f - dy) * sy - 0.5f;
            int iy = (int)floorf(fy);
            ty = (int)((fy - iy) * 256);
            ay = iy < 0 ? 0 : iy >= ch ? ch - 1 : iy;
            by = iy + 1 >= ch ? ch - 1 : iy + 1 < 0 ? 0 : iy + 1;
        }
        if (srcalpha) { if (ty >= 128) ay = by; ty = 0; }
        const u32 *r0 = &src[(cy + ay) * sw + cx], *r1 = &src[(cy + by) * sw + cx];
        if (srcalpha) {   /* rows with nothing to draw are common (HUD, logos) */
            if (r0 != last_row) {
                last_row = r0; last_any = 0;
                for (int k = 0; k < J->cw; k++) if (r0[k] >> 24) { last_any = 1; break; }
            }
            if (!last_any) continue;
        }
        u32 *row = &g_canvas[y * g_cw];
        if (fast) {
            int want[2] = {ay, by};
            for (int k = 0; k < 2; k++) {
                if (hkey[k] == want[k]) continue;
                if (hkey[1 - k] == want[k]) { memcpy(&hrow[k][x0], &hrow[1 - k][x0], (size_t)(x1 - x0) * 4); hkey[k] = want[k]; continue; }
                const u32 *r = &src[(cy + want[k]) * sw + cx];
                for (int x = x0; x < x1; x++) hrow[k][x] = lerp_px(r[ca[x]], r[cb[x]], ct[x]) | 0xFF000000u;
                hkey[k] = want[k];
            }
            if (alpha >= 256) {
                if (!ty) memcpy(&row[x0], &hrow[0][x0], (size_t)(x1 - x0) * 4);
                else for (int x = x0; x < x1; x++) row[x] = lerp_px(hrow[0][x], hrow[1][x], ty);
            } else for (int x = x0; x < x1; x++) row[x] = mix(row[x], ty ? lerp_px(hrow[0][x], hrow[1][x], ty) : hrow[0][x], alpha);
            continue;
        }
        float py = y + 0.5f - dy;
        for (int x = x0; x < x1; x++) {
            int a = alpha;
            if (shaped) {
                if (circle) {
                    float nx = (x + 0.5f - dx) / dw * 2 - 1, ny = py / dh * 2 - 1;
                    float d = sqrtf(nx * nx + ny * ny);
                    if (d > 1) continue;
                    float edge = (1 - d) * dw * 0.5f;   /* px from the rim */
                    if (edge < 1.5f) a = (int)(a * edge / 1.5f);
                } else {
                    float px = x + 0.5f - dx;
                    float qx = px < radius ? radius - px : px > dw - radius ? px - (dw - radius) : 0;
                    float qy = py < radius ? radius - py : py > dh - radius ? py - (dh - radius) : 0;
                    if (qx > 0 && qy > 0) {
                        float d = sqrtf(qx * qx + qy * qy) - radius;
                        if (d > 0.5f) continue;
                        if (d > -0.5f) a = (int)(a * (0.5f - d));
                    }
                }
            }
            u32 c;
            if (srcalpha) {
                c = r0[ct[x] ? cb[x] : ca[x]];
                if (!(c >> 24)) continue;
                if (c >> 24 < 255) a = a * (int)((c >> 24) + 1) >> 8;   /* (a layer partly over the left-out backdrop: gpu2d.c) */
            } else if (nearest) c = r0[ca[x]];
            else {
                int t = ct[x];
                u32 p = lerp_px(r0[ca[x]], r0[cb[x]], t);
                c = ty ? lerp_px(p, lerp_px(r1[ca[x]], r1[cb[x]], t), ty) : p;
            }
            row[x] = a >= 256 ? (c | 0xFF000000u) : mix(row[x], c | 0xFF000000u, a);
        }
    }
}
static void blit_band(void *ctx, int k, int n) {
    const BlitJob *J = ctx;
    int h = J->y1 - J->y0;
    blit_rows(J, J->y0 + h * k / n, J->y0 + h * (k + 1) / n);
}
void pool_run(void (*fn)(void *, int, int), void *ctx);
void pool_run_n(void (*fn)(void *, int, int), void *ctx, int bands);

/* ---- the 2D filter (Settings > Display > 2D filter): the game's 2D pictures (text boxes, menus,
 * maps, the HUD) enlarged by the HD filter (texfilter_hd.c) before they are placed, so they read as
 * smooth shapes rather than big pixels. Each picture drawn so keeps its enlarged copy; a frame
 * redoes only the parts whose texels changed (a letter of a text box, an animated icon).
 * What a blit shows is set by its caller (g_blit_role): the 3D and pictures with 3D in them
 * are never filtered, and "All but HUD" keeps the field HUD as the DS's pixel art. */
#include "texfilter.h"
#include "textfont.h"
enum { R2D_NONE, R2D_UI, R2D_HUD };
int g_hd2d;   /* 0 off, 1 all 2D, 2 all but the HUD (the setting; off by default) */
static int g_blit_role;
#define ROLE(r, call) do { int role_ = g_blit_role; g_blit_role = (r); call; g_blit_role = role_; } while (0)
typedef struct { const u32 *src; int sw, cx, cy, cw, ch, k, style; u64 used; u32 *copy, *big, *out; u32 tfsig; } Hd2d;
int g_hd2d_style;   /* the 2D filter's scaler: 0 HD (texfilter_hd.c), 1 xBR 4x, 2 HQ4x (texfilter.c), 3 Crisp (texfilter_hd.c: text and line art) */
/* (room for a board's pieces: the train boards draw ~40 different crops of their art, and with 12 places every whole drawing
 * enlarged most of them again: 2026-12-21, playtest) */
#define HD2D_N 64
static Hd2d g_hd2c[HD2D_N];
/* while set, the pictures drawn are the port's own art (the boards' pieces from menuart.c), which never hold the DS's
 * letters: the text font doesn't look for them there (it searched each new crop for every canvas with letters: most
 * of a board's first drawing, 0.1-0.3 s) */
static int g_blit_noletters;
typedef struct { const u32 *copy; int cw, ch, k, crisp, nearest; u32 *big; int n; int r[256][4]; } Hd2dJob;
static void hd2d_band(void *ctx, int b, int n) {
    Hd2dJob *J = ctx;
    for (int i = b; i < J->n; i += n)
        if (J->nearest) {   /* (the text font with the 2D filter off: the rest stays the DS's pixels) */
            int k = J->k, W = J->cw * k;
            for (int y = J->r[i][1]; y < J->r[i][1] + J->r[i][3]; y++)
                for (int x = J->r[i][0]; x < J->r[i][0] + J->r[i][2]; x++) {
                    u32 c = J->copy[y * J->cw + x];
                    for (int v = 0; v < k; v++) { u32 *d = &J->big[(y * k + v) * W + x * k]; for (int u = 0; u < k; u++) d[u] = c; }
                }
        } else if (J->crisp) texcrisp_scale_rect(J->copy, J->cw, J->ch, J->k, J->r[i][0], J->r[i][1], J->r[i][2], J->r[i][3], J->big, J->cw * J->k);
        else texhd_scale_rect(J->copy, J->cw, J->ch, J->k, 0, J->r[i][0], J->r[i][1], J->r[i][2], J->r[i][3], J->big, J->cw * J->k);
}
static u32 g_hd2d_version;   /* counts the changes to any enlarged picture (gl3d.c uploads one only when it changed) */
/* xBR / HQ: the whole picture again, 4x (they work on whole pictures, a few ms for a screen's worth) */
static void hd2d_classic(const u32 *copy, int cw, int ch, int style, u32 *big) {
    static u8 *in5; static size_t cap;
    size_t n = (size_t)cw * ch;
    if (n * 4 > cap) { free(in5); in5 = malloc(n * 4); cap = in5 ? n * 4 : 0; if (!in5) return; }
    for (size_t i = 0; i < n; i++) {
        u32 c = copy[i]; u8 *q = &in5[i * 4];
        q[0] = (u8)(((c >> 16) & 255) >> 3); q[1] = (u8)(((c >> 8) & 255) >> 3); q[2] = (u8)((c & 255) >> 3); q[3] = (u8)((c >> 24) * 31 / 255);
    }
    u8 *out; int ow, oh;
    if (!texfilter_run(style == 1 ? TF_XBR4 : TF_HQ4, in5, cw, ch, 0, 0, &out, &ow, &oh) || ow != cw * 4) return;
    for (size_t i = 0; i < (size_t)ow * oh; i++) {
        const u8 *q = &out[i * 4];
        big[i] = ((u32)(q[3] * 255 / 31) << 24) | ((u32)(q[0] * 255 / 31) << 16) | ((u32)(q[1] * 255 / 31) << 8) | (u32)(q[2] * 255 / 31);
    }
}
/* filt: the 2D filter covers this picture (else only the text font enlarges it, the DS's pixels kept: "style" 4) */
static int hd2d_get(const u32 **src, int *sw, int *cx, int *cy, int *cw, int *ch, int k, int filt) {
    /* the text font: the DS's letters painted out of the picture first, the new font's drawn after */
    const TfPlaced *tp = NULL; int tn = 0;
    const u32 *src0 = *src; int sw0 = *sw, cx0 = *cx, cy0 = *cy;
    if (g_text_font && !g_blit_noletters) {
        const u32 *clean;
        tn = tf_prepare(*src, *sw, *cx, *cy, *cw, *ch, &clean, &tp);
        if (tn) { *src = clean; *sw = *cw; *cx = 0; *cy = 0; }
    }
    if (!filt && !tn) return 0;
    int style = !filt ? 4 : g_hd2d_style >= 1 && g_hd2d_style <= 3 ? g_hd2d_style : 0;
    if (style == 1 || style == 2) k = 4;
    if (k > 6) k = 6;
    while (k > 2 && (size_t)*cw * *ch * k * k > (size_t)4 << 20) k--;   /* (at most 16 MB a picture) */
    if (k < 2) { *src = src0; *sw = sw0; *cx = cx0; *cy = cy0; return 0; }
    /* (cached by the picture and crop the caller gave, not by the text font's cleaned copy: that copy is shared by every
     * picture it cleans in turn, so keyed by it two pictures of one size took each other's enlargement: white pieces of the
     * message box over the item box, the box drawn in pieces (playtest videos, text font and 2D filter on)) */
    Hd2d *e = NULL, *old = &g_hd2c[0];
    for (int i = 0; i < HD2D_N; i++) {
        Hd2d *c = &g_hd2c[i];
        if (c->big && c->src == src0 && c->sw == sw0 && c->cx == cx0 && c->cy == cy0 && c->cw == *cw && c->ch == *ch && c->k == k && c->style == style) { e = c; break; }
        if (old->big && (!c->big || c->used < old->used)) old = c;   /* (a free one, else the longest unused) */
    }
    static Hd2dJob J;
    J.n = 0;
    const int T = 16;
    if (!e) {   /* a picture not seen (at this size): all of it */
        e = old; free(e->copy); free(e->big); free(e->out);
        *e = (Hd2d){ src0, sw0, cx0, cy0, *cw, *ch, k, style, 0, malloc((size_t)*cw * *ch * 4), malloc((size_t)*cw * *ch * k * k * 4), NULL, 0 };
        if (!e->copy || !e->big) { free(e->copy); free(e->big); e->copy = e->big = NULL; *src = src0; *sw = sw0; *cx = cx0; *cy = cy0; return 0; }
        for (int y = 0; y < *ch; y++) memcpy(&e->copy[y * *cw], &(*src)[(*cy + y) * *sw + *cx], (size_t)*cw * 4);
        int T2 = *cw * *ch > 256 * 32 * 32 ? 64 : 32;   /* (pieces for the worker threads) */
        for (int ty = 0; ty < *ch; ty += T2)
            for (int tx = 0; tx < *cw; tx += T2)
                if (J.n < 256) { int *r = J.r[J.n++]; r[0] = tx; r[1] = ty; r[2] = tx + T2 > *cw ? *cw - tx : T2; r[3] = ty + T2 > *ch ? *ch - ty : T2; }
    } else {   /* the changed texels, and the two around them that vote for the same pixels */
        for (int ty = 0; ty < *ch; ty += T)
            for (int tx = 0; tx < *cw; tx += T) {
                int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
                int tw = tx + T > *cw ? *cw - tx : T, th = ty + T > *ch ? *ch - ty : T;
                for (int y = ty; y < ty + th; y++) {
                    const u32 *a = &(*src)[(*cy + y) * *sw + *cx], *b = &e->copy[y * *cw];
                    if (!memcmp(&a[tx], &b[tx], (size_t)tw * 4)) continue;
                    for (int x = tx; x < tx + tw; x++) if (a[x] != b[x]) { if (x < x0) x0 = x; if (x > x1) x1 = x; }
                    if (y < y0) y0 = y; y1 = y;
                }
                if (x1 < 0) continue;
                x0 -= 2; y0 -= 2; x1 += 2; y1 += 2;
                if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 >= *cw) x1 = *cw - 1; if (y1 >= *ch) y1 = *ch - 1;
                if (J.n < 256) { int *r = J.r[J.n++]; r[0] = x0; r[1] = y0; r[2] = x1 - x0 + 1; r[3] = y1 - y0 + 1; }
                else J.n = 257;   /* (too many: the whole at once, below) */
            }
        if (J.n) for (int y = 0; y < *ch; y++) memcpy(&e->copy[y * *cw], &(*src)[(*cy + y) * *sw + *cx], (size_t)*cw * 4);
        if (J.n > 256) { J.n = 1; J.r[0][0] = J.r[0][1] = 0; J.r[0][2] = *cw; J.r[0][3] = *ch; }
    }
    /* (changed is taken before xBR / HQ's whole-picture pass clears the pieces: taken after, the text font's lettered copy
     * (e->out) was never redone when the picture under it changed, only when its letters moved, so with the 2D filter on
     * in either of those styles and the text font on, pictures stayed as they were for seconds. Playtest 2026-12-21: the
     * file screen's buttons "take several seconds to load", "the sword" stuck mid-animation, the top screen's frieze cut
     * off partway; his settings: 2D filter All but the HUD, xBR 4x, text font on) */
    int changed = J.n != 0;
    if (J.n && (style == 1 || style == 2)) { g_hd2d_version++; hd2d_classic(e->copy, *cw, *ch, style, e->big); J.n = 0; }
    J.crisp = style == 3; J.nearest = style == 4;
    if (J.n) {
        g_hd2d_version++;
        J.copy = e->copy; J.cw = *cw; J.ch = *ch; J.k = k; J.big = e->big;
        if (J.n > 1) pool_run_n(hd2d_band, &J, J.n < 16 ? J.n : 16);
        else hd2d_band(&J, 0, 1);
    }
    e->used = g_frames;
    const u32 *pic = e->big;
    if (tn) {   /* the new font's letters over the enlarged picture (a copy, redone when either changed) */
        u32 sig = 2166136261u;
        for (int i = 0; i < tn; i++) { const u32 *w = (const u32 *)&tp[i]; for (size_t q = 0; q < sizeof tp[i] / 4; q++) sig = (sig ^ w[q]) * 16777619u; }
        if (!e->out) e->out = malloc((size_t)*cw * *ch * k * k * 4), changed = 1;
        if (e->out && (changed || sig != e->tfsig)) {
            memcpy(e->out, e->big, (size_t)*cw * *ch * k * k * 4);
            tf_draw(e->out, *cw * k, *ch * k, *cw * k, (float)k, tp, tn);
            e->tfsig = sig; g_hd2d_version++;
        }
        if (e->out) pic = e->out;
    }
    *src = pic; *sw = *cw * k; *cx = 0; *cy = 0; *cw *= k; *ch *= k;
    return k;
}
static int hd2d_swap(const u32 **src, int *sw, int *cx, int *cy, int *cw, int *ch, float dw, int filt) {
    return hd2d_get(src, sw, cx, cy, cw, ch, (int)floorf(dw / *cw + 0.25f), filt);
}
/* gpu2d.c: the main picture's 2D (w x h, see-through where the 3D shows) enlarged k times (or
 * less: *k_out), if the 2D filter covers it (hud: it holds the field HUD); NULL if not. */
const u32 *single_hd2d(const u32 *src, int w, int h, int k, int hud, int *k_out, u32 *version) {
    int filt = g_hd2d && !(g_hd2d == 2 && hud);
    if (!filt && !tf_active()) return NULL;
    int sw = w, cx = 0, cy = 0, cw = w, ch = h;
    int kk = hd2d_get(&src, &sw, &cx, &cy, &cw, &ch, k, filt);
    if (!kk) return NULL;
    *k_out = kk; *version = g_hd2d_version;
    return src;
}

static void blit(const u32 *src, int sw, int sh, int cx, int cy, int cw, int ch,
                 float dx, float dy, float dw, float dh, int alpha, float radius, int circle, int srcalpha) {
    (void)sh;
    {   int filt = g_hd2d && g_blit_role && !(g_hd2d == 2 && g_blit_role == R2D_HUD);
        if ((filt || (g_blit_role && !g_blit_noletters && tf_active())) && !circle && cw >= 4 && ch >= 4 && dw >= cw * 1.75f && dh >= ch * 1.75f)
            hd2d_swap(&src, &sw, &cx, &cy, &cw, &ch, dw, filt); }
    int x0 = (int)floorf(dx), y0 = (int)floorf(dy), x1 = (int)ceilf(dx + dw), y1 = (int)ceilf(dy + dh);
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > g_cw) x1 = g_cw; if (y1 > g_ch) y1 = g_ch;
    if (x0 >= x1 || y0 >= y1 || cw <= 0 || ch <= 0) return;
    touched(x0, y0, x1, y1);
    float sx = cw / dw, sy = ch / dh;
    int nearest = fabsf(dw / cw - roundf(dw / cw)) < 0.01f && dw >= cw;
    /* source columns (and bilinear weights) per canvas column, computed once */
    static int ca[4096], cb[4096], ct[4096];
    for (int x = x0; x < x1; x++) {
        if (nearest) {
            int ix = (int)((x - dx) * sx);
            ca[x] = ix < 0 ? 0 : ix >= cw ? cw - 1 : ix; cb[x] = ca[x]; ct[x] = 0;
        } else {
            float fx = (x + 0.5f - dx) * sx - 0.5f;
            int ix = (int)floorf(fx);
            ct[x] = (int)((fx - ix) * 256);
            ca[x] = ix < 0 ? 0 : ix >= cw ? cw - 1 : ix;
            cb[x] = ix + 1 >= cw ? cw - 1 : ix + 1 < 0 ? 0 : ix + 1;
        }
        if (srcalpha) ct[x] = ct[x] < 128 ? 0 : 256;   /* transparent texels: nearest, no colour bleeding */
    }
    BlitJob J = {src, sw, cx, cy, cw, ch, dx, dy, dw, dh, sy, radius, alpha, circle, srcalpha, nearest, x0, x1, y0, y1, ca, cb, ct};
    if ((long)(x1 - x0) * (y1 - y0) >= 150000) pool_run(blit_band, &J);   /* big ones on every core */
    else blit_rows(&J, y0, y1);
}

static void fill(float dx, float dy, float dw, float dh, u32 color, int alpha, float radius) {
    static const u32 one = 0;
    (void)one;
    u32 px[1] = {color};
    blit(px, 1, 1, 0, 0, 1, 1, dx, dy, dw, dh, alpha, radius, 0, 0);
}

/* A soft, darkened version of a picture filling the canvas (behind menus). */
static void main_layer(const u32 *px, int w, int h, float x, float y, float dw, float dh);
static int g_mainl_soft_ok(const u32 *px);
static int g_backdrop_direct;   /* drawn into the canvas itself (the settings menu's own picture) */
/* the scene behind a board, out of focus and darkened: 32x24 samples spread over the
 * canvas (darkened while still small; the graphics card spreads them when it can) */
static void backdrop_blur(const u32 *img, int w, int h, int darken) {
    static u32 small[32 * 24];
    for (int y = 0; y < 24; y++) for (int x = 0; x < 32; x++) {
        u32 r = 0, g = 0, b = 0, n = 0;
        int x0 = x * w / 32, x1 = (x + 1) * w / 32, y0 = y * h / 24, y1 = (y + 1) * h / 24;
        for (int yy = y0; yy < y1; yy += 2) for (int xx = x0; xx < x1; xx += 2) {
            u32 c = img[yy * w + xx]; r += (c >> 16) & 0xFF; g += (c >> 8) & 0xFF; b += c & 0xFF; n++;
        }
        if (!n) n = 1;
        small[y * 32 + x] = mix(0xFF000000u | (r / n) << 16 | (g / n) << 8 | (b / n), 0xFF000000u, darken);
    }
    if (g_backdrop_direct) { blit(small, 32, 24, 0, 0, 32, 24, 0, 0, (float)g_cw + 1.0f, (float)g_ch + 1.0f, 256, 0, 0, 0); return; }
    main_layer(small, 32, 24, 0, 0, (float)g_cw + 1.0f, (float)g_ch + 1.0f);   /* (not a whole multiple: smooth) */
    if (g_mainl_soft_ok(small)) return;
}

static void dim(int amount /* 0..256 darker */) {
    for (int i = 0; i < g_cw * g_ch; i++) g_canvas[i] = mix(g_canvas[i], 0xFF000000u, amount);
    touched_all();
}

/* A framed panel: soft shadow, dark rim, then the picture. */
static void framed(const u32 *src, int sw, int sh, int cx, int cy, int cw, int ch,
                   float dx, float dy, float dw, float dh, int alpha) {
    float r = g_ch * 0.02f, b = g_ch * 0.006f;
    fill(dx - b + g_ch * 0.006f, dy - b + g_ch * 0.008f, dw + 2 * b, dh + 2 * b, 0xFF000000u, alpha / 3, r + b);
    fill(dx - b, dy - b, dw + 2 * b, dh + 2 * b, 0xFF2A2018u, alpha, r + b);
    blit(src, sw, sh, cx, cy, cw, ch, dx, dy, dw, dh, alpha, r, 0, 0);
}

/* ------------------------------------------------------------- analysis */
static int is_dark(u32 c) { return ((c >> 16) & 0xFF) + ((c >> 8) & 0xFF) + (c & 0xFF) < 60; }

/* Classify a DS-width picture of the non-touch screen. */
enum { TOP_PICTURE, TOP_EMPTY, TOP_TEXT };
static int classify_top(const u32 *img, int *bx0, int *by0, int *bx1, int *by1) {
    int dark = 0, x0 = 256, y0 = 192, x1 = 0, y1 = 0;
    for (int y = 0; y < 192; y += 2)
        for (int x = 0; x < 256; x += 2) {
            u32 c = img[y * 256 + x];
            if (is_dark(c)) { dark++; continue; }
            if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
        }
    int total = 128 * 96;
    *bx0 = x0; *by0 = y0; *bx1 = x1 + 2; *by1 = y1 + 2;
    if (dark > total * 97 / 100) return TOP_EMPTY;
    /* a message box: mostly black, the rest one light rectangle low on the screen */
    if (dark > total * 55 / 100 && y0 > 60 && x1 - x0 > 120) return TOP_TEXT;
    return TOP_PICTURE;
}

/* The message box of the other screen as a whole box. The game puts it at the
 * bottom of the top screen with its lower edge hidden by the DS's screen gap; over
 * the picture it needs that edge, so the box is completed by mirroring its own top
 * border (and the padding above the first line of text) below the last line.
 * img: a transparent 2D-only job of that screen. Returns a 256-wide buffer. */
static u32 g_box[256 * 256];
static const u32 *message_box(const u32 *img, int *bw, int *bh) {
    int x0 = 256, y0 = 192, x1 = -1, y1 = -1, cropped = 0;
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++)
        if (img[y * 256 + x] >> 24) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
    if (x1 < 0) return NULL;
    {   /* the box is the biggest lit, connected patch: other things the screen still
         * shows (a black backdrop, a chart's markers in Bellumbeck's fight) stay out */
        static u16 lab[256 * 192]; static int stack[256 * 192];
        memset(lab, 0, sizeof lab);
        int best = 0, bn = 0, bx0 = 0, by0 = 0, bx1 = 0, by1 = 0, nl = 0;
        for (int i = 0; i < 256 * 192; i++) {
            u32 c = img[i];
            if (lab[i] || !(c >> 24) || ((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255) < 120) continue;
            int sp = 0, n = 0, cx0 = 256, cy0 = 192, cx1 = -1, cy1 = -1; nl++;
            lab[i] = (u16)nl; stack[sp++] = i;
            while (sp) {
                int k = stack[--sp], x = k & 255, y = k >> 8; n++;
                if (x < cx0) cx0 = x; if (x > cx1) cx1 = x; if (y < cy0) cy0 = y; if (y > cy1) cy1 = y;
                static const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
                for (int d = 0; d < 4; d++) {
                    int xx = x + dx[d], yy = y + dy[d];
                    if (xx < 0 || xx >= 256 || yy < 0 || yy >= 192) continue;
                    int j = yy * 256 + xx; u32 cc = img[j];
                    if (lab[j] || !(cc >> 24) || ((cc >> 16) & 255) + ((cc >> 8) & 255) + (cc & 255) < 120) continue;
                    lab[j] = (u16)nl; stack[sp++] = j;
                }
            }
            if (n > bn) { bn = n; best = nl; bx0 = cx0; by0 = cy0; bx1 = cx1; by1 = cy1; }
        }
        (void)best;
        if (bn >= 2000 && (bx0 - x0 > 6 || x1 - bx1 > 6 || by0 - y0 > 6 || y1 - by1 > 6)) {   /* (only when something else was there) */
            /* grow by the box's dark rim, a pixel or two */
            x0 = bx0 > 2 ? bx0 - 2 : 0; y0 = by0 > 2 ? by0 - 2 : 0; x1 = bx1 + 2 < 255 ? bx1 + 2 : 255; y1 = by1 + 2 < 191 ? by1 + 2 : 191;
            cropped = 1;
        }
    }
    x1++; y1++;
    int w = x1 - x0, h = y1 - y0;
    /* rows of the box that hold text: pixels much darker than the box at its middle */
    u32 ref = img[((y0 + y1) / 2) * 256 + x0 + 3];
    int lref = ((ref >> 16) & 255) + ((ref >> 8) & 255) + (ref & 255);
    int first = -1, last = -1;
    for (int y = y0; y < y1; y++)
        for (int x = x0 + 4; x < x1 - 4; x++) {
            u32 c = img[y * 256 + x];
            int l = ((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255);
            if ((c >> 24) && l < lref - 200) { if (first < 0) first = y; last = y; break; }
        }
    int extra = 0;
    if (y1 >= 190 && first >= 0) {
        int top_pad = first - y0, bot_pad = y1 - 1 - last;
        extra = top_pad - bot_pad;
        if (extra < 0) extra = 0;
        if (h + extra > 256) extra = 256 - h;
    }
    for (int y = 0; y < h + extra; y++) {
        int sy = y < h ? y0 + y : y0 + (h + extra - 1 - y);   /* mirrored top rows */
        memcpy(&g_box[y * w], &img[sy * 256 + x0], (size_t)w * 4);
    }
    if (cropped)   /* what was behind the box's rounded corners (black) goes */
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            if (x > 3 && x < w - 4 && y > 3 && y < h - 4) continue;
            u32 c = g_box[y * w + x];
            if (((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255) < 40) g_box[y * w + x] = 0;
        }
    *bw = w; *bh = h + extra;
    return g_box;
}

/* ------------------------------------------------------------- 3D per screen */
/* In scenes with 3D on both screens the game renders the top and the bottom view
 * on alternate frames. Each 3D frame is kept for the screen it is shown on, so the
 * two views can be put back together. */
#define S3W 768
extern u16 g_3d_wide[192][S3W];
extern u8 g_3d_wide_alpha[192][S3W];
extern int g_3d_wide_ext;
extern int g_3d_ext_override;
static u32 g_s3d[2][192 * S3W];   /* [0] top screen, [1] bottom screen; ARGB */
static u32 g_s2d[2][2][256 * 192];   /* [engine][screen]: 2D layers (no 3D, no capture bitmaps) the
                                        engine last showed on that screen */
static int g_s3d_w[2];
static u64 g_s3d_frame[2] = {~0ull, ~0ull};
static u64 g_s3d_seen[2] = {~0ull, ~0ull};   /* last frame each screen showed 3D, fresh or not */

static inline u32 rgb555(u16 c) {
    u32 r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2);
}



/* THE SHOP LEDGER: the pieces of the two 3D views it shows (the shopkeeper from the
 * upper one, the wares from the lower one), at the high resolution when there is
 * one; taken as each view is rendered (the two alternate). Only the piece is
 * brought back from the graphics card (gpu3d_grab), and the wares' only when their
 * pictures are to be made again. A wares pixel keeps its polygon ID in the top byte
 * (0x80 | ID; 0: nothing drawn): the game gives every ware an ID of its own, which
 * cuts it cleanly out of the counter. */
static int g_ledger_on, g_ledger_want_wares;
typedef struct { u32 *px; size_t cap; int w, h, S; u64 frame; } LedgerPic;
static LedgerPic g_lpic[2];
static const int k_lcrop[2][4] = {{51, 0, 154, 140}, {16, 16, 224, 148}};   /* x, y, w, h (DS pixels) */
static void ledger_grab(int scr) {
    if (scr == 1 && !g_ledger_want_wares) return;
    const int *cr = k_lcrop[scr];
    LedgerPic *p = &g_lpic[scr];
    size_t need = (size_t)cr[2] * cr[3] * HD_SMAX * HD_SMAX;
    if (need > p->cap) { free(p->px); p->px = malloc(need * 4); p->cap = p->px ? need : 0; }
    int S;
    if (!p->px || !gpu3d_grab(cr[0], cr[1], cr[2], cr[3], p->px, p->cap, &S)) return;
    p->w = cr[2] * S; p->h = cr[3] * S; p->S = S; p->frame = g_frames;
    if (scr == 1) g_ledger_want_wares = 0;
    { const char *d = getenv("PH_LEDGERDUMP"); static int k;
      if (d && k < 6) { char path[300]; snprintf(path, sizeof path, "%s/grab%d_scr%d.png", d, k++, scr); int write_png(const char *p, const u32 *argb, int w, int h);
          u32 *t = malloc((size_t)p->w * p->h * 4); for (size_t i = 0; i < (size_t)p->w * p->h; i++) t[i] = p->px[i] | 0xFF000000u; write_png(path, t, p->w, p->h);
          for (size_t i = 0; i < (size_t)p->w * p->h; i++) { u32 id = p->px[i] >> 24; t[i] = 0xFF000000u | (id & 0x80 ? ((id & 63) * 37 % 256) << 16 | ((id & 63) * 91 % 256) << 8 | ((id & 63) * 53 % 256) : 0); }
          snprintf(path, sizeof path, "%s/id%d_scr%d.png", d, k - 1, scr); write_png(path, t, p->w, p->h); free(t); } }
    if (scr == 0) for (size_t i = 0, n = (size_t)p->w * p->h; i < n; i++) p->px[i] = p->px[i] ? p->px[i] | 0xFF000000u : 0xFF000000u;
    { static int lg = -1; if (lg < 0) lg = getenv("PH_LEDGERLOG") != NULL;
      if (lg) fprintf(stderr, "[ledger] f%llu grab scr %d S %d\n", (unsigned long long)g_frames, scr, S); }
}

/* Called at the start of each frame's 2D render: g_3d_wide is what engine A shows now. */
void single_pre(void) {
    u32 dc_a; memcpy(&dc_a, &g_io9[0], 4);
    if (!((dc_a & 8) && (dc_a & 0x100))) return;
    int scr = gpu_a_on_top() ? 0 : 1;
    { void gpu3d_note_half(int); extern int g_3d_union; if (g_3d_union) gpu3d_note_half(scr); }   /* which half that list draws */
    /* a render that was skipped leaves the last picture in place: keep it for its own screen */
    extern u32 g_3d_serial; extern int g_3d_skip_parity; static u32 last = ~0u; static int last_scr = -1;
    if (g_3d_skip_parity >= 0 && g_3d_serial == last) { g_s3d_seen[scr] = g_frames; return; }
    /* no new picture since the last one, and the screens have changed places: what engine A shows is still the
     * other screen's picture. With 3D on both screens in turn, a frame the game ran late (the Salvage Arm's dive)
     * swapped the screens without a new list, and that picture was filed under the wrong screen: each screen's view
     * flashed the other's every few frames ("flickering textures", reported) */
    if (g_3d_serial == last && last_scr >= 0 && scr != last_scr) { g_s3d_seen[scr] = g_frames; return; }
    last = g_3d_serial; last_scr = scr;
    g_s3d_seen[scr] = g_frames;
    int w = 256 + 2 * g_3d_wide_ext;
    if (w > S3W) w = S3W;
    for (int y = 0; y < 192; y++) {
        u32 *o = &g_s3d[scr][y * w];
        for (int x = 0; x < w; x++) { u16 c = g_3d_wide[y][x]; o[x] = (c & 0x8000) ? rgb555(c) : 0xFF000000u; }
    }
    g_s3d_w[scr] = w; g_s3d_frame[scr] = g_frames;
    if (g_ledger_on) ledger_grab(scr);
}

/* game state (gamestate.c): per game */
static int course_is(const char *name) { return gs_course_is(name); }
/* Tetra's call at the start of the game ("Save me... Link...", demo messages 40 and 41, on Mercay before Link wakes
 * on the beach): a swirl that fills the DS's screen and no more. Widened, its edges showed (lines down the sides, grey
 * pieces in the top corners), so the picture is enlarged to the width instead. On from either message until the
 * beach scene's own (42) or the fade to black after 41; from Mercay's loading right after the opening (the swirl
 * fades in before the first words) */
static int tetra_vision(void) {
    static int on, after41; static char last[24];
    const char *c = g_game_ph ? gs_course() : NULL;
    if (c && !(c[0] >= 'a' && c[0] <= 'z')) c = NULL;   /* (no name, or a blank one while Mercay loads) */
    if (c && strcmp(c, last)) {   /* (it starts as Mercay loads after the opening's last scene, before its words) */
        if (!strcmp(c, "isle_main") && !strcmp(last, "demo_op")) on = 1;
        if (getenv("PH_VISIONLOG")) fprintf(stderr, "[vision] f%llu course %s -> %s on %d\n", (unsigned long long)g_frames, last, c, on);
        snprintf(last, sizeof last, "%s", c);
    }
    if (!g_game_ph || !c) return 0;   /* (between courses: kept) */
    if (strcmp(c, "isle_main")) { on = after41 = 0; return 0; }
    u32 mp = rd32(0x027E0C68u + 0x40); const char *f = NULL;
    int m = mp >= 0x02000000u && mp < 0x02400000u ? dialogue_message_at(rd32(mp + 0x12C), &f) : -1;
    int demo = m >= 0 && f && !strcmp(f, "demo");
    if (demo && (m == 40 || m == 41)) on = 1;
    if (demo && m == 41) after41 = 1;
    if (on && ((demo && m >= 42) || (after41 && m < 0 && (s32)rd32(0x027E0618u + 0xCC + 8) <= -16))) on = after41 = 0;
    return on;
}
static int game_mode(void) { return gs_mode(); }

static u32 g_hudw[768 * 192]; static int g_hudw_w = 256;   /* bottom-screen HUD, widescreen */
/* a second touch mapping for stitched scenes: the HUD drawn full size over them */
static Placed g_hud_place; static int g_hud_ok; static const u32 *g_hud_img;

/* soften the line where two halves of a stitched picture meet */
/* The bottom screen's HUD at full size with its elements at the screen edges, as in
 * the field view; a touch on one of its pixels goes to the HUD (single_touch). */
static void draw_hud(int touch) {
    float hs = (float)g_ch / 192.0f;
    int w = g_hudw_w;
    float x = (g_cw - w * hs) * 0.5f;
    ROLE(R2D_HUD, blit(g_hudw, w, 192, 0, 0, w, 192, x, 0, w * hs, (float)g_ch, 256, 0, 0, 1));
    g_hud_place = (Placed){x, 0, hs, w, 192, touch, w > 256};
    g_hud_img = g_hudw; g_hud_ok = 1;
}

static void merge_main(void);
static void feather_seam(int ys, int h) {
    touched(0, ys - h - 2, g_cw, ys + h + 2);
    merge_main();
    for (int x = 0; x < g_cw; x++) {
        u32 a = g_canvas[(ys - h - 1) * g_cw + x], b = g_canvas[(ys + h) * g_cw + x];
        for (int k = -h; k < h; k++) {
            int y = ys + k; u32 *p = &g_canvas[y * g_cw + x];
            int t = (k + h) * 256 / (2 * h);
            u32 g = lerp_px(a, b, t);
            int w = 256 - abs(k * 2 + 1) * 256 / (2 * h);   /* strongest at the seam */
            *p = mix(*p, g, w);
        }
    }
}

/* A menu board: the two screens' backdrops were one tall panel on the DS (the top
 * screen has its upper frame, the bottom screen its lower one). Put back together
 * and stretched by repeating the inside (9-slice, mirrored so nothing seams), it
 * becomes one panel the size of the canvas. Out: W x H in DS pixels. */
static u32 g_board[768 * 400];
static void build_board(const u32 *top, const u32 *bot, int W, int H) {
    enum { BX = 24, BY = 36 };   /* frame sizes; the inside starts below the panel's inner frame line */
    const int nx = 256 - 2 * BX, ny = 192 - 2 * BY;
    for (int Y = 0; Y < H; Y++) {
        int ys;
        if (Y < BY) ys = Y;
        else if (Y >= H - BY) ys = 192 - (H - Y);
        else { int t = (Y - BY) % (2 * ny); ys = BY + (t < ny ? t : 2 * ny - 1 - t); }
        /* upper frame from the top screen, everything else from the touch screen's
         * panel (the two panels' inner edges don't match) */
        const u32 *src = Y < BY ? &top[ys * 256] : &bot[ys * 256];
        for (int X = 0; X < W; X++) {
            int xs;
            if (X < BX) xs = X;
            else if (X >= W - BX) xs = 256 - (W - X);
            else { int t = (X - BX) % (2 * nx); xs = BX + (t < nx ? t : 2 * nx - 1 - t); }
            g_board[Y * W + X] = src[xs] | 0xFF000000u;
        }
    }
}
/* A button on its own in a bottom corner of a transparent 256x192 sprite layer:
 * the sprite pixels connected to the corner, if they form a small separate piece. */
static u32 g_btn[2][256 * 192];   /* the buttons found, alone */
static int corner_button(const u32 *img, int right, int *x0, int *x1, int *y0) {
    static u8 seen[256 * 192];
    u32 *out = g_btn[right];
    static int stack[256 * 192];
    memset(seen, 0, sizeof seen);
    int n = 0, lo = 256, hi = -1, top = 192;
    for (int y = 164; y < 192; y++)
        for (int k = 0; k < 6; k++) {
            int x = right ? 255 - k : k, i = y * 256 + x;
            if ((img[i] >> 24) && !seen[i]) { seen[i] = 1; stack[n++] = i; }
        }
    int count = 0;
    while (n) {
        int i = stack[--n], x = i & 255, y = i >> 8;
        if (++count > 4000) return 0;   /* too big to be a button */
        if (x < lo) lo = x; if (x > hi) hi = x; if (y < top) top = y;
        for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {   /* gaps of a pixel join */
            int X = x + dx, Y = y + dy;
            if (X < 0 || X > 255 || Y < 0 || Y > 191) continue;
            int j = Y * 256 + X;
            if (!seen[j] && (img[j] >> 24)) { seen[j] = 1; stack[n++] = j; }
        }
    }
    if (hi < 0 || hi - lo > 48 || top < 140) return 0;
    for (int i = 0; i < 256 * 192; i++) out[i] = seen[i] ? img[i] : 0;
    *x0 = lo; *x1 = hi + 1; *y0 = top;
    return 1;
}
static int coverage(const u32 *img) {
    int n = 0;
    for (int y = 0; y < 192; y += 4) for (int x = 0; x < 256; x += 4) n += (img[y * 256 + x] >> 24) != 0;
    return n * 100 / (64 * 48);
}

/* A focus ring that reads on any background: a dark outline around a bright core. */
static void outline(float x, float y, float w, float h, float t, u32 c, int a) {
    fill(x - t, y - t, w + 2 * t, t, c, a, 0);
    fill(x - t, y + h, w + 2 * t, t, c, a, 0);
    fill(x - t, y, t, h, c, a, 0);
    fill(x + w, y, t, h, c, a, 0);
}
/* An anti-aliased rounded-rectangle band: the pixels whose distance from the rounded
 * rect (x, y, w, h, corner r) is between d0 and d1 (negative: inside), the colour's
 * alpha fading over a pixel at each edge (soft > 0: over that many pixels outside,
 * a glow). */
double host_seconds(void);
static void rr_band(float x, float y, float w, float h, float r, float d0, float d1, float soft, u32 c, int alpha) {
    if (w <= 0 || h <= 0 || alpha <= 0) return;
    if (r > w * 0.5f) r = w * 0.5f; if (r > h * 0.5f) r = h * 0.5f;
    float reach = d1 + soft + 1;
    int X0 = (int)floorf(x - reach), Y0 = (int)floorf(y - reach), X1 = (int)ceilf(x + w + reach), Y1 = (int)ceilf(y + h + reach);
    if (X0 < 0) X0 = 0; if (Y0 < 0) Y0 = 0; if (X1 > g_cw) X1 = g_cw; if (Y1 > g_ch) Y1 = g_ch;
    if (X0 >= X1 || Y0 >= Y1) return;
    touched(X0, Y0, X1, Y1);
    float cx = x + w * 0.5f, cy = y + h * 0.5f, hx = w * 0.5f - r, hy = h * 0.5f - r;
    for (int py = Y0; py < Y1; py++) {
        u32 *row = &g_canvas[py * g_cw];
        float qy = fabsf(py + 0.5f - cy) - hy;
        /* (between the corners (qy <= 0) the distance is max(qx, qy) - r, so the middle of the row, where qx <= qy, is
         * one distance: skipped or filled at one alpha without the per-pixel work. The file screen's ring round a file
         * panel was most of the screen's time: five bands over ~300,000 pixels each) */
        int m0 = X1, m1 = X1;
        if (qy <= 0) {
            float half = hx + qy;   /* (|px + 0.5 - cx| <= half: qx <= qy) */
            if (half > 0) {
                int a0 = (int)ceilf(cx - half - 0.5f), a1 = (int)floorf(cx + half - 0.5f) + 1;
                if (a0 < X0) a0 = X0; if (a1 > X1) a1 = X1;
                if (a0 < a1) {
                    float d = qy - r, a;
                    int k = 0;
                    if (d >= d0 - 0.5f) {
                        if (d <= d1) a = fminf(1.0f, d - (d0 - 0.5f)) * fminf(1.0f, d1 + 0.5f - d);
                        else if (soft > 0) { a = 1.0f - (d - d1) / soft; a = a > 0 ? a * a : 0; }
                        else { a = d1 + 0.5f - d; if (a < 0) a = 0; }
                        k = (int)(a * alpha); if (k > 256) k = 256;
                    }
                    if (k > 0) for (int px = a0; px < a1; px++) row[px] = mix(row[px], c | 0xFF000000u, k);
                    m0 = a0; m1 = a1;
                }
            }
        }
        for (int px = X0; px < X1; px++) {
            if (px == m0) { px = m1 - 1; continue; }
            float qx = fabsf(px + 0.5f - cx) - hx;
            float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0.0f) - r;   /* signed distance */
            float a;
            if (d < d0 - 0.5f) continue;
            if (d <= d1) a = fminf(1.0f, d - (d0 - 0.5f)) * fminf(1.0f, d1 + 0.5f - d);
            else if (soft > 0) { a = 1.0f - (d - d1) / soft; if (a <= 0) continue; a = a * a; }
            else { a = d1 + 0.5f - d; if (a <= 0) continue; }
            int k = (int)(a * alpha);
            if (k > 0) row[px] = mix(row[px], c | 0xFF000000u, k > 256 ? 256 : k);
        }
    }
}
/* The selection highlight: a rounded gold border with a dark edge and a soft warm glow,
 * a faint warm tint inside, and gold corner brackets that breathe outward. */
static int g_ring_a = 256;   /* the ring fades with the screen it marks (the game's fades darken its own cursor too) */
#define RA(a) ((int)(a) * g_ring_a >> 8)
static void focus_ring(float x, float y, float w, float h, float t) {
    if (g_ring_a <= 0) return;
    float ph = (float)host_seconds() * 3.2f, br = 0.5f + 0.5f * sinf(ph);   /* 0..1, ~2 s a breath */
    float r = fminf(fminf(w, h) * 0.22f, t * 6.0f), T = fmaxf(t, 1.5f);
    rr_band(x, y, w, h, r, -9999, -T * 0.2f, 0, 0xFFFFF2C8u, RA((int)(22 + 18 * br)));          /* the warm tint */
    rr_band(x, y, w, h, r, T * 0.9f, T * 0.9f, T * (3.0f + 2.0f * br), 0xFFFFD25Au, RA((int)(70 + 50 * br)));   /* the glow */
    rr_band(x, y, w, h, r, -T * 0.15f, T * 1.25f, 0, 0xFF3A2410u, RA(210));                      /* the dark edge */
    rr_band(x, y, w, h, r, T * 0.1f, T * 0.95f, 0, 0xFFFFDF78u, RA(256));                        /* the gold line */
    rr_band(x, y, w, h, r, T * 0.1f, T * 0.4f, 0, 0xFFFFF6D8u, RA(150));                         /* its highlight */
    /* corner brackets, just outside, breathing out and in */
    float o = T * (2.2f + 1.6f * br), L = fminf(fminf(w, h) * 0.32f, T * 9.0f), bt = T * 1.15f;
    for (int k = 0; k < 4; k++) {
        float sxn = (k & 1) ? 1.0f : -1.0f, syn = (k & 2) ? 1.0f : -1.0f;
        float cx = (k & 1) ? x + w + o : x - o, cy = (k & 2) ? y + h + o : y - o;
        /* (cx, cy) is the bracket's outer corner: an arm along x and one along y, inward */
        float hx0 = sxn > 0 ? cx - L : cx, hy0 = syn > 0 ? cy - bt : cy;
        float vx0 = sxn > 0 ? cx - bt : cx, vy0 = syn > 0 ? cy - L : cy;
        float sh = T * 0.35f;   /* shadow, then gold */
        fill(hx0 + sh, hy0 + sh, L, bt, 0xFF2A1A0Cu, 150, bt * 0.5f);
        fill(vx0 + sh, vy0 + sh, bt, L, 0xFF2A1A0Cu, 150, bt * 0.5f);
        fill(hx0, hy0, L, bt, 0xFFFFE08Au, 256, bt * 0.5f);
        fill(vx0, vy0, bt, L, 0xFFFFE08Au, 256, bt * 0.5f);
    }
}


/* ------------------------------------------------------------- text and prompts */
/* text in the game's font: top-left at x,y, px canvas pixels per font pixel */
/* (the game's font is pixel art: where a whole number of canvas pixels per font
 * pixel is near the size asked for, it is drawn at that, from a whole pixel, so it
 * stays crisp) */
static int font_crisp(void);
static float snap_px(float px) { float r = floorf(px + 0.5f); return px >= 1.5f && fabsf(r - px) <= px * 0.18f && !font_crisp() ? r : px; }
/* With the 2D filter on, the port's own text is drawn crisp too: the glyph's coverage enlarged smoothly, then its edge
 * (half coverage) made sharp, about a screen pixel wide: clean curved letters at any size, as the filter's Crisp style
 * gives the game's text (texfilter_hd.c) */
static int font_crisp(void) { return g_hd2d != 0; }
/* a glyph's coverage at a size and a quarter-pixel position, drawn once and kept */
typedef struct { u32 c; float px; u8 fx, fy, set, crisp; int w, h; u8 *m; } GMask;
static GMask g_gmask[4096];
static const GMask *glyph_mask(u32 c, const FontGlyph *g, float px, float gx, float y) {
    int fxq = (int)((gx - floorf(gx)) * 4) & 3, fyq = (int)((y - floorf(y)) * 4) & 3;
    u32 h = (c * 2654435761u) ^ (u32)(px * 977.0f) ^ (u32)(fxq * 131 + fyq * 7919);
    GMask *e = &g_gmask[h & 4095];
    int crisp = font_crisp() && px >= 1.75f;
    if (e->set && e->c == c && e->px == px && e->fx == fxq && e->fy == fyq && e->crisp == crisp) return e;
    float ox = fxq / 4.0f, oy = fyq / 4.0f;   /* the glyph's origin inside its first pixel */
    int w = (int)ceilf(ox + g->w * px) + 1, hh = (int)ceilf(oy + g->h * px) + 1;
    u8 *m = calloc((size_t)w * hh, 1);
    if (!m) return NULL;
    for (int yy = 0; yy < hh; yy++) {
        float sy = (yy + 0.5f - oy) / px - 0.5f;
        int iy = (int)floorf(sy); float fy = sy - iy;
        for (int xx = 0; xx < w; xx++) {
            float sx = (xx + 0.5f - ox) / px - 0.5f;
            int ix = (int)floorf(sx); float fx = sx - ix;
            float v = 0;
            for (int k = 0; k < 4; k++) {
                int cx = ix + (k & 1), cy = iy + (k >> 1);
                if (cx < 0 || cy < 0 || cx >= g->w || cy >= g->h) continue;
                v += g->cov[cy * 32 + cx] * ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
            }
            if (crisp) {
                float wd = 0.55f / px; if (wd > 0.5f) wd = 0.5f;
                float t = (v / 255.0f - 0.5f + wd) / (2 * wd); t = t < 0 ? 0 : t > 1 ? 1 : t;
                v = t * t * (3 - 2 * t) * 255.0f;
            }
            int a = (int)(v + 0.5f);
            m[yy * w + xx] = (u8)(a > 255 ? 255 : a);
        }
    }
    free(e->m);
    *e = (GMask){c, px, (u8)fxq, (u8)fyq, 1, (u8)crisp, w, hh, m};
    return e;
}
static float draw_text(float x, float y, float px, const char *s, u32 color, int alpha) {
    FontGlyph g;
    float want = px;
    px = snap_px(px);
    if (px != want) { x = floorf(x + 0.5f); y = floorf(y + (14 * (want - px)) * 0.5f + 0.5f); }
    float pen = x;
    while (*s) {
        u32 c = font_next(&s);
        if (!font_glyph(c, &g)) { pen += 6 * px; continue; }
        float gx = pen + g.left * px;
        if (g_text_font && c > 0x20) {   /* the text font: the new font's letter in the game font's place */
            int X0, Y0, w, h; const u8 *cv;
            if (tf_letter(c, g_tf_em * px, gx + g.width * px * 0.5f, y + (14 + g_tf_base) * px, &X0, &Y0, &w, &h, &cv)) {
                if (w > 0) touched(X0, Y0, X0 + w, Y0 + h);
                for (int j = 0; j < h; j++) {
                    int yy = Y0 + j; if (yy < 0 || yy >= g_ch) continue;
                    u32 *row = g_canvas + (size_t)yy * g_cw;
                    for (int i = 0; i < w; i++) {
                        int xx = X0 + i, a0 = cv[j * w + i]; if (!a0 || xx < 0 || xx >= g_cw) continue;
                        int a = a0 * alpha / 255;
                        if (a > 0) row[xx] = mix(row[xx], color | 0xFF000000u, a > 256 ? 256 : a);
                    }
                }
                pen += g.adv * px;
                continue;
            }
        }
        const GMask *m = glyph_mask(c, &g, px, gx, y);
        if (m) {
            int X0 = (int)floorf(gx), Y0 = (int)floorf(y);
            touched(X0, Y0, X0 + m->w, Y0 + m->h);
            for (int j = 0; j < m->h; j++) {
                int yy = Y0 + j; if (yy < 0 || yy >= g_ch) continue;
                u32 *row = g_canvas + (size_t)yy * g_cw; const u8 *mr = m->m + (size_t)j * m->w;
                for (int i = 0; i < m->w; i++) {
                    int xx = X0 + i; if (!mr[i] || xx < 0 || xx >= g_cw) continue;
                    int a = mr[i] * alpha / 255;
                    if (a > 0) row[xx] = mix(row[xx], color | 0xFF000000u, a > 256 ? 256 : a);
                }
            }
        }
        pen += g.adv * px;
    }
    return pen - x;
}
static float text_width(const char *s, float px) { return font_text_width(s) * snap_px(px); }

/* a controller button as bound (padbind.c): a face button is a coloured circle, any
 * other a dark rounded cap with its name; returns the width (drawn when draw) */
static void ring(float cx, float cy, float r, float t, u32 c, int a);
static float pad_cap(float x, float y, float h, int action, int alpha, int draw) {
    int style = dlg_pad_style(dialogue_scheme()), face = padbind_face(action);   /* 0 Xbox, 1 PlayStation, 2 Nintendo */
    const char *lab = padbind_name(action, style);
    if (face >= 0) {
        if (!draw) return h;
        static const u32 xcol[4] = {0xFF3F9B3Au, 0xFFC8392Eu, 0xFF2F6FD0u, 0xFFD9A422u};   /* A B X Y */
        static const u32 pcol[4] = {0xFF9CC2F5u, 0xFFF08A8Au, 0xFFE59AC8u, 0xFF6FD6B8u};   /* × ○ □ △ */
        u32 one[1] = {style == 1 ? 0xFF262A33u : style == 2 ? 0xFFE6E8ECu : xcol[face]};   /* Nintendo: light grey, dark letter */
        blit(one, 1, 1, 0, 0, 1, 1, x, y, h, h, alpha, 0, 1, 0);
        if (style == 2) ring(x + h / 2, y + h / 2, h * 0.47f, h * 0.05f, 0xFF7A808Cu, alpha);
        float px = h * 0.62f / 16.0f;
        draw_text(x + (h - text_width(lab, px)) * 0.5f, y + (h - 14 * px) * 0.5f - px, px, lab, style == 1 ? pcol[face] : style == 2 ? 0xFF22252Bu : 0xFFFFFFFFu, alpha);
        return h;
    }
    float px = h * 0.5f / 16.0f * 1.6f, w = text_width(lab, px) + h * 0.7f;
    if (w < h) w = h;
    if (!draw) return w;
    fill(x, y, w, h, 0xFF2C2F38u, alpha, h * 0.3f);
    draw_text(x + (w - text_width(lab, px)) * 0.5f, y + (h - 16 * px) * 0.5f + px, px, lab, 0xFFFFFFFFu, alpha);
    return w;
}
/* the action button as the player knows it: a key cap, or the pad's face button */
/* (roll: the roll button's cap instead, for a second choice in a prompt) */
static float button_width2(float h, int roll) {
    if (dialogue_scheme() == DLG_KBM) { float w = text_width(keybind_name(roll ? KB_ROLL : KB_ACTION), h * 0.5f / 16.0f * 1.6f) + h * 0.7f; return w < h ? h : w; }
    return pad_cap(0, 0, h, roll ? PB_ROLL : PB_ACTION, 0, 0);
}
static float button_width(float h) { return button_width2(h, 0); }
static void draw_button2(float x, float y, float h, int alpha, int roll) {
    int sch = dialogue_scheme();
    if (sch == DLG_KBM) {
        float px = h * 0.5f / 16.0f * 1.6f, w = button_width2(h, roll);
        fill(x, y + h * 0.08f, w, h, 0xFF15130Fu, alpha * 3 / 4, h * 0.22f);              /* key's side */
        fill(x, y, w, h * 0.92f, 0xFFEDE6D2u, alpha, h * 0.22f);
        const char *t = keybind_name(roll ? KB_ROLL : KB_ACTION);
        draw_text(x + (w - text_width(t, px)) * 0.5f, y + (h * 0.92f - 16 * px) * 0.5f + px, px, t, 0xFF2A241Au, alpha);
        return;
    }
    pad_cap(x, y, h, roll ? PB_ROLL : PB_ACTION, alpha, 1);
}
static void draw_button(float x, float y, float h, int alpha) { draw_button2(x, y, h, alpha, 0); }


/* The "look at the top screen" icon in messages (code 01:15, a little DS with its
 * top screen lit, a 16x16 sprite with an 8x8 one over its upper half, palette 2):
 * the top screen is the map here, so it becomes the control that shows the map. */
int gpu2d_obj_wide_dx(int e, int i);
static int g_map_icon;   /* shown this frame */
int single_map_icon(void) { return g_map_icon; }
static int find_map_icon(int e, int *x, int *y, int *dx) {
    /* the 8x8 piece is the lit top screen, and it blinks: it changes tile, is gone for 10
     * frames out of every ~44, and can stay off once the page is written out; so once the
     * pair has been seen, the body alone (same place, same tile) counts for as long as it
     * stays there. Without that the D-pad / key drawn over the icon flashed off (the DS
     * icon showing through) and D-pad down went to the game instead of showing the map. */
    static int last_x = -1, last_y, last_tile, last_e;
    const u8 *oam = g_oam + e * 0x400;
    int body = -1;
    for (int i = 0; i < 128; i++) {
        u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8), a2 = (u16)(oam[i * 8 + 4] | oam[i * 8 + 5] << 8);
        if ((a0 & 0x300) == 0x200 || (a0 >> 14) != 0 || (a1 >> 14) != 1 || (a2 >> 12) != 2) continue;   /* 16x16, palette 2 */
        int ox = a1 & 0x1FF, oy = a0 & 0xFF;
        if (ox >= 256 || oy >= 192) continue;
        if (ox == last_x && oy == last_y && e == last_e && (a2 & 0x3FF) == last_tile) body = i;
        for (int j = 0; j < 128; j++) {
            u16 b0 = (u16)(oam[j * 8] | oam[j * 8 + 1] << 8), b1 = (u16)(oam[j * 8 + 2] | oam[j * 8 + 3] << 8), b2 = (u16)(oam[j * 8 + 4] | oam[j * 8 + 5] << 8);
            if (j == i || (b0 & 0x300) == 0x200 || (b0 >> 14) || (b1 >> 14) || (b2 >> 12) != 2) continue;   /* 8x8, palette 2 */
            int bx = b1 & 0x1FF, by = b0 & 0xFF;
            if (bx - ox >= 1 && bx - ox <= 5 && by == oy) {
                *x = ox; *y = oy; *dx = gpu2d_obj_wide_dx(e, i);
                last_x = ox; last_y = oy; last_e = e; last_tile = a2 & 0x3FF;
                return 1;
            }
        }
    }
    if (body >= 0) { *x = last_x; *y = last_y; *dx = gpu2d_obj_wide_dx(e, body); return 1; }
    last_x = -1;   /* the icon has gone: the next one is matched whole first */
    return 0;
}
static void draw_map_icon(void) {
    g_map_icon = 0;
    if (!g_touch_ok) return;
    int e = gpu_a_on_top() ? 1 : 0, ix, iy, dx;
    if (!find_map_icon(e, &ix, &iy, &dx)) return;
    g_map_icon = 1;
    if (g_peek) return;   /* the map is up */
    const Placed *p = &g_touch_place;
    float s = p->s, cx = p->x + (ix + 8 + (p->wide ? dx : 0)) * s, cy = p->y + (iy + 8) * s;
    float h = 19 * s;
    if (dialogue_scheme() == DLG_KBM) {   /* the M key */
        float px = h * 0.8f / 16.0f, w = h * 1.05f;
        fill(cx - w / 2, cy - h / 2 + h * 0.08f, w, h, 0xFF15130Fu, 220, h * 0.2f);
        fill(cx - w / 2, cy - h / 2, w, h * 0.92f, 0xFFEDE6D2u, 256, h * 0.2f);
        draw_text(cx - text_width("M", px) / 2, cy - h / 2 + (h * 0.92f - 14 * px) / 2 - px, px, "M", 0xFF2A241Au, 256);
        return;
    }
    /* a D-pad with the down arm lit */
    fill(cx - h / 2, cy - h / 2, h, h, 0xFF2A2420u, 240, h * 0.22f);
    float a = h * 0.14f, l = h * 0.40f;   /* arm half-width, arm length from the centre */
    fill(cx - a, cy - l, 2 * a, 2 * l, 0xFFE4DCC8u, 256, 0);
    fill(cx - l, cy - a, 2 * l, 2 * a, 0xFFE4DCC8u, 256, 0);
    fill(cx - a, cy + a, 2 * a, l - a, 0xFFFFC23Cu, 256, 0);
    for (int i = 0; i < (int)(h * 0.16f); i++) {   /* an arrow under it */
        float hw = h * 0.2f * (1.0f - i / (h * 0.16f));
        fill(cx - hw, cy + h * 0.5f + h * 0.04f + i, 2 * hw, 1, 0xFFFFC23Cu, 256, 0);
    }
}


/* the map pen (assist.c): a cursor where the pen is, a line being placed, and what
 * the buttons do, in the column beside the map */
static void ring(float cx, float cy, float r, float t, u32 c, int a) {
    for (int k = 0; k < 48; k++) {
        float a0 = k * 6.2831853f / 48;
        fill(cx + cosf(a0) * r - t / 2, cy + sinf(a0) * r - t / 2, t, t, c, a, 0);
    }
}
static void legend_button(float x, float y, float h, int which) {
    /* which: 0 action, 1 slash, 2 spin, 3 roll */
    int sch = dialogue_scheme();
    if (sch == DLG_KBM) {
        const char *k[] = {keybind_name(KB_ACTION), keybind_name(KB_SLASH), keybind_name(KB_SPIN), keybind_name(KB_ROLL)};
        float px = h * 0.5f / 16.0f * 1.6f, w = text_width(k[which], px) + h * 0.7f;
        if (w < h) w = h;
        fill(x, y + h * 0.08f, w, h, 0xFF15130Fu, 200, h * 0.22f);
        fill(x, y, w, h * 0.92f, 0xFFEDE6D2u, 256, h * 0.22f);
        draw_text(x + (w - text_width(k[which], px)) * 0.5f, y + (h * 0.92f - 16 * px) * 0.5f + px, px, k[which], 0xFF2A241Au, 256);
        return;
    }
    static const int act[4] = {PB_ACTION, PB_SLASH, PB_SPIN, PB_ROLL};
    pad_cap(x, y, h, act[which], 256, 1);
}
static float legend_button_w(float h, int which) {
    static const int act[4] = {PB_ACTION, PB_SLASH, PB_SPIN, PB_ROLL};
    if (dialogue_scheme() != DLG_KBM) return pad_cap(0, 0, h, act[which], 0, 0);
    const char *k[] = {keybind_name(KB_ACTION), keybind_name(KB_SLASH), keybind_name(KB_SPIN), keybind_name(KB_ROLL)};
    float w = text_width(k[which], h * 0.5f / 16.0f * 1.6f) + h * 0.7f;
    return w < h ? h : w;
}
/* the pen's legend: a dark panel of button + what it does, its foot near the bottom edge
 * (the map's right-hand column) or the top (the drawing panels) */
static void pen_legend(float bx, float pw, const int *keys, const char *const *lab, int rows, int top) {
    float h = g_ch * 0.05f, gap = h * 0.35f, px = h * 0.6f / 16.0f;
    float ph = rows * h + (rows + 1) * gap, by = top ? g_ch * 0.04f : g_ch - ph - g_ch * 0.04f;
    fill(bx, by, pw, ph, 0xFF1B1D24u, 225, h * 0.4f);
    for (int i = 0; i < rows; i++) {
        float ry = by + gap + i * (h + gap);
        legend_button(bx + gap, ry, h, keys[i]);
        draw_text(bx + gap * 2 + legend_button_w(h, keys[i]), ry + (h - 14 * px) * 0.5f - px, px, lab[i], 0xFFF6F1E4u, 256);
    }
}
static float pen_legend_w(const int *keys, const char *const *lab, int rows) {
    float h = g_ch * 0.05f, gap = h * 0.35f, px = h * 0.6f / 16.0f, w = 0;
    for (int i = 0; i < rows; i++) { float r = gap * 3 + legend_button_w(h, keys[i]) + text_width(lab[i], px); if (r > w) w = r; }
    return w;
}
/* the pen cursor (the map's and the drawing panels' alike): a ring, red while drawing, and
 * the straight line's dotted preview from where it starts */
static void pen_cursor(const Placed *p, float x, float y, int drawing, int line, float lx, float ly) {
    float s = p->s, ox = p->wide ? g_screen_wide_ext : 0, X = p->x + (x + ox) * s, Y = p->y + y * s;
    if (line) {   /* dotted preview */
        float LX = p->x + (lx + ox) * s, LY = p->y + ly * s, dx = X - LX, dy = Y - LY, d = sqrtf(dx * dx + dy * dy);
        int n = (int)(d / (s * 4));
        for (int i = 0; i <= n; i++) { float t = n ? (float)i / n : 0; fill(LX + dx * t - s * 0.7f, LY + dy * t - s * 0.7f, s * 1.4f, s * 1.4f, 0xFF201810u, 200, 0); }
        ring(LX, LY, s * 2.5f, s * 1.0f, 0xFF201810u, 220);
    }
    ring(X, Y, s * 6.0f, s * 2.2f, 0xFF201810u, 170);
    ring(X, Y, s * 6.0f, s * 1.0f, drawing ? 0xFFE84A3Au : 0xFFFFF4D6u, 255);
    fill(X - s * 0.8f, Y - s * 0.8f, s * 1.6f, s * 1.6f, drawing ? 0xFFE84A3Au : 0xFF201810u, 255, 0);
}
static void draw_pen(void) {
    float x, y, lx, ly; int drawing, line;
    int kind = g_touch_ok ? assist_pen(&x, &y, &drawing, &line, &lx, &ly) : 0;
    if (kind == 2 && !strcmp(g_ctx_name, "mark")) {   /* marking a picture: a ring with a flame-coloured heart */
        const Placed *p = &g_touch_place;
        float s = p->s, X = p->x + x * s, Y = p->y + y * s;
        float pulse = 1.0f + 0.08f * sinf((float)g_frames * 0.15f);
        ring(X, Y, s * 7.0f * pulse, s * 2.0f, 0xFF201810u, 170);
        ring(X, Y, s * 7.0f * pulse, s * 0.9f, 0xFFFFF4D6u, 255);
        fill(X - s * 1.2f, Y - s * 1.2f, s * 2.4f, s * 2.4f, 0xFF201810u, 200, s * 1.2f);
        fill(X - s * 0.7f, Y - s * 0.7f, s * 1.4f, s * 1.4f, drawing ? 0xFFFFE070u : 0xFFE84A3Au, 255, s * 0.7f);
        return;
    }
    if (kind != 1 || strcmp(g_ctx_name, "map")) return;
    const Placed *p = &g_touch_place;
    float s = p->s;
    { Placed q = *p; q.wide = 0; pen_cursor(&q, x, y, drawing, line, lx, ly); }   /* (the map is drawn without the widescreen shift) */
    /* the legend, bottom of the right-hand column */
    static const char *txt[] = {"Draw / press", "Pen / eraser", "Straight line", "Back"};
    float colx = 256 * s, colw = g_cw - colx;
    if (colw < g_ch * 0.3f) return;
    const int keys[4] = {0, 1, 2, 3};
    const char *lab[4] = {txt[0], txt[1], line ? "Draw the line" : txt[2], line ? "Cancel line" : txt[3]};
    float pw = colw - g_ch * 0.08f;
    pen_legend(colx + (colw - pw) * 0.5f, pw, keys, lab, 4, 0);
}

/* aiming an item: a reticle on the ground (or a small ring on the path's head) */
static void draw_aim(void) {
    float x, y; int path;
    if (!g_touch_ok || !assist_aim(&x, &y, &path)) return;
    const Placed *p = &g_touch_place;
    float s = p->s, X = p->x + (x + (p->wide ? g_screen_wide_ext : 0)) * s, Y = p->y + y * s;
    if (path) { ring(X, Y, s * 4.0f, s * 1.6f, 0xFF201810u, 170); ring(X, Y, s * 4.0f, s * 0.8f, 0xFFFFF4D6u, 255); return; }
    float r = s * 7.0f;
    extern int g_range, g_range_warn;
    u32 col = g_range && g_range_warn ? 0xFFE84A3Au : 0xFFFFE070u;   /* (the shooting range: a girl in the way) */
    { int assist_st_aim_locked(void); if (!g_game_ph && assist_st_aim_locked()) col = 0xFFFF8A3Au; }   /* (Spirit Tracks' train crosshair on a creature) */
    ring(X, Y, r, s * 2.4f, 0xFF201810u, 150);
    ring(X, Y, r, s * 1.1f, col, 255);
    for (int k = 0; k < 4; k++) {   /* four ticks pointing in */
        float dx = k == 0 ? 1.f : k == 1 ? -1.f : 0.f, dy = k == 2 ? 1.f : k == 3 ? -1.f : 0.f;
        float ax = X + dx * r * 0.45f, ay = Y + dy * r * 0.45f, w = dx ? r * 0.35f : s * 1.1f, h = dy ? r * 0.35f : s * 1.1f;
        fill(ax - (dx > 0 ? 0 : dx < 0 ? w : w * 0.5f), ay - (dy > 0 ? 0 : dy < 0 ? h : h * 0.5f), w, h, col, 255, 0);
    }
    fill(X - s * 0.9f, Y - s * 0.9f, s * 1.8f, s * 1.8f, col, 255, 0);
}

/* "[A] Speak" above the target, pointing down at it */
static void draw_rail_marks(void);
static void draw_prompt(void) {
    static const char *last; static int age;
    float ax, ay; const char *verb;
    if (!g_touch_ok || g_peek || !assist_prompt(&ax, &ay, &verb)) { last = NULL; age = 0; return; }
    if (verb != last) { last = verb; age = 0; }
    if (age < 8) age++;
    int alpha = 256 * age / 8;
    const Placed *p = &g_touch_place;
    float X = p->x + (ax + (p->wide ? g_screen_wide_ext : 0)) * p->s, Y = p->y + ay * p->s;
    float h = g_ch * 0.052f, px = h * 0.62f / 16.0f, pad = h * 0.28f, bh = h * 0.78f;
    /* "Throw|Place": a second choice on the roll button ("[A] Throw  [B] Place") */
    char v1[32], v2[32] = ""; { const char *bar = strchr(verb, '|'); size_t n = bar ? (size_t)(bar - verb) : strlen(verb);
        if (n > 31) n = 31; memcpy(v1, verb, n); v1[n] = 0; if (bar) { snprintf(v2, sizeof v2, "%s", bar + 1); } }
    float tw = text_width(v1, px), bw = button_width(bh);
    float bw2 = v2[0] ? button_width2(bh, 1) : 0, tw2 = v2[0] ? text_width(v2, px) : 0;
    float w = pad + bw + pad * 1.1f + tw + pad * 1.3f, tip = h * 0.22f;
    if (v2[0]) w += pad * 0.8f + bw2 + pad * 1.1f + tw2;
    float x = X - w * 0.5f, y = Y - h - tip - h * 0.1f;
    if (x < g_ch * 0.02f) x = g_ch * 0.02f; if (x + w > g_cw - g_ch * 0.02f) x = g_cw - g_ch * 0.02f - w;
    if (y < g_ch * 0.11f) y = g_ch * 0.11f;   /* below the hearts row */
    if (y + h > g_ch) y = g_ch - h;
    fill(x + g_ch * 0.004f, y + g_ch * 0.006f, w, h, 0xFF000000u, alpha / 4, h * 0.5f);   /* shadow */
    fill(x, y, w, h, 0xFF1B1D24u, alpha * 238 / 256, h * 0.5f);
    for (int i = 0; i < (int)tip; i++) {   /* the pointer under the pill */
        float hw = tip * (1.0f - (float)i / tip);
        float cx = fminf(fmaxf(X, x + h * 0.5f), x + w - h * 0.5f);
        fill(cx - hw, y + h + i, 2 * hw, 1, 0xFF1B1D24u, alpha * 238 / 256, 0);
    }
    draw_button(x + pad, y + (h - bh) * 0.5f, bh, alpha);
    draw_text(x + pad + bw + pad * 1.1f, y + (h - 14 * px) * 0.5f - px, px, v1, 0xFFF6F1E4u, alpha);
    if (v2[0]) {
        float x2 = x + pad + bw + pad * 1.1f + tw + pad * 0.8f;
        draw_button2(x2 + pad * 0.5f, y + (h - bh) * 0.5f, bh, alpha, 1);
        draw_text(x2 + pad * 0.5f + bw2 + pad * 1.1f, y + (h - 14 * px) * 0.5f - px, px, v2, 0xFFF6F1E4u, alpha);
    }
}

/* ------------------------------------------------------------- compose */
static const u32 *touch_picture(int e, int *w) {
    if (g_screen_wide_ext > 0) { *w = g_screen_wide_w; return g_screen_wide[e]; }
    *w = 256; return g_screen[e];
}

double host_seconds(void);
/* PH_COMPPROF=1: where the composition's time goes */
static double g_cp[8]; static const char *g_cpn[8] = {"clear", "main", "hdpic", "minimap", "fieldhud", "rest", "", ""};
static int cp_on(void) { static int on = -1; if (on < 0) on = getenv("PH_COMPPROF") != NULL; return on; }
/* The main picture as a layer of its own: when the presentation can (g_split_ok),
 * it scales it on the graphics card under the canvas, which then holds only what
 * the port draws over it (premultiplied). Whoever needs the whole picture
 * (screenshots, thumbnails, the lid, the harness) gets it from flat(). */
int g_split_ok;
static struct { const u32 *px; int w, h; float x, y, dw, dh; int on, gl, soft; } g_mainl;   /* soft: always scaled smoothly (a blurred backdrop) */   /* gl: the picture is on the card (glshow_hd_*) */
static u32 *g_flat; static size_t g_flatn;
static void main_layer(const u32 *px, int w, int h, float x, float y, float dw, float dh) {
    if (g_split_ok && !g_mainl.on) { g_mainl.px = px; g_mainl.w = w; g_mainl.h = h; g_mainl.x = x; g_mainl.y = y; g_mainl.dw = dw; g_mainl.dh = dh; g_mainl.on = 1; g_mainl.gl = 0; g_mainl.soft = 0; }
    else blit(px, w, h, 0, 0, w, h, x, y, dw, dh, 256, 0, 0, 0);
}
static int g_mainl_soft_ok(const u32 *px) { if (g_mainl.on && g_mainl.px == px) { g_mainl.soft = 1; return 1; } return 0; }
/* the canvas over the main layer, in g_flat (or the canvas itself when there is none) */
static const u32 *flat(void) {
    if (!g_mainl.on) return g_canvas;
    if (g_mainl.gl) {   /* fetched from the card for this (screenshots, thumbnails, the lid) */
        int w, h; const u32 *px = glshow_hd_pixels(&w, &h);
        if (!px) return g_canvas;
        g_mainl.px = px; g_mainl.w = w; g_mainl.h = h;
    }
    size_t n = (size_t)g_cw * g_ch;
    if (n > g_flatn) { free(g_flat); g_flat = malloc(n * 4); g_flatn = g_flat ? n : 0; if (!g_flat) return g_canvas; }
    u32 *sc = g_canvas; g_canvas = g_flat;
    int trk = g_dtrack; g_dtrack = 0;
    for (size_t i = 0; i < n; i++) g_flat[i] = 0xFF000000u;
    blit(g_mainl.px, g_mainl.w, g_mainl.h, 0, 0, g_mainl.w, g_mainl.h, g_mainl.x, g_mainl.y, g_mainl.dw, g_mainl.dh, 256, 0, 0, 0);
    g_canvas = sc; g_dtrack = trk;
    for (size_t i = 0; i < n; i++) {
        u32 o = g_canvas[i], a = o >> 24;
        if (a == 255) g_flat[i] = o;
        else if (a) { u32 k = 256 - (a + (a >> 7)), f = g_flat[i];
            g_flat[i] = 0xFF000000u | ((((f & 0xFF00FF) * k) >> 8 & 0xFF00FF) + (o & 0xFF00FF)) | ((((f & 0xFF00) * k) >> 8 & 0xFF00) + (o & 0xFF00)); }
    }
    return g_flat;
}
/* draw the main layer into the canvas (before something that rewrites the whole canvas) */
static void merge_main(void) {
    if (!g_mainl.on) return;
    const u32 *f = flat();
    if (f != g_canvas) memcpy(g_canvas, f, (size_t)g_cw * g_ch * 4);
    touched_all();
    g_mainl.on = 0;
}
int single_main_layer(const u32 **px, int *w, int *h, float *x, float *y, float *dw, float *dh) {
    if (!g_mainl.on) return 0;
    *px = g_mainl.px; *w = g_mainl.w; *h = g_mainl.h; *x = g_mainl.x; *y = g_mainl.y; *dw = g_mainl.dw; *dh = g_mainl.dh;
    return g_mainl.gl ? 2 : g_mainl.soft ? 3 : 1;   /* 2: on the card (glshow_hd_draw); 3: in memory, always scaled smoothly */
}
/* EDGES FOR EFFECTS MADE FOR 4:3: some cutscenes put a model in front of the camera
 * that covers the DS's view and a little more (the flashback's swirl, ...); widened,
 * the world behind it shows in strips down the sides. In a letterboxed scene, a sharp
 * break at one column on most rows of a side (a continuing scene has none there) is
 * that model's edge: the strip beyond it gets the model's own edge colours, softened,
 * until the break is gone. */
static inline u32 px_avg(const u32 *img, int w, int y, int x0, int x1) {
    int r = 0, g = 0, b = 0, n = 0;
    for (int x = x0; x < x1; x++) { if (x < 0 || x >= w) continue; u32 c = img[y * w + x]; r += (c >> 16) & 255; g += (c >> 8) & 255; b += c & 255; n++; }
    if (!n) return 0;
    return (u32)(r / n) << 16 | (u32)(g / n) << 8 | (u32)(b / n);
}
static inline int px_dist(u32 a, u32 b) { return abs((int)((a >> 16) & 255) - (int)((b >> 16) & 255)) + abs((int)((a >> 8) & 255) - (int)((b >> 8) & 255)) + abs((int)(a & 255) - (int)(b & 255)); }
static inline int px_lum(u32 a) { return (int)((a >> 16) & 255) + (int)((a >> 8) & 255) + (int)(a & 255); }
static const u32 *touch_picture(int e, int *w);
/* the column (outer edge of the model) on one side, or -1: dir +1 scans the left side
 * from its outer edge inward, -1 the right side */
static int edge_break(const u32 *img, int w, int ext, int side, int y0, int y1) {
    int best = -1, bestn = 0, rows = 0;
    for (int y = y0; y < y1; y += 2) if (px_lum(img[y * w + (side ? w - 1 : 0)]) + px_lum(img[y * w + w / 2]) > 30) rows++;
    if (rows < 16) return -1;
    for (int k = 2; k < ext + 6 && k < w / 2 - 4; k++) {
        int c = side ? w - k : k, n = 0;
        for (int y = y0; y < y1; y += 2) {
            u32 o = side ? px_avg(img, w, y, c, c + 2) : px_avg(img, w, y, c - 2, c);
            u32 i = side ? px_avg(img, w, y, c - 3, c - 1) : px_avg(img, w, y, c + 1, c + 3);
            if (px_dist(o, i) > 100) n++;
        }
        if (n > bestn) { bestn = n; best = k; }
    }
    return bestn * 10 >= rows * 7 ? best : -1;
}
static int g_mini_aside;   /* this frame: the corner map is stepping aside for the player (aiming, answers); its buttons go too */
static int g_iris;   /* this frame: a closing / opening iris is on (the corner map steps aside) */
/* the iris's hole (a circle, in picture pixels) from the rows where both its edges lie
 * inside the DS screen: the chord on row y is c, so c² + y² = 2·y·cy + (r² − cy²),
 * a line fitted over those rows (rows where the scene itself is dark at the edge give a
 * shorter chord and are dropped) */
static int iris_fit(const u32 *img, int w, int ext, float *cx, float *cy, float *r) {
    float ys[192], cs[192], ms[192]; int n = 0;
    for (int y = 0; y < 192; y++) {
        const u32 *row = img + (size_t)y * w;
        int xl = -1, xr = -1;
        for (int x = ext; x < ext + 255; x++) if (px_lum(row[x]) > 45 && px_lum(row[x + 1]) > 45) { xl = x; break; }
        if (xl < 0) continue;
        for (int x = ext + 255; x > ext; x--) if (px_lum(row[x]) > 45 && px_lum(row[x - 1]) > 45) { xr = x; break; }
        if (xl <= ext + 1 || xr >= ext + 254 || xr - xl < 6) continue;
        ys[n] = (float)y + 0.5f; cs[n] = (xr - xl + 1) * 0.5f; ms[n] = (xl + xr + 1) * 0.5f; n++;
    }
    if (n < 6) return 0;
    float srt[192]; memcpy(srt, ms, sizeof(float) * n);
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && srt[j - 1] > srt[j]; j--) { float t = srt[j]; srt[j] = srt[j - 1]; srt[j - 1] = t; }
    float mx = srt[n / 2];
    int keep[192];
    for (int i = 0; i < n; i++) keep[i] = fabsf(ms[i] - mx) < 4;
    float fcy = 0, fK = 0; int ok = 0;
    for (int pass = 0; pass < 3; pass++) {
        double sy = 0, syy = 0, sv = 0, syv = 0; int m = 0; float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < n; i++) if (keep[i]) {
            double v = (double)cs[i] * cs[i] + (double)ys[i] * ys[i];
            sy += ys[i]; syy += (double)ys[i] * ys[i]; sv += v; syv += ys[i] * v; m++;
            if (ys[i] < lo) lo = ys[i]; if (ys[i] > hi) hi = ys[i];
        }
        if (m < 6 || hi - lo < 10) return ok;
        double det = m * syy - sy * sy;
        if (fabs(det) < 1e-6) return ok;
        double a = (m * syv - sy * sv) / det, b = (sv - a * sy) / m;   /* v = a·y + b */
        fcy = (float)(a * 0.5); fK = (float)b; ok = fK + fcy * fcy > 4;
        if (!ok) return 0;
        float rr = sqrtf(fK + fcy * fcy);
        for (int i = 0; i < n; i++) if (keep[i]) {
            float q = rr * rr - (ys[i] - fcy) * (ys[i] - fcy), pc = q > 0 ? sqrtf(q) : 0;
            if (pc - cs[i] > 3) keep[i] = 0;
        }
    }
    *cx = mx; *cy = fcy; *r = sqrtf(fK + fcy * fcy);
    return ok;
}
/* the hole's circle from the whole wide picture: on each row, from each side inward, where a run of the model's
 * black (3+ pixels) gives way to the lit scene; x^2 + y^2 + D x + E y + F = 0 by least squares, points far from
 * the circle dropped (the scene's own dark parts), twice */
static int iris_fit_wide(const u32 *img, int w, int ext, float *cx, float *cy, float *r, float min_band) {
    static float px[384], py[384]; static u8 keep[384]; int n = 0;
    for (int y = 0; y < 192; y++) {
        const u32 *row = img + (size_t)y * w;
        for (int side = 0; side < 2; side++) {
            int run = 0, hit = -1;
            for (int k = 0; k < w - 2; k++) {
                int x = side ? w - 1 - k : k, x2 = side ? x - 1 : x + 1;
                int lum = px_lum(row[x]);
                if (lum < 24) { run++; continue; }
                if (run >= 3 && lum > 45 && px_lum(row[x2]) > 45) { hit = x; break; }
                run = 0;
            }
            if (hit < 0) continue;
            px[n] = (float)hit + (side ? 1.0f : 0.0f); py[n] = (float)y + 0.5f; keep[n] = 1; n++;
        }
    }
    if (n < 24) return 0;
    double X0 = 0, Y0 = 0, rr = 0;
    for (int pass = 0; pass < 3; pass++) {
        double S[3][3] = {{0}}, T[3] = {0}; int m = 0; float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < n; i++) if (keep[i]) {
            double v[3] = {px[i], py[i], 1}, b = -((double)px[i] * px[i] + (double)py[i] * py[i]);
            for (int a = 0; a < 3; a++) { for (int c = 0; c < 3; c++) S[a][c] += v[a] * v[c]; T[a] += v[a] * b; }
            m++;
            if (py[i] < lo) lo = py[i];
            if (py[i] > hi) hi = py[i];
        }
        if (m < 24 || hi - lo < 48) return 0;
        double det = S[0][0] * (S[1][1] * S[2][2] - S[1][2] * S[2][1]) - S[0][1] * (S[1][0] * S[2][2] - S[1][2] * S[2][0])
                   + S[0][2] * (S[1][0] * S[2][1] - S[1][1] * S[2][0]);
        if (fabs(det) < 1e-6) return 0;
        double sol[3];
        for (int c = 0; c < 3; c++) {
            double M[3][3]; memcpy(M, S, sizeof M);
            for (int a = 0; a < 3; a++) M[a][c] = T[a];
            sol[c] = (M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0])
                    + M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0])) / det;
        }
        X0 = -sol[0] * 0.5; Y0 = -sol[1] * 0.5;
        double r2 = X0 * X0 + Y0 * Y0 - sol[2];
        if (r2 <= 900) return 0;
        rr = sqrt(r2);
        if (pass < 2) for (int i = 0; i < n; i++) if (keep[i]) {
            double d = sqrt((px[i] - X0) * (px[i] - X0) + (py[i] - Y0) * (py[i] - Y0)) - rr;
            if (fabs(d) > 3) keep[i] = 0;
        }
    }
    int m = 0; double err = 0; float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < n; i++) if (keep[i]) {
        double d = sqrt((px[i] - X0) * (px[i] - X0) + (py[i] - Y0) * (py[i] - Y0)) - rr; err += d * d; m++;
        if (py[i] < lo) lo = py[i];
        if (py[i] > hi) hi = py[i];
    }
    /* (a third of the edges or more on one circle over most of the rows: a dungeon's own black (the void past a
     * room's floor) gives the other edges) */
    if (m < 40 || m * 3 < n || hi - lo < 96 || err / m > 2.0) return 0;
    if (X0 < ext + 32 || X0 > ext + 224 || Y0 < 16 || Y0 > 176 || rr > 400) return 0;
    /* a hole in the model's black: just outside the circle (3 px) the picture is mostly black all round (early on
     * the circle runs past the model's own edge); inside (6 px) mostly lit. Dark scenery (a house's void round its
     * floor, the Temple of Courage, the Temple of the Ocean King) gave circles without this. */
    int band = 0, bblack = 0, in = 0, ilit = 0;
    for (int a = 0; a < 120; a++) {
        double ca = cos(a * (6.283185307 / 120)), sa = sin(a * (6.283185307 / 120));
        for (int k = 0; k < 2; k++) {
            double rad = k == 0 ? rr - 6 : rr + 3;
            int x = (int)(X0 + rad * ca), y = (int)(Y0 + rad * sa);
            if (x < 0 || x >= w || y < 0 || y >= 192) continue;
            int lum = px_lum(img[(size_t)y * w + x]);
            if (k == 0) { in++; ilit += lum > 45; } else { band++; bblack += lum < 24; }
        }
    }
    if (band < 24 || bblack < band * min_band || in < 12 || ilit * 2 < in) return 0;   /* (60% to follow one; the first frames run past the model's own edge) */
    *cx = (float)X0; *cy = (float)Y0; *r = (float)rr;
    return 1;
}
static int g_iris_grow;   /* the iris's hole grew at its last fit (opening) */
static u64 g_iris_trial, g_iris_rest;   /* an early start on trial (since), the early rule resting (since) */
static float g_iris_trial_r;
static void edge_cover(void) {
    g_iris = 0;
    int w; const u32 *img = touch_picture(0, &w);
    int ext = (w - 256) / 2;
    static int on, run_on, run_off;
    u32 dc; memcpy(&dc, &g_io9[0], 4);
    u16 wv; memcpy(&wv, &g_io9[0x44], 2);
    int y0 = wv >> 8, y1 = wv & 0xFF;
    int cine = (dc & 0x2000) && y0 > 8 && y1 > y0 + 40 && y1 <= 192;
    if (ext < 6 || !img || getenv("PH_NOEDGECOVER")) { on = run_on = 0; return; }
    if (!cine) { y0 = 0; y1 = 192; }
    int kl = edge_break(img, w, ext, 0, y0 + 2, y1 - 2), kr = edge_break(img, w, ext, 1, y0 + 2, y1 - 2);
    /* letterboxed: a break on either side; otherwise (a house's closing iris is a black
     * model with a round hole, as big as the DS screen) a break right at the DS
     * screen's edge on both sides */
    /* (on both sides, mirrored: the model sits square in front of the camera; a break
     * on one side only is the scene's own, a wall's edge or a pillar, and covering the
     * sides for it made letterboxed scenes flick to 4:3 now and then) */
    int brk = cine ? (kl >= 0 && kr >= 0 && abs(kl - kr) <= 4) : 0;
    static int lastk;
    if (brk) lastk = kl > kr ? kl : kr;
    if (!cine) {   /* black just inside the DS screen's edges, a lit picture just outside */
        /* (where a side shows something, the DS screen's edge next to it is black) */
        int lit[2] = {0, 0}, hit[2] = {0, 0};
        for (int y = 0; y < 192; y += 2) {
            u32 li = px_avg(img, w, y, ext + 1, ext + 5), lo = px_avg(img, w, y, ext - 5, ext - 1);
            u32 ri = px_avg(img, w, y, ext + 251, ext + 255), ro = px_avg(img, w, y, ext + 257, ext + 261);
            if (px_lum(lo) > 90) { lit[0]++; hit[0] += px_lum(li) < 24; }
            if (px_lum(ro) > 90) { lit[1]++; hit[1] += px_lum(ri) < 24; }
        }
        brk = lit[0] >= 20 && lit[1] >= 20 && hit[0] * 10 >= lit[0] * 8 && hit[1] * 10 >= lit[1] * 8;
        /* The iris's first frames, while its hole is still wider than the DS screen: the model's own edge shows as a
         * break in one column of a widened side (kl / kr) and its hole as a big circle over the whole wide picture
         * (`iris_fit_wide`, black only 40% round it yet: past the model's edge the scene shows). A circle alone isn't
         * enough (a house's dark void round its lit floor gives them), so this start is on trial: the hole must shrink
         * within 8 frames or the cover goes and this rule rests for 2 seconds. */
        if (!brk && (kl >= 0 || kr >= 0) && g_frames - g_iris_rest > 120) {
            float fx, fy, fr;
            if (iris_fit_wide(img, w, ext, &fx, &fy, &fr, 0.4f) && fr > 90 && fabsf(fx - (ext + 128)) < 48 && fabsf(fy - 96) < 48) {
                brk = 1;
                if (!g_iris_trial) { g_iris_trial = g_frames; g_iris_trial_r = fr; }
            }
        }
    }
    if (brk) { run_on++; run_off = 0; } else { run_off++; run_on = 0; }
    { static int lg = -1, was; if (lg < 0) lg = getenv("PH_EDGELOG") != NULL;
      if (lg && brk != was) fprintf(stderr, "[edge] f%llu break %d (cine %d, %d %d)\n", (unsigned long long)g_frames, brk, cine, kl, kr); was = brk; }
    if (!on && run_on >= (cine ? 3 : 1)) on = 1;
    if (on && run_off >= (cine ? 20 : 12)) on = 0;
    if (!on) g_iris_trial = 0;
    g_iris = 0;
    if (!on) return;
    float s = (float)g_ch / 192.0f, dw = w * s, dx = (g_cw - dw) * 0.5f;
    float cw = dx + ext * s;
    if (!cine) {
        /* the iris: its hole is a circle, so it is carried on across the sides (black
         * outside the circle, the world inside it), not cut off at the DS screen's
         * edges as a 4:3 frame. The circle is measured on the rows where both of its
         * edges are inside the DS screen; while none are, the last one is kept. */
        static float icx, icy, ir; static int iok;
        float cx, cy, r;
        /* (the game moves the hole every other frame: the rate is taken from one change of its size to the next) */
        static float irate; static u64 ichg;
        if (iris_fit(img, w, ext, &cx, &cy, &r) || iris_fit_wide(img, w, ext, &cx, &cy, &r, 0.6f)) {
            if (iok <= 0 || g_frames - ichg > 8) { irate = 0; ichg = g_frames; }
            else if (fabsf(r - ir) > 0.5f) { irate = (r - ir) / (float)(g_frames - ichg); ichg = g_frames; }
            g_iris_grow = irate > 0.5f; icx = cx; icy = cy; ir = r; iok = 6;
            if (g_iris_trial && r < g_iris_trial_r - 6) g_iris_trial = 0;   /* (it shrinks: an iris) */
        } else if (iok > 0 && !(g_iris_grow && g_frames - ichg < 30)) iok--;   /* (an opening one is carried until it passes the corners) */
        if (g_iris_trial && g_frames - g_iris_trial > 8) {   /* (an early start whose circle didn't shrink: not an iris) */
            g_iris_trial = 0; g_iris_rest = g_frames; on = 0; iok = 0; g_iris = 0; return;
        }
        float ir_now = ir + (g_iris_grow ? irate * (float)(g_frames - ichg) : 0);   /* (an opening hole runs on past the picture's corners) */
        { static int lg = -1; if (lg < 0) lg = getenv("PH_EDGELOG") != NULL;
          if (lg) fprintf(stderr, "[iris] f%llu brk %d iok %d c %.1f,%.1f r %.1f now %.1f rate %.2f grow %d\n", (unsigned long long)g_frames, brk, iok, icx, icy, ir, ir_now, irate, g_iris_grow); }
        if (iok > 0 && g_iris_grow) {
            float fx = icx > w * 0.5f ? icx : w - icx, fy = icy > 96 ? icy : 192 - icy;
            if (ir_now * ir_now > fx * fx + fy * fy) { on = 0; iok = 0; g_iris_grow = 0; return; }   /* the whole picture is in the hole */
        }
        g_iris = 1;
        if (iok > 0) {
            float band = s * 0.5f;   /* half a DS row */
            for (float Y = 0; Y < g_ch; Y += band) {
                float y = (Y + band * 0.5f) / s, q = ir_now * ir_now - (y - icy) * (y - icy);
                float l = 1e9f, rr = -1e9f;   /* the hole on this row, canvas x */
                if (q > 0) { float c = sqrtf(q); l = dx + (icx - c) * s; rr = dx + (icx + c) * s; }
                float sl = cw + s * 1.5f, sr = g_cw - cw - s * 1.5f;   /* the side strips: [0, sl) and [sr, g_cw) (and the model's soft edge) */
                if (l >= sl || rr <= 0 || q <= 0) fill(0, Y, sl, band, 0xFF000000u, 256, 0);
                else { if (l > 0) fill(0, Y, l, band, 0xFF000000u, 256, 0); if (rr < sl) fill(rr, Y, sl - rr, band, 0xFF000000u, 256, 0); }
                if (rr <= sr || l >= g_cw || q <= 0) fill(sr, Y, g_cw - sr, band, 0xFF000000u, 256, 0);
                else { if (l > sr) fill(sr, Y, l - sr, band, 0xFF000000u, 256, 0); if (rr < g_cw) fill(rr, Y, g_cw - rr, band, 0xFF000000u, 256, 0); }
            }
            return;
        }
    }
    if (cine && lastk <= ext / 2) {
        /* a model that already fills nearly the whole wide picture (the flashback's
         * swirl ends ~3 px short of its edges): only that last strip is filled, with the
         * model's own colour on each row, not the sides closed to a 4:3 frame */
        int k = lastk + 2;
        for (int y = 0; y < 192; y++) {
            u32 cl = px_avg(img, w, y, k, k + 2) | 0xFF000000u, cr = px_avg(img, w, y, w - k - 2, w - k) | 0xFF000000u;
            fill(0, y * s, dx + k * s, s + 0.5f, cl, 256, 0);
            fill(g_cw - dx - k * s, y * s, dx + k * s, s + 0.5f, cr, 256, 0);
        }
        return;
    }
    /* the scene as the DS frames it: the letterbox's black closes the sides too */
    fill(0, 0, cw, (float)g_ch, 0xFF000000u, 256, 0);
    fill(g_cw - cw, 0, cw, (float)g_ch, 0xFF000000u, 256, 0);
}
/* Spirit Tracks' menu bar (UI 6) at the bottom of the touch screen: on the DS its wooden frame runs from edge to
 * edge of the screen (its bottom corners rounded at the screen's edges), and the Menu tab sits at the right
 * edge. In a wide picture the frame stopped at the DS screen's edges, its top outline cut off, the field showing
 * beside it, and the tab (kept at the window's right edge) hung past the frame's end. As a single-screen game
 * would draw it: the frame runs on to the window's edges. Each row's outer run (the frame's wood, its outline,
 * the rounded corner) is found at the DS screen's edge; the corner pieces go to the window's edges, as the DS
 * has them at its screen's edges, and between them each row carries on in its wood, so the bar is one dock
 * across the bottom and the tab stands on its right end. */
static int g_bar_linger;   /* (the next frames want engine A's 2D layers alone) */
static int bar_wood(u32 c) {   /* the frame's wood, its highlight and its outline */
    int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;   /* (0xAARRGGBB) */
    if (!(c >> 24)) return 0;
    if (r < 40 && g < 40 && b < 40) return 2;   /* outline */
    return r >= 90 && r <= 200 && g < r - 30 && g >= 30 && b < g + 10 && b < 70;
}
static void st_bar_sides(void) {
    int linger = g_bar_linger;
    if (g_game_ph || !g_touch_ok || !g_touch_place.wide || g_screen_wide_ext <= 0) { g_bar_linger = 0; return; }
    int gs_ui_mode(void);
    if (gs_ui_mode() == 6) linger = 24; else if (linger > 0) linger--;   /* (and while it slides away) */
    g_bar_linger = linger;
    if (!linger || job_width(g_job_a2d) != 256) return;
    const u32 *a = g_job_a2d;
    int y0 = 192;
    while (y0 > 100 && bar_wood(a[(y0 - 1) * 256]) && bar_wood(a[(y0 - 1) * 256 + 255])) y0--;
    /* (while the bar slides in or out the layers rendered for this frame can be a frame behind the picture:
     * it is carried on once it stands still) */
    static int last_y0 = -1; int moving = y0 != last_y0; last_y0 = y0;
    if (192 - y0 < 8 || moving) return;
    const Placed *p = &g_touch_place;
    float s = p->s, L = p->x + g_screen_wide_ext * s, Rx = p->x + (g_screen_wide_ext + 256) * s;
    if (L <= 0.5f && Rx >= g_cw - 0.5f) return;
    for (int y = y0; y < 192; y++) {
        const u32 *row = a + y * 256;
        float Y = p->y + y * s, H = s + 0.5f;
        for (int side = 0; side < 2; side++) {
            /* the outer run: wood or outline from the DS screen's edge inward */
            int n = 0; while (n < 8 && bar_wood(row[side ? 255 - n : n])) n++;
            /* this row's wood: the commonest wood colour of the run (the outline where there is none) */
            u32 c[8]; int cnt[8], nc = 0, best = -1;
            for (int k = 0; k < n; k++) {
                u32 v = row[side ? 255 - k : k];
                if (bar_wood(v) != 1) continue;
                int f = 0; while (f < nc && c[f] != v) f++;
                if (f == nc) { c[nc] = v; cnt[nc++] = 0; }
                cnt[f]++;
            }
            for (int f = 0; f < nc; f++) if (best < 0 || cnt[f] > cnt[best]) best = f;
            static u32 last_wood[2] = {0xFF733118u, 0xFF733118u};
            u32 wood = best >= 0 ? c[best] : 0xFF000000u;
            if (best < 0 && bar_wood(row[128]) != 2) wood = last_wood[side];   /* (black only where the outline runs across) */
            if (best >= 0) last_wood[side] = wood;
            /* the window's edge to the run's inner end: the corner piece at the edge, wood after */
            float x0 = side ? Rx - n * s : 0, x1 = side ? (float)g_cw : L + n * s;
            fill(x0, Y, x1 - x0, H, wood | 0xFF000000u, 256, 0);
            for (int k = 0; k < n && y >= 184; k++) {   /* (the rounded bottom corners: their outline) */
                u32 v = row[side ? 255 - k : k];
                if (v == wood || bar_wood(v) != 2) continue;
                float X = side ? g_cw - (k + 1) * s : k * s;
                fill(X, Y, s + 0.5f, H, v | 0xFF000000u, 256, 0);
            }
        }
    }
}
static void place_main_rect(int e, float cx, float top, float height);
static void place_main(int e) { place_main_rect(e, g_cw * 0.5f, 0, (float)g_ch); }
/* the touch screen's picture (3D at high resolution when there is one) at a given height,
 * centred on cx, its top at top */
static void place_main_rect(int e, float cx, float top, float height) {
    double t0 = cp_on() ? host_seconds() : 0;
    int w; const u32 *img = touch_picture(e, &w);
    float s = height / 192.0f;
    float dw = w * s, dx = cx - dw * 0.5f;
    const u32 *gpu2d_hd_picture(int *w, int *h, int *scale);
    int hw, hh, hs;
    int gpu2d_hd_gl(int *w, int *h, int *scale);
    if (e == 0 && g_split_ok && !g_mainl.on && gpu2d_hd_gl(&hw, &hh, &hs) && hw == w * hs) {
        /* the high-resolution picture never leaves the graphics card */
        g_mainl.px = NULL; g_mainl.w = hw; g_mainl.h = hh; g_mainl.x = dx; g_mainl.y = top; g_mainl.dw = dw; g_mainl.dh = height; g_mainl.on = 1; g_mainl.gl = 1; g_mainl.soft = 0;
        g_touch_place = (Placed){dx, top, s, w, 192, e, g_screen_wide_ext > 0};
        g_touch_ok = 1;
        return;
    }
    double th = host_seconds();
    const u32 *hd = e == 0 ? gpu2d_hd_picture(&hw, &hh, &hs) : NULL;
    perf_add(PF_HDPIC, host_seconds() - th);
    double t1 = cp_on() ? host_seconds() : 0; g_cp[2] += t1 - t0;
    if (hd && hw == w * hs) main_layer(hd, hw, hh, dx, top, dw, height);   /* the 3D at high resolution */
    else main_layer(img, w, 192, dx, top, dw, height);
    g_touch_place = (Placed){dx, top, s, w, 192, e, g_screen_wide_ext > 0};
    g_touch_ok = 1;
    if (cp_on()) g_cp[1] += host_seconds() - t1;
}

/* the map without its parchment margin and labels */
static int course_is(const char *name);
/* the corner map's size (Settings > Display > Corner map size): its height as a share of the
 * picture's height. Normal (2) is the size it always had. */
int g_mini_size = 2;
static const float k_mini_h[5] = {0.22f, 0.28f, 0.34f, 0.42f, 0.50f};
static const char *const k_mini_names[5] = {"Smallest", "Small", "Normal", "Large", "Largest"};
static float mini_h(void) { int i = g_mini_size < 0 ? 0 : g_mini_size > 4 ? 4 : g_mini_size; return g_ch * k_mini_h[i]; }
const char *single_minimap_size_name(int i) { return k_mini_names[i < 0 ? 0 : i > 4 ? 4 : i]; }
/* the map as the corner map last showed it (the settings menu previews the size with it
 * when the picture behind the menu has no corner map: a cutscene, a menu bar) */
static u32 g_mini_copy[244 * 170]; static int g_mini_copy_ok, g_mini_drawn;
/* the corner map's top: under the item icon on land; at sea the top-right corner is
 * free and the ship's Stop / Go panel stands at the right edge below, so it goes up */
static float mini_top(void) { return g_ch * (course_is("sea") ? 0.035f : 0.185f); }
/* the corner map's left edge: the top-right corner, except in Spirit Tracks' train scenes,
 * where the gear lever and whistle cord own the right edge: there it sits on the left,
 * under the hearts */
static float mini_x(float w) {
    int assist_st_left_handed(void);
    float x = g_cw - w - g_ch * 0.025f;
    if (!g_game_ph && gs_is_train()) return assist_st_left_handed() ? x : g_ch * 0.025f;   /* (a left-handed save: the lever is on the left) */
    /* at sea the ship's Go / Stop panel stands at the right edge from 45% of the height down
     * (about 40 DS pixels wide): a corner map tall enough to reach it moves left of it */
    if (g_game_ph && course_is("sea") && mini_top() + mini_h() > g_ch * 0.44f) x -= g_ch * 0.21f;
    return x;
}
/* Spirit Tracks: a line that points at the top screen ("Look, my dear. The closest one is here...": the DS shows the
 * realm's map up there, an arrow and a blinking ring on the place). The single picture has no top screen, so while such a
 * line is up the top screen is shown in a frame of its own at the top right, live (the arrow and the ring move), and
 * stays while the top screen keeps that picture (the next lines are about it too), until it changes (back to the floor's
 * map) or play goes on. Playtest 2026-12-19. */
static void top_look(const u32 *top, int alpha, int cine) {
    int assist_st_top_look_msg(void);
    /* (what the top screen shows in ordinary play (outside the letterboxed talk: the floor's map) is remembered; such a
     * line opens the frame whenever the top screen shows something else, whether the game put it up before the line
     * (Anjean's "South of the Forest Temple ...": the map came with the line before) or just after it ("Look, my dear":
     * looked up a moment before); it closes when the top screen is back to the ordinary picture) */
    static int on, done; static float fade; static u8 base[32 * 24], snap[32 * 24]; static int have_base;
    u8 cur[32 * 24];
    for (int y = 0; y < 24; y++) for (int x = 0; x < 32; x++) {
        u32 c = top[(y * 8 + 4) * 256 + x * 8 + 4];
        cur[y * 32 + x] = (u8)((((c >> 16) & 255) * 2 + ((c >> 8) & 255) * 3 + (c & 255)) / 6);
    }
    int game_ui_mode(void);
    if (!cine) { memcpy(base, cur, sizeof base); have_base = 1; on = done = 0; }
    int db = 0, ds = 0;
    for (int i = 0; i < 32 * 24; i++) { db += abs((int)cur[i] - (int)base[i]); ds += abs((int)cur[i] - (int)snap[i]); }
    db /= 32 * 24; ds /= 32 * 24;
    int msg = cine && have_base && assist_st_top_look_msg() && game_ui_mode() == 1;
    if (!msg) done = 0;
    if (msg && !on && !done && db > 24) { on = 1; memcpy(snap, cur, sizeof snap); }
    else if (on && ds > 24) {
        if (db <= 24) { on = 0; done = msg; }   /* (the ordinary picture again) */
        else memcpy(snap, cur, sizeof snap);      /* (another special picture: shown too) */
    }
    if (on && game_ui_mode() != 1) on = 0;
    if (on && ds <= 24 && ds > 2) { for (int i = 0; i < 32 * 24; i++) snap[i] = (u8)((snap[i] * 7 + cur[i]) / 8); }   /* (the arrow and ring move: follow slowly) */
    if (getenv("PH_TOPLOOK")) on = 1;
    fade += ((on ? 1.0f : 0.0f) - fade) * 0.2f;
    if (fade < 0.02f) return;
    int a = (int)(alpha * fade);
    float h = g_ch * 0.50f, w = h * 256 / 192, m = g_ch * 0.03f;
    float x = g_cw - w - m * 2, y = g_ch * 0.07f;
    fill(x - m * 0.5f + 4, y - m * 0.5f + 6, w + m, h + m, 0xFF000000u, a * 90 / 256, m);
    static u32 held[256 * 192];   /* (while it fades out: the last picture it showed, not the ordinary one come back) */
    if (on) memcpy(held, top, sizeof held);
    framed(on ? top : held, 256, 192, 0, 0, 256, 192, x, y, w, h, a);
}
static void minimap(const u32 *img, int big, int alpha) {
    double t0 = cp_on() ? host_seconds() : 0;
    int cx = 6, cy = 6, cw = 244, ch = 170;
    float h = big ? g_ch * 0.80f : mini_h(), w = h * cw / ch;
    float x = big ? (g_cw - w) * 0.5f : mini_x(w);
    float y = big ? (g_ch - h) * 0.5f : mini_top();
    if (big) dim(110);
    int a = (big ? 256 : 235) * alpha / 256;
    if (!big) {
        g_mini_drawn = 1;
        for (int yy = 0; yy < ch; yy++) memcpy(&g_mini_copy[yy * cw], &img[(cy + yy) * 256 + cx], (size_t)cw * 4);
        g_mini_copy_ok = 1;
    }
    /* The corner map is the same picture for many frames (it changes when Link's mark
     * moves a map pixel): when it is drawn on the empty overlay, the scaled, framed
     * result is kept and copied back while the map and its place stay the same. */
    static struct { u32 *px; size_t cap; u32 hash; int x0, y0, w, h, a, cw, ch, ok, hd; float fx, fy; } mc;
    int keep = !big && g_split_ok && g_mainl.on;
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0; u32 hash = 2166136261u;
    if (keep) {
        float m = g_ch * 0.02f + 3;
        bx0 = (int)(x - m); by0 = (int)(y - m); bx1 = (int)(x + w + m) + 1; by1 = (int)(y + h + m) + 1;
        if (bx0 < 0) bx0 = 0; if (by0 < 0) by0 = 0; if (bx1 > g_cw) bx1 = g_cw; if (by1 > g_ch) by1 = g_ch;
        for (int yy = by0; yy < by1 && keep; yy++) {   /* (nothing drawn there yet?) */
            const u32 *row = &g_canvas[(size_t)yy * g_cw];
            for (int xx = bx0; xx < bx1; xx++) if (row[xx]) { keep = 0; break; }
        }
    }
    if (keep) {
        for (int yy = cy; yy < cy + ch; yy++) { const u32 *row = &img[yy * 256 + cx]; for (int xx = 0; xx < cw; xx++) hash = (hash ^ row[xx]) * 16777619u; }
        int rw = bx1 - bx0, rh = by1 - by0;
        if (mc.ok && mc.hash == hash && mc.x0 == bx0 && mc.y0 == by0 && mc.w == rw && mc.h == rh && mc.a == a && mc.cw == g_cw && mc.ch == g_ch && mc.fx == x && mc.fy == y && mc.hd == g_hd2d * 4 + g_hd2d_style) {
            for (int yy = 0; yy < rh; yy++) memcpy(&g_canvas[(size_t)(by0 + yy) * g_cw + bx0], &mc.px[(size_t)yy * rw], (size_t)rw * 4);
            touched(bx0, by0, bx1, by1);
            if (cp_on()) g_cp[3] += host_seconds() - t0;
            return;
        }
    }
    ROLE(R2D_HUD, framed(img, 256, 192, cx, cy, cw, ch, x, y, w, h, a));
    if (keep) {
        int rw = bx1 - bx0, rh = by1 - by0; size_t need = (size_t)rw * rh;
        if (need > mc.cap) { free(mc.px); mc.px = malloc(need * 4); mc.cap = mc.px ? need : 0; }
        mc.ok = 0;
        if (mc.px && need) {
            for (int yy = 0; yy < rh; yy++) memcpy(&mc.px[(size_t)yy * rw], &g_canvas[(size_t)(by0 + yy) * g_cw + bx0], (size_t)rw * 4);
            mc.hash = hash; mc.x0 = bx0; mc.y0 = by0; mc.w = rw; mc.h = rh; mc.a = a; mc.cw = g_cw; mc.ch = g_ch; mc.fx = x; mc.fy = y; mc.hd = g_hd2d * 4 + g_hd2d_style; mc.ok = 1;
        }
    }
    if (cp_on()) g_cp[3] += host_seconds() - t0;
}

/* ------------------------------------------------------------ port HUD
 * The port's own HUD pieces in play (original icons, tools/hud/icons.py):
 *  - next to the corner map, a Map button (opens the full map: D-pad down, Z) and a Hide / Show button for the corner map (as a tap of M / R3);
 *  - at sea in the ship's view, the sailing controls (steer, stop / go, cannon,
 *    jump, camera) with this device's buttons, words while the ship is slow or
 *    just out of port, icons and buttons only once it is under way.
 * Each shows the button that does it; a mouse click on one does it too
 * (single_click). */
static int g_hud_alpha;   /* this frame: the field's HUD may show (0: dialogue, cutscene, fade) */
typedef struct { float x, y, w, h; int what; } HudHit;
static HudHit g_hit[24]; static int g_nhit;
static int g_hud_press;   /* frames D-pad down stays pressed (the Map button clicked) */
enum { HUD_MAP = 1, HUD_MINI = 2, HUD_SETTINGS = 3, HUD_FROG = 80, HUD_SHOP = 100, HUD_TRAIN = 300, HUD_SHIP = 400 };   /* HUD_TRAIN + what: assist_train_click */   /* HUD_FROG + 0..5 a frog, + 8 the chooser, + 9 Draw it yourself / Choose a frog */   /* HUD_SHOP + what: assist_shop_click */
static int g_settings_req;   /* the file screen's Settings button was clicked */
int single_settings_request(void) { int r = g_settings_req; g_settings_req = 0; return r; }
enum { G_ACTION, G_SLASH, G_SPIN, G_ROLL, G_MAP, G_MINI, G_CAM, G_STICK, G_FOLD, G_ITEM, G_LB, G_PARTNER, G_MENU, G_IBAR };   /* (G_IBAR: PH's item bar button, LB / the DS A key) */
static void icon(int which, float x, float y, float h, int alpha) {
    ROLE(R2D_HUD, blit(k_icons[which], 16, 16, 0, 0, 16, 16, x, y, h, h, alpha, 0, 0, 1));
}
static void dpad_down(float cx, float cy, float h, int alpha) {
    fill(cx - h / 2, cy - h / 2, h, h, 0xFF2A2420u, alpha * 15 / 16, h * 0.22f);
    float a = h * 0.14f, l = h * 0.40f;
    fill(cx - a, cy - l, 2 * a, 2 * l, 0xFFE4DCC8u, alpha, 0);
    fill(cx - l, cy - a, 2 * l, 2 * a, 0xFFE4DCC8u, alpha, 0);
    fill(cx - a, cy + a, 2 * a, l - a, 0xFFFFC23Cu, alpha, 0);
}
static void dpad_up(float cx, float cy, float h, int alpha) {
    fill(cx - h / 2, cy - h / 2, h, h, 0xFF2A2420u, alpha * 15 / 16, h * 0.22f);
    float a = h * 0.14f, l = h * 0.40f;
    fill(cx - a, cy - l, 2 * a, 2 * l, 0xFFE4DCC8u, alpha, 0);
    fill(cx - l, cy - a, 2 * l, 2 * a, 0xFFE4DCC8u, alpha, 0);
    fill(cx - a, cy - l, 2 * a, l - a, 0xFFFFC23Cu, alpha, 0);
}
static const char *key_label(int g) {
    static const int act[] = {KB_ACTION, KB_SLASH, KB_SPIN, KB_ROLL, KB_DSB, KB_MAP, -1, -2, KB_LID, KB_ITEM, KB_DSL, KB_PARTNER, KB_MENU, KB_DSA};
    if (act[g] == -1) {   /* the camera: DS L and R */
        static char b[48]; snprintf(b, sizeof b, "%s %s", keybind_name(KB_DSL), keybind_name(KB_DSR)); return b;
    }
    if (act[g] == -2) return keybind_move_name();
    return keybind_name(act[g]);
}
/* this device's button for an action; returns its width */
static const char *fold_label(void) { return dialogue_scheme() == DLG_PS ? "L1+R1" : dialogue_scheme() == DLG_NS ? "L+R" : "LB+RB"; }
static float glyph_w(float h, int g) {
    if (dialogue_scheme() == DLG_KBM) { float w = text_width(key_label(g), h * 0.5f / 16.0f * 1.6f) + h * 0.7f; return w < h ? h : w; }
    if (g <= G_ROLL) { static const int act[4] = {PB_ACTION, PB_SLASH, PB_SPIN, PB_ROLL}; return pad_cap(0, 0, h, act[g], 0, 0); }
    if (g == G_FOLD) return pad_cap(0, 0, h, PB_LID, 0, 0);
    if (g == G_ITEM) return pad_cap(0, 0, h, PB_ITEM, 0, 0);
    if (g == G_LB || g == G_IBAR) return pad_cap(0, 0, h, PB_ITEMBAR, 0, 0);
    if (g == G_MENU) return pad_cap(0, 0, h, PB_MENU, 0, 0);
    if (g == G_PARTNER && !(g_padbind[PB_PARTNER][0] == PS_DUP && g_padbind[PB_PARTNER][1] < 0)) return pad_cap(0, 0, h, PB_PARTNER, 0, 0);
    if (g == G_MAP && !(g_padbind[PB_DOWN][0] == PS_DDOWN && g_padbind[PB_DOWN][1] < 0)) return pad_cap(0, 0, h, PB_DOWN, 0, 0);
    if (g == G_MINI && !(g_padbind[PB_MAP][0] == PS_RS && g_padbind[PB_MAP][1] < 0)) return pad_cap(0, 0, h, PB_MAP, 0, 0);
    return h;
}
static float glyph(float x, float y, float h, int g, int alpha) {
    int sch = dialogue_scheme();
    if (sch == DLG_KBM) {
        const char *t = key_label(g);
        float px = h * 0.5f / 16.0f * 1.6f, w = glyph_w(h, g);
        fill(x, y + h * 0.08f, w, h, 0xFF15130Fu, alpha * 3 / 4, h * 0.22f);
        fill(x, y, w, h * 0.92f, 0xFFEDE6D2u, alpha, h * 0.22f);
        draw_text(x + (w - text_width(t, px)) * 0.5f, y + (h * 0.92f - 16 * px) * 0.5f + px, px, t, 0xFF2A241Au, alpha);
        return w;
    }
    if (g <= G_ROLL) { static const int act[4] = {PB_ACTION, PB_SLASH, PB_SPIN, PB_ROLL}; return pad_cap(x, y, h, act[g], alpha, 1); }
    if (g == G_FOLD) return pad_cap(x, y, h, PB_LID, alpha, 1);
    if (g == G_ITEM) return pad_cap(x, y, h, PB_ITEM, alpha, 1);
    if (g == G_LB || g == G_IBAR) return pad_cap(x, y, h, PB_ITEMBAR, alpha, 1);
    if (g == G_MENU) return pad_cap(x, y, h, PB_MENU, alpha, 1);
    if (g == G_PARTNER) {
        if (g_padbind[PB_PARTNER][0] == PS_DUP && g_padbind[PB_PARTNER][1] < 0) { dpad_up(x + h / 2, y + h / 2, h, alpha); return h; }
        return pad_cap(x, y, h, PB_PARTNER, alpha, 1);
    }
    if (g == G_MAP) {
        if (g_padbind[PB_DOWN][0] == PS_DDOWN && g_padbind[PB_DOWN][1] < 0) { dpad_down(x + h / 2, y + h / 2, h, alpha); return h; }
        return pad_cap(x, y, h, PB_DOWN, alpha, 1);
    }
    if (g == G_MINI && !(g_padbind[PB_MAP][0] == PS_RS && g_padbind[PB_MAP][1] < 0)) return pad_cap(x, y, h, PB_MAP, alpha, 1);
    /* sticks: a dark round cap with its name */
    int lr = sch == DLG_PS || sch == DLG_NS;   /* PlayStation and Nintendo call the sticks L / R */
    const char *t = g == G_MINI ? (sch == DLG_NS ? "RS" : "R3") : g == G_CAM ? (lr ? "R" : "RS") : (lr ? "L" : "LS");
    u32 one[1] = {0xFF2C2F38u};
    blit(one, 1, 1, 0, 0, 1, 1, x, y, h, h, alpha, 0, 1, 0);
    ring(x + h / 2, y + h / 2, h * 0.47f, h * 0.06f, 0xFF8E99A8u, alpha);
    float px = h * (t[1] ? 0.48f : 0.6f) / 16.0f;
    draw_text(x + (h - text_width(t, px)) * 0.5f, y + (h - 14 * px) * 0.5f - px, px, t, 0xFFFFFFFFu, alpha);
    return h;
}
/* TITLE LETTERING: the game's font drawn big in the title's own style (a thick dark
 * outline round a fill shading from top to bottom, a soft shadow), for the port's
 * own words on the title ("Press ... to start", the copyright line). Returns the
 * width; draw = 0 only measures. */
static float styled_text(float x, float y, float px, const char *s, u32 top, u32 bot, u32 line, float olw, int alpha, int draw) {
    float w = text_width(s, px);
    if (!draw) return w + 2 * olw;
    int o = (int)ceilf(olw) + 2, W = (int)ceilf(w) + 2 * o + 2, H = (int)ceilf(16 * px) + 2 * o + 2;
    if (W <= 0 || H <= 0 || W > 4096 || H > 1024) return w;
    /* the letters and their outline are made once per text and size and kept: the
     * outline's disc search costs tens of millions of steps at a big window, which
     * held the title to ~15 fps when it ran every frame */
    static struct { char s[64]; float px, olw; int W, H; u8 *cov, *dil; } cache[8]; static int next;
    const float key_px = px;
    u8 *cov = NULL, *dil = NULL;
    for (int i = 0; i < 8; i++)
        if (cache[i].cov && cache[i].px == px && cache[i].olw == olw && cache[i].W == W && cache[i].H == H && !strncmp(cache[i].s, s, 63)) { cov = cache[i].cov; dil = cache[i].dil; break; }
    if (!cov) {
    cov = calloc((size_t)W * H, 1); dil = calloc((size_t)W * H, 1);
    if (!cov || !dil) { free(cov); free(dil); return w; }
    {   /* the letters' coverage, at (o, o) of the buffer */
        FontGlyph g; const char *t = s; float pen = (float)o; px = snap_px(px);
        while (*t) {
            u32 c = font_next(&t);
            if (!font_glyph(c, &g)) { pen += 6 * px; continue; }
            const GMask *m = glyph_mask(c, &g, px, pen + g.left * px, (float)o);
            if (m) {
                int X0 = (int)floorf(pen + g.left * px);
                for (int j = 0; j < m->h && o + j < H; j++)
                    for (int i = 0; i < m->w && X0 + i < W; i++) { u8 v = m->m[j * m->w + i]; if (v > cov[(o + j) * W + X0 + i]) cov[(o + j) * W + X0 + i] = v; }
            }
            pen += g.adv * px;
        }
    }
    {   /* the outline: the coverage grown by olw (a disc), soft at its edge */
        int r = (int)ceilf(olw);
        for (int yy = 0; yy < H; yy++) for (int xx = 0; xx < W; xx++) {
            int best = 0;
            for (int dy = -r; dy <= r && best < 255; dy++) {
                int sy = yy + dy; if (sy < 0 || sy >= H) continue;
                for (int dx = -r; dx <= r; dx++) {
                    int sx = xx + dx; if (sx < 0 || sx >= W) continue;
                    float d = sqrtf((float)(dx * dx + dy * dy)) - olw;
                    if (d > 1) continue;
                    int v = cov[sy * W + sx]; if (d > 0) v = (int)(v * (1 - d));
                    if (v > best) best = v;
                }
            }
            dil[yy * W + xx] = (u8)best;
        }
    }
    {   /* keep it */
        int i = next; next = (next + 1) & 7;
        free(cache[i].cov); free(cache[i].dil);
        snprintf(cache[i].s, sizeof cache[i].s, "%s", s); cache[i].px = key_px; cache[i].olw = olw; cache[i].W = W; cache[i].H = H;
        cache[i].cov = cov; cache[i].dil = dil;
    }
    }
    int X0 = (int)floorf(x), Y0 = (int)floorf(y), sh = (int)ceilf(olw * 0.9f) + 1;
    touched(X0, Y0, X0 + W + sh, Y0 + H + sh);
    for (int pass = 0; pass < 3; pass++)   /* shadow, outline, fill */
        for (int j = 0; j < H; j++) {
            int yy = Y0 + j + (pass == 0 ? sh : 0); if (yy < 0 || yy >= g_ch) continue;
            float f = (j - o) / (16 * px); f = f < 0 ? 0 : f > 1 ? 1 : f;
            u32 fc = 0xFF000000u;
            for (int k = 0; k < 24; k += 8) { int a = (top >> k) & 255, b = (bot >> k) & 255; fc |= (u32)(a + (b - a) * f) << k; }
            u32 *row = g_canvas + (size_t)yy * g_cw;
            for (int i = 0; i < W; i++) {
                int xx = X0 + i + (pass == 0 ? sh : 0); if (xx < 0 || xx >= g_cw) continue;
                int v = pass == 2 ? cov[j * W + i] : dil[j * W + i];
                if (!v) continue;
                int a = v * alpha / 255 * (pass == 0 ? 90 : 256) / 256;
                row[xx] = mix(row[xx], pass == 0 ? 0xFF000000u : pass == 1 ? (line | 0xFF000000u) : fc, a > 256 ? 256 : a);
            }
        }
    return w + 2 * olw;
}
/* the title's prompt in place of the DS's "Touch the screen!": "Press [action] to
 * start" in the title's lettering, with the button as the port draws it, blinking
 * as the original does; and the copyright line the bottom screen carried */
static void draw_title_words(void) {
    float px = g_ch * 0.075f / 16.0f * 1.0f, ol = px * 1.6f;
    float h = 16 * px, cap = h * 0.92f, gap = h * 0.45f;
    float w1 = styled_text(0, 0, px, "Press", 0, 0, 0, ol, 255, 0), w3 = styled_text(0, 0, px, "to start", 0, 0, 0, ol, 255, 0);
    float wc = glyph_w(cap, G_ACTION), tw = w1 + gap + wc + gap + w3;
    double t = host_seconds();
    float ph = (float)fmod(t, 1.6) / 1.6f;   /* on, then a short fade out and back */
    int a = ph < 0.72f ? 255 : (int)(255 * (0.5f + 0.5f * cosf((ph - 0.72f) / 0.28f * 6.2831853f)));
    float x = (g_cw - tw) * 0.5f, y = g_ch * 0.735f;
    /* in the logo's own colours: Phantom Hourglass's flame orange; Spirit Tracks' gold on deep green */
    const u32 top = g_game_ph ? 0xFFB8461Eu : 0xFFFFE27Au, bot = g_game_ph ? 0xFFF0A040u : 0xFFD8961Eu, line = g_game_ph ? 0xFF2E160Au : 0xFF0E3422u;
    styled_text(x, y, px, "Press", top, bot, line, ol, a, 1);
    glyph(x + w1 + gap, y + ol + (h - cap) * 0.5f + px, cap, G_ACTION, a);
    styled_text(x + w1 + gap + wc + gap, y, px, "to start", top, bot, line, ol, a, 1);
    {   /* the copyright line */
        FontGlyph g; const char *c = font_glyph(0xA9, &g) ? (g_game_ph ? "\xC2\xA9" "2007 Nintendo" : "\xC2\xA9" "2009 Nintendo") : (g_game_ph ? "(C) 2007 Nintendo" : "(C) 2009 Nintendo");
        float cpx = g_ch * 0.045f / 16.0f, col = cpx * 1.4f, cw = styled_text(0, 0, cpx, c, 0, 0, 0, col, 255, 0);
        styled_text((g_cw - cw) * 0.5f, g_ch * 0.885f, cpx, c, 0xFF1E2C9Cu, 0xFF2A3CC8u, 0xFFFFFFFFu, col, 255, 1);
    }
}
/* the Spirit Flute (Spirit Tracks): its six pipes on six buttons, as the ocarina in Ocarina of
 * Time 3D; a row under the picture shows each pipe's colour with its button, the one being
 * played lit (assist_st.c plays them) */
int assist_st_flute(int *sel, int *blowing);
static float glyph(float x, float y, float h, int g, int alpha);
static float pill(float x, float y, float h, int ic, int g, const char *word, int alpha, int draw);
void single_draw_flute(void) {
    int sel, blow;
    if (g_game_ph || !assist_st_flute(&sel, &blow)) return;
    static const u32 col[6] = {0xFF7CC838u, 0xFFE8E8E0u, 0xFF2FA89Cu, 0xFFEE7A22u, 0xFFF2CC2Cu, 0xFFA87CD8u};
    static const int g[6] = {G_LB, G_SLASH, G_SPIN, G_ACTION, G_ROLL, G_ITEM};
    float h = g_ch * 0.075f, gap = h * 0.45f, sw = h * 0.55f, gh = h * 0.72f, inner = h * 0.18f;
    float cw[6], w = 0;
    for (int i = 0; i < 6; i++) { cw[i] = sw + inner + glyph_w(gh, g[i]); w += cw[i] + (i ? gap : 0); }
    float x = (g_cw - w) * 0.5f, y = g_ch * 0.045f;   /* (at the top: the game's own pipe row is at the bottom) */
    /* (the Lokomo duets: the song's staff runs along the top of the upper screen, its notes above and on the lines, and
     * the row covered them (nightly 7): the row goes under the staff. Its lines: dark rows across most of the screen) */
    {   const u32 *im = g_s2d[0][0]; int last = -1, rows = 0;
        for (int yy = 0; yy < 96; yy++) {
            int n = 0;
            for (int xx = 40; xx < 216; xx++) { u32 c = im[yy * 256 + xx]; if ((c >> 24) && ((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255) < 120) n++; }
            if (n > 140) { rows++; last = yy; }
        }
        if (rows >= 2 && last >= 0) y = (last + 7) * (float)g_ch / 192.0f;
    }
    fill(x - gap, y - gap * 0.5f, w + 2 * gap, h + gap, 0xFF1B1D24u, 205, h * 0.45f);
    for (int i = 0; i < 6; i++) {
        int on = i == sel;
        float ph = h * (on ? 1.0f : 0.78f), py = y + (h - ph) * 0.5f;
        if (on && blow) fill(x - h * 0.1f, py - h * 0.1f, sw + h * 0.2f, ph + h * 0.2f, col[i], 110, ph * 0.3f);
        fill(x, py, sw, ph, col[i], on ? 256 : 160, ph * 0.25f);   /* the pipe's colour */
        glyph(x + sw + inner, y + (h - gh) * 0.5f, gh, g[i], on ? 256 : 190);
        x += cw[i] + gap;
    }
    /* how to put it away (playtest: "nothing on the flute screen showing how to exit"): the Menu button, as the DS's
     * back arrow, beside the notes */
    float ph = h * 0.86f, pw = pill(0, 0, ph, -1, G_MENU, "Put away", 256, 0), px = x + gap;
    if (px + pw > g_cw - g_ch * 0.02f) px = g_cw - g_ch * 0.02f - pw;
    pill(px, y + (h - ph) * 0.5f, ph, -1, G_MENU, "Put away", 230, 1);
}

/* a pill: icon (or none), button, word; returns its width (drawn when draw) */
static float pill(float x, float y, float h, int ic, int g, const char *word, int alpha, int draw) {
    float px = h * 0.56f / 16.0f, pad = h * 0.2f, ih = h * 0.74f;
    float w = pad + (ic >= 0 ? ih + pad : 0) + glyph_w(ih, g) + (word ? pad + text_width(word, px) : 0) + pad;
    if (!draw) return w;
    fill(x, y, w, h, 0xFF1B1D24u, alpha * 200 / 256, h * 0.3f);
    float cx = x + pad;
    if (ic >= 0) { icon(ic, cx, y + (h - ih) / 2, ih, alpha); cx += ih + pad; }
    cx += glyph(cx, y + (h - ih) / 2, ih, g, alpha) + pad;
    if (word) draw_text(cx, y + (h - 14 * px) / 2 - px, px, word, 0xFFF6F1E4u, alpha);
    return w;
}
static void hit(float x, float y, float w, float h, int what) {
    if (g_nhit < 24) g_hit[g_nhit++] = (HudHit){x, y, w, h, what};
}
/* drawing on a surface the game gives (assist.c draw_scene_now: the Cyclone Slate,
 * ...): the pen cursor where the stick put it, red while the pen is down, and what
 * the buttons do along the bottom */
/* Spirit Tracks' rail map by buttons: the route's waypoints, numbered gold rings, and what the keys do there */
static void draw_rail_marks(void) {
    int assist_st_rail_vias(float (*xy)[2], int max);
    float v[8][2]; int n;
    if (g_game_ph || !g_touch_ok || g_peek || (n = assist_st_rail_vias(v, 8)) < 0) return;
    const Placed *p = &g_touch_place;
    for (int i = 0; i < n; i++) {
        float X = p->x + (v[i][0] + (p->wide ? g_screen_wide_ext : 0)) * p->s, Y = p->y + v[i][1] * p->s, r = 7.5f * p->s;
        fill(X - r - p->s, Y - r - p->s, 2 * r + 2 * p->s, 2 * r + 2 * p->s, 0xFF000000u, 110, r + p->s);
        fill(X - r, Y - r, 2 * r, 2 * r, 0xFFE8B83Au, 255, r);
        fill(X - r * 0.72f, Y - r * 0.72f, 1.44f * r, 1.44f * r, 0xFF3A2A12u, 255, r * 0.72f);
        char num[4]; snprintf(num, sizeof num, "%d", i + 1);
        float px = r * 1.2f / 14.0f, tw = text_width(num, px);
        draw_text(X - tw * 0.5f, Y - 7 * px - px, px, num, 0xFFF6E6B0u, 255);
    }
    int assist_st_rail_lesson(void);
    if (assist_st_rail_lesson()) return;   /* (a lesson's message is up: the map's keys do nothing meanwhile) */
    float h = g_ch * 0.05f, gap = h * 0.25f;
    const char *w0 = "Route here / stop at a fork", *w1 = "Stop at this station", *w2 = "Clear the stops";
    float a = pill(0, 0, h, -1, G_ACTION, w0, 255, 0), b = pill(0, 0, h, -1, G_SPIN, w1, 255, 0), c = n ? pill(0, 0, h, -1, G_ROLL, w2, 255, 0) : 0;
    float x = g_cw - g_ch * 0.03f - fmaxf(a, fmaxf(b, c)), y = g_ch - g_ch * 0.04f - 3 * h - 2 * gap;   /* (bottom right: the train's own picture is top right) */
    pill(x, y, h, -1, G_ACTION, w0, 225, 1); y += h + gap;
    pill(x, y, h, -1, G_SPIN, w1, 225, 1); y += h + gap;
    if (n) pill(x, y, h, -1, G_ROLL, w2, 225, 1);
}
/* the Cyclone Slate by the chart (assist.c assist_frog_view): over the stone, the whole sea (its four quadrants as
 * the chart lays them out: NW NE over SW SE), the islands of the quadrants whose chart Link has, and the six Golden
 * Frogs, each with its symbol (drawn from the game's own prototype strokes) and the island it is by; frogs not
 * found yet are grey with a "?". The chosen one has the gold ring; Action plays its symbol on the stone. */
static void glyph_lines(float cx, float cy, float size, int i, u32 col, int alpha) {
    short p[64][2]; int n = assist_frog_glyph(i, p, 64);
    float k = size / 64.0f, w = fmaxf(size * 0.075f, 1.5f);
    for (int j = 0; j + 1 < n; j++) {
        if (p[j][0] == -1 || p[j + 1][0] == -1) continue;
        float ax = cx + (p[j][0] - 32) * k, ay = cy + (p[j][1] - 32) * k, bx = cx + (p[j + 1][0] - 32) * k, by = cy + (p[j + 1][1] - 32) * k;
        float dx = bx - ax, dy = by - ay, L = sqrtf(dx * dx + dy * dy);
        int m = (int)(L / (w * 0.5f)) + 1;
        for (int t = 0; t <= m; t++) { float u = (float)t / m; fill(ax + dx * u - w * 0.5f, ay + dy * u - w * 0.5f, w, w, col, alpha, w * 0.5f); }
    }
}
static int draw_frog_chooser(void) {
    FrogView v;
    if (!g_game_ph || !g_touch_ok || !assist_frog_view(&v)) return 0;
    const Placed *p = &g_touch_place;
    float ox = p->wide ? g_screen_wide_ext : 0, S = p->s;
    float h = g_ch * 0.05f, gap = h * 0.3f;
    if (v.playing) return 1;   /* (its symbol going onto the stone: no pen, no keys) */
    if (v.drawing) {   /* the pen: a way back to the chooser, under the pen's own legend */
        const char *w = "Choose a frog";
        float pw = pill(0, 0, h, -1, G_ITEM, w, 255, 0), x = g_cw - pw - g_ch * 0.03f, y = g_ch * 0.30f;
        pill(x, y, h, -1, G_ITEM, w, 230, 1); hit(x, y, pw, h, HUD_FROG + 9);
        return 0;
    }
    /* the panel: over the stone's drawing area (the game's Back and Sea Chart buttons stay below it) */
    float X0 = p->x + (14 + ox) * S, Y0 = p->y + 14 * S, W = 228 * S, H = 150 * S;
    fill(X0 - S, Y0 - S + S * 1.5f, W + 2 * S, H + 2 * S, 0xFF000000u, 120, S * 5);
    fill(X0, Y0, W, H, 0xFF6A4A2Au, 256, S * 4);
    fill(X0 + S * 1.5f, Y0 + S * 1.5f, W - S * 3, H - S * 3, 0xFFEAD9B0u, 256, S * 3);
    float tpx = S * 9 / 14.0f;
    draw_text(X0 + S * 6, Y0 + S * 3.5f, tpx, "Cyclone Slate: choose a Golden Frog", 0xFF4A3218u, 255);
    /* the sea: 512 x 384 chart pixels in the rest of the panel */
    float mx0 = X0 + S * 6, my0 = Y0 + S * 16, mw = W - S * 12, mh = H - S * 22;
    float k = fminf(mw / 512.0f, mh / 384.0f);
    float sx0 = mx0 + (mw - 512 * k) * 0.5f, sy0 = my0 + (mh - 384 * k) * 0.5f;
    fill(sx0, sy0, 512 * k, 384 * k, 0xFF7FB3C4u, 256, S * 2);
    for (int q = 0; q < 4; q++) {
        float qx = sx0 + ((q == 2 || q == 3) ? 256 : 0) * k, qy = sy0 + ((q == 0 || q == 2) ? 192 : 0) * k;
        if (!(v.charts >> q & 1)) fill(qx, qy, 256 * k, 192 * k, 0xFF5E7F8Au, 256, 0);   /* (no chart: the sea unknown) */
    }
    fill(sx0 + 256 * k - S * 0.4f, sy0, S * 0.8f, 384 * k, 0xFF4F7480u, 200, 0);
    fill(sx0, sy0 + 192 * k - S * 0.4f, 512 * k, S * 0.8f, 0xFF4F7480u, 200, 0);
    for (int i = 0; i < v.ni; i++) {
        int q = v.iq[i]; if (q > 3 || !(v.charts >> q & 1)) continue;
        float ix = sx0 + (v.ix[i] + ((q == 2 || q == 3) ? 256 : 0)) * k, iy = sy0 + (v.iy[i] + ((q == 0 || q == 2) ? 192 : 0)) * k, r = S * 3.2f;
        fill(ix - r, iy - r, 2 * r, 2 * r, 0xFF6E9C4Eu, 256, r);
    }
    for (int i = 0; i < v.n; i++) {
        int q = v.quad[i];
        float fx = sx0 + (v.x[i] + ((q == 2 || q == 3) ? 256 : 0)) * k, fy = sy0 + (v.y[i] + ((q == 0 || q == 2) ? 192 : 0)) * k;
        float r = S * 8.5f, sel = i == v.sel;
        if (sel) { ring(fx, fy, r + S * 2.6f, S * 1.6f, 0xFFF2C14Eu, 255); ring(fx, fy, r + S * 4.0f, S * 0.8f, 0xFF4A3218u, 160); }
        fill(fx - r, fy - r, 2 * r, 2 * r, v.found[i] ? 0xFFC9962Eu : 0xFF8C8C8Cu, 256, r);
        fill(fx - r * 0.82f, fy - r * 0.82f, 1.64f * r, 1.64f * r, v.found[i] ? 0xFF3A2A16u : 0xFF5A5A5Au, 256, r * 0.82f);
        if (v.found[i]) glyph_lines(fx, fy, r * 1.15f, i, 0xFFF6E6B0u, 255);
        else { float qp = r * 1.1f / 14.0f, qw = text_width("?", qp); draw_text(fx - qw * 0.5f, fy - 8 * qp, qp, "?", 0xFFB8B8B8u, 255); }
        float lp = S * (sel ? 7.5f : 6.5f) / 14.0f, lw = text_width(v.name[i], lp), lx = fx - lw * 0.5f, ly = fy + r + S * 2.5f;
        lx = fminf(fmaxf(lx, sx0 + S), sx0 + 512 * k - lw - S);
        if (ly + 14 * lp > sy0 + 384 * k) ly = fy - r - S * 2 - 14 * lp;   /* (near the bottom: above it) */
        fill(lx - S * 1.5f, ly - S * 0.2f, lw + S * 3, 14 * lp + S * 1.2f, 0xFFEAD9B0u, sel ? 235 : 190, S * 2);
        draw_text(lx, ly, lp, v.name[i], v.found[i] ? 0xFF3A2A16u : 0xFF8A8A8Au, 255);
        hit(fx - r - S * 3, fy - r - S * 3, 2 * r + S * 6, 2 * r + S * 6, HUD_FROG + i);
    }
    /* the keys, at the side: Action warps, Item draws by hand, roll goes back */
    const char *w0 = v.found[v.sel] ? "Warp to this frog" : "Not found yet", *w1 = "Draw it yourself", *w2 = "Back";
    float a = pill(0, 0, h, -1, G_ACTION, w0, 255, 0), b = pill(0, 0, h, -1, G_ITEM, w1, 255, 0), c = pill(0, 0, h, -1, G_ROLL, w2, 255, 0);
    float right = p->x + (256 + 2 * ox) * S, colw = g_cw - right, pw = fmaxf(a, fmaxf(b, c));
    float x = colw >= pw + g_ch * 0.04f ? right + (colw - pw) * 0.5f : g_cw - pw - g_ch * 0.03f, y = g_ch * 0.06f;
    pill(x, y, h, -1, G_ACTION, w0, v.found[v.sel] ? 235 : 140, 1); y += h + gap;
    pill(x, y, h, -1, G_ITEM, w1, 235, 1); hit(x, y, b, h, HUD_FROG + 9); y += h + gap;
    pill(x, y, h, -1, G_ROLL, w2, 235, 1);
    hit(X0, Y0, W, H, HUD_FROG + 8);   /* (last: a click elsewhere on the panel isn't a stroke on the stone) */
    return 1;
}
static void draw_surface_pen(void) {
    float x, y, lx, ly; int drawing, line;
    if (draw_frog_chooser()) return;
    if (!g_touch_ok || assist_pen(&x, &y, &drawing, &line, &lx, &ly) != 3) return;
    int assist_draw_scene(void);
    int kind = assist_draw_scene();
    /* the same pen and legend as the map's (the number sign used to draw unlike the map) */
    pen_cursor(&g_touch_place, x, y, drawing, line, lx, ly);
    const int keys[3] = {0, 2, 3};
    const char *lab[3] = {kind == 1 ? "Draw a symbol" : kind == 4 ? "Draw the crest" : kind == 5 ? "Sign" : "Draw", line ? "Draw the line" : "Straight line", line ? "Cancel line" : kind == 4 ? "Leave" : kind == 5 ? "Done" : "Back"};
    if (!g_game_ph) {   /* Spirit Tracks' Crested Doors: straight lines make one stroke (assist_st.c), lifting the pen ends it */
        lab[0] = line ? "Draw on" : "Draw a symbol"; lab[1] = line ? "Next corner" : "Straight lines"; lab[2] = line ? "Lift the pen" : "Back";
    }
    const Placed *p = &g_touch_place;
    float pw = pen_legend_w(keys, lab, 3) + g_ch * 0.02f;
    float right = p->x + (256 + (p->wide ? 2 * g_screen_wide_ext : 0)) * p->s;   /* the panel's right edge */
    float colw = g_cw - right;
    float bx = colw >= pw + g_ch * 0.06f ? right + (colw - pw) * 0.5f : g_cw - pw - g_ch * 0.03f;
    pen_legend(bx, pw, keys, lab, 3, 1);   /* (at the top: the panels keep their own buttons in the bottom corners) */
}
/* the DS gimmicks (assist.c): "mash to shout" with a level bar, "fold to press the
 * chart" while the map is up */
static void draw_gimmicks(void) {
    extern int g_salvage, g_fishing, g_cannon_game;
    {   /* Bellum: the hourglass icon is up: one button stops time (assist.c hourglass_frame) */
        int assist_hourglass(float *x, float *y0); float hx, hy;
        if ((g_touch_ok || g_hud_ok) && assist_hourglass(&hx, &hy)) {
            const Placed *p = g_hud_ok ? &g_hud_place : &g_touch_place;   /* (fights draw the touch screen's HUD full size) */
            float X = p->x + (hx + (p->wide ? g_screen_wide_ext : 0)) * p->s, Y = p->y + hy * p->s;
            float h = g_ch * 0.058f, w = pill(0, 0, h, -1, G_MAP, "Stop time", 255, 0);
            float x = X - w * 0.5f, y = Y - h - g_ch * 0.015f;
            if (x < g_ch * 0.02f) x = g_ch * 0.02f; if (x + w > g_cw - g_ch * 0.02f) x = g_cw - g_ch * 0.02f - w;
            if (y > g_ch - h * 2.2f) y = g_ch - h * 2.2f;
            pill(x, y, h, -1, G_MAP, "Stop time", 240, 1);
        }
    }
    {   /* the shooting range (assist.c range_frame): stick aims, Action shoots */
        extern int g_range;
        if (g_range && !g_peek) {
            float h = g_ch * 0.058f, gap = h * 0.25f;
            float w0 = pill(0, 0, h, -1, G_STICK, "Aim", 255, 0), w1 = pill(0, 0, h, -1, G_ACTION, "Shoot", 255, 0);
            float x0 = (g_cw - w0 - gap - w1) * 0.5f, y0 = g_ch - h - g_ch * 0.025f;
            pill(x0, y0, h, -1, G_STICK, "Aim", 230, 1);
            pill(x0 + w0 + gap, y0, h, -1, G_ACTION, "Shoot", 230, 1);
        }
    }
    if (g_cannon_game) {   /* the cannon game: one button */
        float h = g_ch * 0.062f, w = pill(0, 0, h, -1, G_ACTION, "Fire at the nearest target", 255, 0);
        pill((g_cw - w) * 0.5f, g_ch * 0.86f, h, -1, G_ACTION, "Fire at the nearest target", 230, 1);
    }
    if (g_fishing) {   /* fishing: pull down, circle to reel */
        float h = g_ch * 0.062f, gap = h * 0.25f;
        float w1 = pill(0, 0, h, -1, G_STICK, "Pull down, circle to reel", 255, 0), w2 = pill(0, 0, h, -1, G_ROLL, "Back", 255, 0);
        float x = g_cw - w1 - w2 - gap - g_ch * 0.03f, y = g_ch * 0.04f;   /* (top right: the distance is at the top middle) */
        pill(x, y, h, -1, G_STICK, "Pull down, circle to reel", 240, 1);
        pill(x + w1 + gap, y, h, -1, G_ROLL, "Back", 240, 1);
    }
    if (g_salvage) {   /* the Salvage Arm: how to steer it */
        float h = g_ch * 0.062f, gap = h * 0.25f;
        float w1 = pill(0, 0, h, -1, G_STICK, "Steer, up / down: speed", 255, 0), w2 = pill(0, 0, h, -1, G_ROLL, "Back", 255, 0);
        float x = (g_cw - w1 - w2 - gap) * 0.5f, y = g_ch * 0.05f;
        pill(x, y, h, -1, G_STICK, "Steer, up / down: speed", 240, 1);
        pill(x + w1 + gap, y, h, -1, G_ROLL, "Back", 240, 1);
    }
    float lv; int k = assist_gimmick(&lv);
    u32 ui = gs_ui_mode();
    if (!k || (k == 2 && strcmp(g_ctx_name, "map") && !(ui == 55 && !strcmp(g_ctx_name, "panel")))) return;
    float h = g_ch * 0.07f;
    if (k == 3) return;   /* (the clash's: draw_rub, in every layout) */
    const char *w = k == 1 ? "Mash to shout!" :
                    ui == 55 ? "Open the Sea Chart, then hold to press it onto the crest" :
                    ui == 44 ? "Choose the sea, then hold to press the chart onto the crest" : "Hold to press the chart to the crest";
    int g = k == 1 ? G_ACTION : G_FOLD;
    float pw = pill(0, 0, h, -1, g, w, 255, 0), x = (g_cw - pw) * 0.5f, y = g_ch * 0.80f;
    if (k == 2) y = g_ch * 0.88f;
    pill(x, y, h, -1, g, w, 240, 1);
    if (k == 1) {   /* the voice's level */
        float bw = pw, bh = h * 0.34f, by = y + h + h * 0.18f;
        fill(x, by, bw, bh, 0xFF1B1D24u, 200, bh * 0.5f);
        if (lv > 0.01f) fill(x, by, bw * lv, bh, lv > 0.7f ? 0xFF6BD36Bu : 0xFFF0C040u, 255, bh * 0.5f);
    }
}
/* closing the DS: the picture folds shut along the middle, like a book (g_fold eased) */
static void draw_fold(void) {
    extern int g_fold;
    static float amt;
    amt += ((g_fold ? 1.0f : 0.0f) - amt) * 0.18f;
    static int was_fold;
    int starting = g_fold && !was_fold; was_fold = g_fold;
    if (amt < 0.004f && !g_fold) { amt = 0; return; }
    merge_main(); touched_all();
    static u32 *copy, *frozen; static int cn, have_frozen;
    if (cn != g_cw * g_ch) {
        free(copy); free(frozen); cn = g_cw * g_ch;
        copy = malloc(sizeof(u32) * (size_t)cn); frozen = malloc(sizeof(u32) * (size_t)cn); have_frozen = 0;
    }
    /* the picture as the lid starts to close: the game turns the screens off once it
     * sees the lid shut, so the halves fold over what was on them, not a blank screen */
    if (starting) { memcpy(frozen, g_canvas, sizeof(u32) * (size_t)cn); have_frozen = 1; }
    if (have_frozen && (g_fold || amt > 0.35f)) memcpy(copy, frozen, sizeof(u32) * (size_t)cn);
    else memcpy(copy, g_canvas, sizeof(u32) * (size_t)cn);
    int cy = g_ch / 2;
    float keep = 1.0f - amt * 0.985f;   /* each half's height, as a share of its own */
    for (int y = 0; y < g_ch; y++) {
        u32 *row = &g_canvas[y * g_cw];
        int top = y < cy;
        float d = top ? (float)(cy - y) : (float)(y - cy);   /* distance from the fold */
        float span = cy * keep;
        if (d >= span) { for (int x = 0; x < g_cw; x++) row[x] = 0xFF000000u; continue; }
        int sy = top ? cy - (int)(d / keep) : cy + (int)(d / keep);
        if (sy < 0) sy = 0;
        if (sy >= g_ch) sy = g_ch - 1;
        /* darker toward the outer edge as the halves tilt in */
        int dark = (int)(255 * amt * (0.35f + 0.65f * d / (span + 1)));
        const u32 *src = &copy[sy * g_cw];
        for (int x = 0; x < g_cw; x++) row[x] = mix(src[x], 0xFF000000u, dark > 255 ? 255 : dark);
    }
}
/* a short message at the top (save states): shown for about two seconds, then fades */
static char g_toast[96]; static double g_toast_at = -10;
double host_seconds(void);
/* a small copy of the picture shown (save-state thumbnails): box-filtered; without
 * the single-screen canvas, the two DS screens side by side */
void single_thumbnail(u32 *out, int tw, int th) {
    extern u32 g_screen[2][192 * 256]; extern int g_single;
    const u32 *cv = g_single && g_canvas && g_cw > 0 ? flat() : NULL;   /* (put together once, not per pixel) */
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++) {
            u32 r = 0, g = 0, b = 0, n = 0;
            if (cv) {
                int x0 = x * g_cw / tw, x1 = (x + 1) * g_cw / tw, y0 = y * g_ch / th, y1 = (y + 1) * g_ch / th;
                for (int yy = y0; yy < y1; yy += 2) for (int xx = x0; xx < x1; xx += 2) {
                    u32 c = cv[yy * g_cw + xx]; r += (c >> 16) & 255; g += (c >> 8) & 255; b += c & 255; n++;
                }
            } else {   /* 512x192 */
                int sx = x * 512 / tw, sy = y * 192 / th, e = sx >= 256;
                u32 c = g_screen[e][sy * 256 + (sx & 255)]; r = (c >> 16) & 255; g = (c >> 8) & 255; b = c & 255; n = 1;
            }
            if (!n) n = 1;
            out[y * tw + x] = 0xFF000000u | (r / n) << 16 | (g / n) << 8 | (b / n);
        }
}
static int g_toast_gen; static double g_toast_len = 2.6;
void single_toast(const char *msg) { snprintf(g_toast, sizeof g_toast, "%s", msg); g_toast_at = host_seconds(); g_toast_gen++; g_toast_len = 2.6; }
void single_toast_long(const char *msg) { single_toast(msg); g_toast_len = 7.0; }
const char *single_toast_text(int *gen) { *gen = g_toast_gen; return g_toast; }
static float g_fps;
void single_set_fps(float fps) { g_fps = fps; }
static float draw_volume(float top);
/* THE INSPECTOR (Settings > Developer > Inspector, Spirit Tracks): where the game is and what it holds, live, to find
 * addresses and check a bug's state without the harness: the scene, room, spawn and the game's name for it; Link's
 * place, hearts, rupees and what he holds; the story flags (the adventure's u32[32] at *0x027E09B8 + 0x14), with the
 * ones that changed since this scene began. Facts after Phantom Tracks' read-only inspector (2026-12-19). */
int g_dev_inspect;
static void draw_inspector(void) {
    if (!g_dev_inspect || g_game_ph) return;
    char ln[8][120]; int n = 0;
    {   void game_where(char *out, int len); char w[96]; game_where(w, sizeof w); snprintf(ln[n++], sizeof ln[0], "%s", w); }
    u32 ent = rd32(0x027E09A4u);   /* the current EntranceInfo: scene, room +0x0A, spawn +0x0B */
    if (ent >= 0x02000000u && ent < 0x02400000u)
        snprintf(ln[n++], sizeof ln[0], "scene %d  room %d  spawn %d", (int)(s32)rd32(ent), rd8(ent + 0x0A), rd8(ent + 0x0B));
    {   int x = (s32)rd32(0x027E05CCu), y = (s32)rd32(0x027E05D0u), z = (s32)rd32(0x027E05D4u);   /* Link on foot (20.12) */
        snprintf(ln[n++], sizeof ln[0], "Link %.2f %.2f %.2f", x / 4096.0, y / 4096.0, z / 4096.0); }
    u32 ps = rd32(0x027E0CE0u);
    if (ps >= 0x02000000u && ps < 0x02800000u) {
        int hp = rd8(ps), hmax = rd8(ps + 1);
        u32 inv = rd32(ps + 0x28);
        if (inv >= 0x02000000u && inv < 0x02400000u)
            snprintf(ln[n++], sizeof ln[0], "hearts %d/%d (quarters)  rupees %d  holds %d  keys %d", hp, hmax, (int)rd16(inv + 0x10), (int)(s32)rd32(inv), rd8(inv + 0x17));
    }
    static u32 base[32], seen_scene = 0xFFFFFFFFu; static int have;
    u32 adv = rd32(0x027E09B8u), fl[32]; int nf = 0, ok = adv >= 0x02000000u && adv < 0x02400000u;
    if (ok) {
        for (int i = 0; i < 32; i++) { fl[i] = rd32(adv + 0x14 + 4 * i); for (u32 b = fl[i]; b; b &= b - 1) nf++; }
        u32 key = ent ? rd32(ent) << 16 | rd8(ent + 0x0A) : 0;
        if (!have || key != seen_scene) { memcpy(base, fl, sizeof base); have = 1; seen_scene = key; }
        char ch[100]; int k = 0; ch[0] = 0;
        for (int i = 0; i < 32 && k < 80; i++) for (int b = 0; b < 32 && k < 80; b++) {
            u32 m = 1u << b;
            if ((fl[i] ^ base[i]) & m) k += snprintf(ch + k, sizeof ch - (size_t)k, " %c%d", fl[i] & m ? '+' : '-', i * 32 + b);
        }
        snprintf(ln[n++], sizeof ln[0], "story flags set: %d   changed in this scene:%s", nf, k ? ch : " none");
    }
    float px = g_ch * 0.022f / 14.0f * 1.6f, lh = 16 * px, pad = lh * 0.5f, w = 0;
    for (int i = 0; i < n; i++) { float t = text_width(ln[i], px); if (t > w) w = t; }
    float x = g_ch * 0.02f, y = g_ch * 0.30f;
    fill(x, y, w + 2 * pad, n * lh + 2 * pad, 0xFF101218u, 200, pad);
    for (int i = 0; i < n; i++) draw_text(x + pad, y + pad + i * lh, px, ln[i], i ? 0xFFE8E8E8u : 0xFFF0C040u, 255);
}

static void draw_toast(void) {
    float top = g_ch * 0.035f;
    if (g_fps > 0) {   /* F10: the frame rate, and where a frame's time goes */
        char t[460]; int k = snprintf(t, sizeof t, "%.0f fps", g_fps);
        if (perf_busy_ms() > 0) { k += snprintf(t + k, sizeof t - (size_t)k, "   "); perf_line(t + k, (int)sizeof t - k); }
        float h = g_ch * 0.045f, px = h * 0.56f / 16.0f, pad = h * 0.4f;
        float w = text_width(t, px) + 2 * pad, x = (g_cw - w) * 0.5f, y = g_ch * 0.008f;
        fill(x, y, w, h, 0xFF1B1D24u, 170, h * 0.3f);
        draw_text(x + pad, y + (h - 14 * px) / 2 - px, px, t, g_fps > 57 ? 0xFFB8E6A8u : 0xFFF0C040u, 255);
        top = y + h + g_ch * 0.008f;
    }
    top = draw_volume(top);
    double age = host_seconds() - g_toast_at;
    if (!g_toast[0] || age > g_toast_len || age < 0) return;
    int a = age < 0.15 ? (int)(255 * age / 0.15) : age > g_toast_len - 0.5 ? (int)(255 * (g_toast_len - age) / 0.5) : 255;
    float h = g_ch * 0.062f, px = h * 0.56f / 16.0f, pad = h * 0.45f;
    float w = text_width(g_toast, px) + 2 * pad, x = (g_cw - w) * 0.5f, y = top;
    fill(x, y, w, h, 0xFF1B1D24u, a * 210 / 256, h * 0.3f);
    draw_text(x + pad, y + (h - 14 * px) / 2 - px, px, g_toast, 0xFFF6F1E4u, a);
}
/* the volume slider (the - / = keys, F9 mute): shown at the top for a moment after a change */
static int g_vol_shown, g_vol_muted; static double g_vol_at = -10;
void single_volume_show(int vol, int muted) { g_vol_shown = vol; g_vol_muted = muted; g_vol_at = host_seconds(); }
static void speaker(float x, float y, float s, u32 c, int a, int muted, int vol) {
    /* a loudspeaker: the box, the cone widening to the right, then sound waves or a cross */
    fill(x, y + s * 0.34f, s * 0.22f, s * 0.32f, c, a, s * 0.04f);
    for (int k = 0; k < 6; k++) { float f = k / 5.0f, hh = s * (0.32f + 0.5f * f); fill(x + s * (0.2f + 0.05f * k), y + (s - hh) / 2, s * 0.06f, hh, c, a, 0); }
    if (muted) {
        for (int k = 0; k < 9; k++) {   /* an x */
            float d = s * 0.055f * k;
            fill(x + s * 0.6f + d, y + s * 0.26f + d, s * 0.1f, s * 0.1f, c, a, s * 0.02f);
            fill(x + s * 1.04f - d, y + s * 0.26f + d, s * 0.1f, s * 0.1f, c, a, s * 0.02f);
        }
        return;
    }
    int waves = vol <= 0 ? 0 : vol < 40 ? 1 : vol < 75 ? 2 : 3;
    for (int w = 0; w < waves; w++) {   /* arcs as short bars round the cone's mouth */
        float r = s * (0.18f + 0.14f * w), cx = x + s * 0.5f, cy = y + s * 0.5f;
        for (int k = -3; k <= 3; k++) {
            float ang = k * 0.22f, px = cx + r * cosf(ang), py = cy + r * sinf(ang);
            fill(px, py - s * 0.035f, s * 0.06f, s * 0.07f, c, a, s * 0.02f);
        }
    }
}
static float draw_volume(float top) {   /* returns where a message below it may start */
    double age = host_seconds() - g_vol_at, len = 1.6;
    if (age < 0 || age > len) return top;
    int a = age < 0.1 ? (int)(255 * age / 0.1) : age > len - 0.4 ? (int)(255 * (len - age) / 0.4) : 255;
    float h = g_ch * 0.07f, px = h * 0.5f / 16.0f, pad = h * 0.35f, ic = h * 0.62f, bw = g_ch * 0.34f, bh = h * 0.16f;
    char t[16]; snprintf(t, sizeof t, g_vol_muted ? "Muted" : "%d%%", g_vol_shown);
    float tw = text_width("Muted", px);
    float w = pad + ic * 1.2f + pad * 0.7f + bw + pad * 0.8f + tw + pad, x = (g_cw - w) * 0.5f, y = top;
    fill(x, y, w, h, 0xFF1B1D24u, a * 215 / 256, h * 0.3f);
    speaker(x + pad, y + (h - ic) / 2, ic, 0xFFF6F1E4u, a, g_vol_muted, g_vol_shown);
    float bx = x + pad + ic * 1.2f + pad * 0.7f, by = y + (h - bh) / 2, fw = bw * g_vol_shown / 100.0f;
    fill(bx, by, bw, bh, 0xFF4A4D58u, a, bh / 2);
    if (fw > 0) fill(bx, by, fw, bh, g_vol_muted ? 0xFF8A8D96u : 0xFFF0C46Au, a, bh / 2);
    float kn = h * 0.36f;   /* the knob */
    fill(bx + fw - kn / 2, y + (h - kn) / 2, kn, kn, g_vol_muted ? 0xFFB8BAC2u : 0xFFFFF4D6u, a, kn / 2);
    draw_text(bx + bw + pad * 0.8f, y + (h - 14 * px) / 2 - px, px, t, 0xFFF6F1E4u, a);
    return y + h + g_ch * 0.01f;
}
/* the Temple of the Ocean King's sand timer, under the hearts: the game shows it only
 * on its map screen (here the corner map, small, or gone when that is hidden) */
int g_tok_timer_hud;   /* settings (an enhancement, off by default) */
static float g_tok_bottom;   /* (the sand timer's bottom edge this frame, 0: none) */
static void draw_tok_timer(void) {
    u32 left;
    if (!g_tok_timer_hud || !assist_tok_timer(&left)) return;
    u32 sec = (left + 59) / 60;
    char t[16]; snprintf(t, sizeof t, "%u:%02u", sec / 60, sec % 60);
    float h = g_ch * 0.062f, px = h * 0.62f / 16.0f, pad = h * 0.3f, ih = h * 0.66f, iw = ih * 0.62f;
    float w = pad + iw + pad * 0.8f + text_width(t, px) + pad, x = g_ch * 0.02f, y = g_ch * 0.115f;
    int low = sec <= 60, a = 235;
    if (low && (g_frames / 20) % 2) a = 160;   /* the last minute: it pulses */
    fill(x, y, w, h, 0xFF1B1D24u, a * 200 / 256, h * 0.3f);
    /* an hourglass: two sand triangles in a frame */
    float ix = x + pad, iy = y + (h - ih) / 2;
    u32 frame = 0xFFE8D9A8u, sand = low ? 0xFFF06A50u : 0xFFF0C040u;
    fill(ix, iy, iw, ih * 0.1f, frame, a, 0); fill(ix, iy + ih * 0.9f, iw, ih * 0.1f, frame, a, 0);
    for (int k = 0; k < 8; k++) {   /* each half narrows toward the waist */
        float f = (float)k / 8, ww = iw * 0.8f * (1 - f) + iw * 0.12f, hh = ih * 0.4f / 8;
        fill(ix + (iw - ww) / 2, iy + ih * 0.1f + hh * k, ww, hh + 0.5f, k >= 4 ? sand : 0x40FFFFFFu, a, 0);
        fill(ix + (iw - ww) / 2, iy + ih * 0.9f - hh * (k + 1), ww, hh + 0.5f, sand, a, 0);
    }
    draw_text(ix + iw + pad * 0.8f, y + (h - 14 * px) / 2 - px, px, t, low ? 0xFFFF8A70u : 0xFFF6F1E4u, a);
    g_tok_bottom = y + h;
}
/* a dungeon's small keys under the hearts (the DS shows them on the map screen's
 * corner, here a smudge in the corner map): the game's own small-key icon (a sprite on
 * the map screen, found by assist.c) once per key, at a whole-number scale near the
 * hearts' size; below the hearts' rows (8 hearts a row) and the sand timer */
int g_keys_n, g_keys_obj = -1, g_keys_drawn = -100;
static void draw_keys(int a) {
    if (!g_game_ph || g_keys_n <= 0 || g_keys_obj == -1 || a <= 0) return;
    static u32 img[64 * 64]; static int iw, ih; int w, h;
    int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
    if (g_keys_obj >= 0) { if (!gpu2d_obj_image(gpu_a_on_top() ? 0 : 1, g_keys_obj, img, 64, 64, &iw, &ih)) return; }
    else if (iw <= 0) return;   /* (-2: held through a frame without the sprite: the last picture) */
    w = iw; h = ih;
    int x0 = w, x1 = -1, y0 = h, y1 = -1;   /* its opaque part */
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (img[y * w + x] >> 24) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
    if (x1 < 0) return;
    int kw = x1 - x0 + 1, kh = y1 - y0 + 1;
    float sc = floorf(g_ch / 300.0f + 0.5f); if (sc < 1) sc = 1;
    u32 pm = rd32(0x027E0FBCu); int hearts = pm >= 0x02000000u && pm < 0x02400000u ? rd16(pm) / 4 : 8, rows = hearts > 8 ? 2 : 1;
    float y = (rows * 9 + 4) * (float)g_ch / 192.0f;
    if (g_tok_bottom > 0) y = g_tok_bottom + g_ch * 0.012f;
    float x = g_ch * 0.02f;
    for (int k = 0; k < g_keys_n; k++, x += (kw + 1) * sc)
        ROLE(R2D_HUD, blit(img, w, h, x0, y0, kw, kh, x, y, kw * sc, kh * sc, a, 0, 0, 1));
    g_keys_drawn = (int)g_frames;
}
/* Spirit Tracks: the Tears of Light and small keys in a row under the hearts (assist_st.c finds the game's own sprites on
 * the map screen and hides them there while this draws them); the same whole-number scale as Phantom Hourglass's keys */
extern int g_st_cnt_e, g_st_tears[3], g_st_ntears, g_st_keys[8], g_st_nkeys, g_st_cnt_drawn, g_st_hearts_bottom;
static void draw_st_counters(int a) {
    if (g_game_ph || a <= 0 || g_st_cnt_e < 0 || (!g_st_ntears && !g_st_nkeys)) return;
    int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
    float sc = floorf(g_ch / 300.0f + 0.5f); if (sc < 1) sc = 1;
    float x = g_ch * 0.02f, y = (g_st_hearts_bottom + 3) * (float)g_ch / 192.0f;
    static u32 img[16 * 16];
    for (int k = 0; k < g_st_ntears + g_st_nkeys; k++) {
        int i = k < g_st_ntears ? g_st_tears[k] : g_st_keys[k - g_st_ntears], w, h;
        if (k == g_st_ntears && k) x += 5 * sc;   /* (a gap between the Tears and the keys) */
        if (!gpu2d_obj_image(g_st_cnt_e, i, img, 16, 16, &w, &h)) continue;
        int x0 = w, x1 = -1, y0 = h, y1 = -1;
        for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < w; xx++)
            if (img[yy * w + xx] >> 24) { if (xx < x0) x0 = xx; if (xx > x1) x1 = xx; if (yy < y0) y0 = yy; if (yy > y1) y1 = yy; }
        if (x1 < 0) continue;
        int kw = x1 - x0 + 1, kh = y1 - y0 + 1;
        ROLE(R2D_HUD, blit(img, w, h, x0, y0, kw, kh, x, y + (16 - kh) * 0.5f * sc, kw * sc, kh * sc, a, 0, 0, 1));
        x += (kw + 1) * sc;
    }
    g_st_cnt_drawn = (int)g_frames;
}
/* Spirit Tracks' place-name card ("Castle Town" on entering): a row of palette-15 sprites across the touch screen's
 * upper part (DS y ~41..73, x 16..240). The corner map and its Map / Hide labels sit in the same band, so they step
 * aside while it shows (and overlaps them), as a game's own hints give way to its title cards. */
static int place_card(int *cx0, int *cy0, int *cx1, int *cy1) {
    if (g_game_ph) return 0;
    int e = gpu_a_on_top() ? 1 : 0, n = 0, x0 = 999, x1 = -999; *cy0 = 999; *cy1 = -999;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2 || (o[5] >> 4) != 15) continue;
        int y = o[0]; if (y >= 192) y -= 256;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        if (y < 16 || y > 96) continue;
        n++; if (x < x0) x0 = x; if (x + 64 > x1) x1 = x + 64;
        if (y < *cy0) *cy0 = y; if (y + 32 > *cy1) *cy1 = y + 32;
    }
    *cx0 = x0; *cx1 = x1;
    return n >= 4 && x1 - x0 >= 120;
}
/* Item icons from the 3D models (itemicons.c): where assist.c found the DS's picture of an item (now hidden), the
 * model's picture, a little larger than the DS's (the models fill their square less tightly than pixel art); then
 * what the DS drew over the item (counts), again on top. */
#include "itemicons.h"
static void draw_item_icons(int a) {
    if (!g_icon_nhits || !g_touch_ok || a <= 0) return;
    int gpu2d_obj_wide_dx(int e, int i);
    int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
    float s = g_touch_place.s;
    for (int k = 0; k < g_icon_nhits; k++) {
        const IconHit *t = &g_icon_hits[k];
        if (t->engine != g_touch_place.engine) continue;
        int dx = g_touch_place.wide ? gpu2d_obj_wide_dx(t->engine, t->obj) : 0;
        float side = (float)(t->w > t->h ? t->w : t->h) * s * 1.3f;
        float cx = g_touch_place.x + (t->x + dx + t->w * 0.5f) * s, cy = g_touch_place.y + (t->y + t->h * 0.5f) * s;
        const u32 *px = itemicon_get(t->model, (int)ceilf(side), t->yaw, t->pitch, t->roll, t->fit);
        if (!px) continue;
        int n = itemicon_size_of(px);
        ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, cx - side * 0.5f, cy - side * 0.5f, side, side, a, 0, 0, 1));
    }
    static u32 img[64 * 64];
    for (int k = 0; k < g_icon_nover; k++) {
        const IconHit *v = &g_icon_over[k];
        int w, h;
        if (v->engine != g_touch_place.engine || !gpu2d_obj_image(v->engine, v->obj, img, 64, 64, &w, &h)) continue;
        int dx = g_touch_place.wide ? gpu2d_obj_wide_dx(v->engine, v->obj) : 0;
        ROLE(R2D_HUD, blit(img, w, h, 0, 0, w, h, g_touch_place.x + (v->x + dx) * s, g_touch_place.y + v->y * s, w * s, h * s, a, 0, 0, 1));
    }
}
/* Cinema bars (Settings > Display, off by default): in a cutscene the game letterboxes (window 0 opened as a band
 * across the screen, the DS's own bars above and below it), black bars ease in across the whole picture down to
 * 2.39:1, so the wide picture is framed like a film; they ease out with the game's. An idea from the Phantom Tracks
 * port (their cutscene bars); drawn over the 3D only (text boxes and the HUD come after). */
int g_cinema_bars;
static void cinema_bars(void) {
    static float t; static int env = -2;
    if (env == -2) env = getenv("PH_CINEMA") ? atoi(getenv("PH_CINEMA")) : -1;   /* (tests) */
    if (env >= 0) g_cinema_bars = env;
    u32 dc; memcpy(&dc, &g_io9[0], 4);
    u16 wv; memcpy(&wv, &g_io9[0x44], 2);
    int y0 = wv >> 8, y1 = wv & 0xFF;
    int cine = g_cinema_bars && (dc & 0x2000) && y0 > 8 && y1 > y0 + 40 && y1 <= 184;
    t += ((cine ? 1.0f : 0.0f) - t) * 0.12f;
    if (t < 0.01f) { t = cine ? t : 0; if (!cine) return; }
    float target = g_cw / 2.39f, bar = (g_ch - target) * 0.5f;
    if (bar <= 0) return;
    bar = floorf(bar * t);
    fill(0, 0, (float)g_cw, bar, 0xFF000000u, 256, 0);
    fill(0, (float)g_ch - bar, (float)g_cw, bar + 1, 0xFF000000u, 256, 0);
}
/* a RUB! sword clash (assist.c rub_frame): mash to rub, and how far it is won; drawn whatever the layout (the clash can
 * come in a scene the field HUD isn't drawn in) */
static void draw_rub(void) {
    float lv; int k = assist_gimmick(&lv);
    if (getenv("PH_RUBLOG") && g_frames % 20 == 0) fprintf(stderr, "[rub] draw k %d lv %.2f ctx %s\n", k, lv, g_ctx_name);
    if (k != 3) return;
    float h = g_ch * 0.07f; const char *w = "Mash to rub!";
    float pw = pill(0, 0, h, -1, G_ACTION, w, 255, 0), x = (g_cw - pw) * 0.5f, y = g_ch * 0.78f;
    pill(x, y, h, -1, G_ACTION, w, 240, 1);
    float bh = h * 0.34f, by = y + h + h * 0.18f;
    fill(x, by, pw, bh, 0xFF1B1D24u, 200, bh * 0.5f);
    if (lv > 0.01f) fill(x, by, pw * lv, bh, lv > 0.7f ? 0xFF6BD36Bu : 0xFFF0C040u, 255, bh * 0.5f);
}
static void draw_field_hud(void) {
    draw_gimmicks();
    g_tok_bottom = 0;
    draw_tok_timer();
    if (g_touch_ok) draw_item_icons(256);   /* (with the HUD's own fades: the DS's pictures it replaces have none of the port's) */
    if (g_hud_alpha && g_touch_ok) draw_keys(g_hud_alpha);
    if (g_hud_alpha && g_touch_ok) draw_st_counters(g_hud_alpha);
    if (!g_hud_alpha || !g_touch_ok) return;
    int a = g_hud_alpha;
    float h = g_ch * 0.062f, gap = h * 0.22f;
    /* beside the corner map's top-left corner (where the map is, or was) */
    float mh = mini_h(), mw = mh * 244 / 170, mx = mini_x(mw), my = mini_top();
    const char *mini = g_mini_hidden ? "Show" : "Hide";
    float w1 = pill(0, 0, h, ICON_MAP, G_MAP, "Map", a, 0), w2 = pill(0, 0, h, -1, G_MINI, mini, a, 0);
    float wmax = w1 > w2 ? w1 : w2, x = g_mini_hidden ? g_cw - g_ch * 0.025f - wmax : mx - gap - wmax;   /* hidden: into the corner */
    if (mx < g_cw * 0.5f) x = g_mini_hidden ? g_ch * 0.025f : mx + mw + gap;   /* map on the left (ST trains): buttons to its right */
    int fa = g_mini_hidden ? a : (int)(a * (g_mini_aside ? g_mini_fade : 0.35f + 0.65f * g_mini_fade));
    pill(x + wmax - w1, my, h, ICON_MAP, G_MAP, "Map", fa, 1); hit(x + wmax - w1, my, w1, h, HUD_MAP);
    pill(x + wmax - w2, my + h + gap, h, -1, G_MINI, mini, fa, 1); hit(x + wmax - w2, my + h + gap, w2, h, HUD_MINI);
    {   /* Goron Temple: the key that taps the game's Link / Gongoron button, beside that button
         * (it is drawn at the top centre: DS pixels 112..143 x 0..31 of the touch screen) */
        int gon;
        if (assist_partner_icon(&gon)) {
            float s = g_ch / 192.0f, cy = 16 * s, ph = h * 0.92f;
            pill(g_cw * 0.5f + 18 * s, cy - ph * 0.5f, ph, -1, G_PARTNER, gon ? "Link" : "Gongoron", a, 1);
        }
    }
    if (!g_game_ph) {   /* Tower of Spirits, Zelda in a Phantom: the Zelda key beside the game's own icons
                         * (bottom left of the touch screen: "Call" when she is away, the view icon under it) */
        int assist_st_zelda(int *, int *, int *, int *, int *, int *, int *, int *);
        int vx0, vy0, vx1, vy1, call, cx1, steer, viewed;
        if (assist_st_zelda(&vx0, &vy0, &vx1, &vy1, &call, &cx1, &steer, &viewed)) {
            float s = g_ch / 192.0f, ph = h * 0.92f;
            /* (steer: 0 Link has the stick, 1 Zelda has it (free move), 2 default move (her path is drawn), 3 drawing) */
            /* (default move: 2 a press arms her path, 3 drawn with the key held, 4 armed: the stick draws, 5 drawing) */
            const char *w = steer == 1 ? "Back to Link" : steer == 2 ? "Draw her path" : steer == 3 ? "Let go: she walks it" :
                            steer == 4 ? "Steer: her path" : steer == 5 ? "Let go: she walks it" : "Control Zelda";
            pill(vx1 * s + gap, (vy0 + vy1) * 0.5f * s - ph * 0.5f, ph, -1, steer >= 4 ? G_STICK : G_PARTNER, w, a, 1);
            if (call >= 0 && !viewed && (steer == 0 || steer == 2)) pill(cx1 * s + gap, call * s - ph * 0.5f, ph, -1, G_PARTNER, "Hold: call", a, 1);
        }
        int assist_st_riding(void);
        int r = assist_st_riding();
        if (r) {   /* Link aboard her shield: the game hides her icons; what the keys do, where they were */
            float ph = h * 0.92f, x = g_ch * 0.03f, y = g_ch - ph - g_ch * 0.04f;
            const char *w = r == 2 ? "Back to Link" : r == 3 ? "Draw her path" : "Move Zelda";
            float w1 = pill(x, y, ph, -1, G_PARTNER, w, a, 1);
            pill(x + w1 + gap, y, ph, -1, G_ROLL, "Hop off", a, 1);
        }
    }
    /* at sea, steering: the sailing controls down the left side */
    if (assist_sea_camera()) {
        static u64 since; static u64 last_seen;
        if (g_frames - last_seen > 30) since = g_frames;
        last_seen = g_frames;
        int words = g_frames - since < 600 || assist_sea_slow();
        static const struct { int ic, g; const char *w; } row[] = {
            {ICON_WHEEL, G_STICK, "Steer"}, {ICON_ANCHOR, G_SLASH, "Stop / Go"}, {ICON_CANNON, G_ACTION, "Cannon"},
            {ICON_JUMP, G_ROLL, "Jump"}, {ICON_CAMERA, G_CAM, "Camera"}, {ICON_CANNON, G_IBAR, "Hold: aim"}},
          aimrow[] = {   /* (the crosshair held: assist.c sea_frame) */
            {ICON_CANNON, G_STICK, "Aim"}, {ICON_CANNON, G_ACTION, "Fire"}, {ICON_JUMP, G_ROLL, "Jump"}, {ICON_CAMERA, G_CAM, "Camera"}};
        float rh = g_ch * 0.058f, y = g_ch * 0.17f;
        int assist_sea_boss(void), boss = assist_sea_boss();   /* (the Massive Eye's fight: the engine is soaked, the cannon is all there is) */
        int assist_sea_aiming(float *x, float *y), aiming = !boss && assist_sea_aiming(NULL, NULL);
        extern int g_sea_aim_mode;
        int nrow = aiming ? 4 : g_sea_aim_mode ? 6 : 5;
        for (int i = 0; i < nrow; i++) {
            int ic = aiming ? aimrow[i].ic : row[i].ic, gl = aiming ? aimrow[i].g : row[i].g;
            const char *w = aiming ? aimrow[i].w : row[i].w;
            if (boss && ic != ICON_CANNON) continue;
            if (boss && i == 5) continue;
            pill(g_ch * 0.02f, y, rh, ic, gl, words || boss || aiming ? (boss ? "Cannon: the nearest eye" : w) : NULL, a * 7 / 8, 1);
            y += rh + rh * 0.22f;
        }
    }
}
/* a click on the port's HUD (canvas pixels): done here, not passed to the game */
int single_click(float cx, float cy) {
    for (int i = 0; i < g_nhit; i++) {
        const HudHit *t = &g_hit[i];
        if (cx < t->x || cx >= t->x + t->w || cy < t->y || cy >= t->y + t->h) continue;
        if (t->what == HUD_MINI) g_mini_hidden ^= 1;
        else if (t->what == HUD_MAP) g_hud_press = 8;
        else if (t->what == HUD_SETTINGS) g_settings_req = 1;
        else if (t->what >= HUD_SHIP) assist_yard_click(t->what - HUD_SHIP);
        else if (t->what >= HUD_TRAIN) assist_train_click(t->what - HUD_TRAIN);
        else if (t->what >= HUD_SHOP) assist_shop_click(t->what - HUD_SHOP);
        else if (t->what >= HUD_FROG && t->what < HUD_FROG + 8) assist_frog_click(t->what - HUD_FROG);
        else if (t->what == HUD_FROG + 9) assist_frog_click(-1);
        return 1;
    }
    return 0;
}
int single_hud_keys(void) { return g_hud_press > 0 ? 1 << 7 : 0; }
void single_hud_map(void) { g_hud_press = 8; }   /* as a click on the Map button (selftest.c) */   /* D-pad down: the map, on foot and at sea */

/* ONE CAMERA: the whole scene from one camera (gpu3d.c), the newest picture (each
 * frame's render is the whole view now), at high resolution when there is one; the
 * game's text boxes from either screen at reading size, and the HUD as in play */
int g_one_camera = 1;   /* 0 two halves, 1 one camera, 2 seam camera; the frontend sets it from settings (PH 1, ST 2) */
static int g_seam_cam;   /* this frame: the seam camera */
static int g_seam_k = 0;   /* the screen whose list it draws (0 upper: view moved down; 1 lower: moved up). The upper:
                            * Spirit Tracks poses a big boss per screen (Stagnox), and the upper screen's pose is the one
                            * that reads right from further away */
static float g_union_params[3] = {2, 2, 1};
/* the seam camera's framing outside the opening: scale 2 centred on the seam takes in exactly what both screens
 * showed (the opening's flight keeps 1.5); the harness's "seam S CY K" sets it (K -1: the scene's own choice) */
float g_seam_scale = 2.0f, g_seam_cy = 1.0f; int g_seam_force_k = -1;
static u32 *g_ocbuf; static size_t g_ocn;
static const u32 *text_box_of(const u32 *img, int *w, int *h) {
    int x0 = 256, y0 = 192, x1 = -1, y1 = -1;
    for (int y = 0; y < 192; y += 2) for (int x = 0; x < 256; x += 2)
        if (img[y * 256 + x] >> 24) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
    if (x1 < 0 || x1 - x0 < 120 || y1 - y0 < 24 || y1 - y0 > 110) return NULL;
    return message_box(img, w, h);
}
/* one screen's 3D shot as the whole picture (the opening at sea, the title): the
 * high-resolution render when the latest render was that screen's, else the DS-size one */
/* THE SPIRIT FLUTE (Spirit Tracks): the upper screen is the picture here (engine A's: the 3D of Link playing and the row of
 * pipes in 2D), shown as the field is, at the canvas's height and as wide as the 3D was drawn (widescreen), the 3D at the
 * high resolution chosen. The single-screen pass doesn't draw a wide picture of the upper screen, so it is put together
 * here: the 3D engine's latest picture, then engine A's 2D layers (a layer job at the wide width) over it. */
static void place_flute(int touch) {
    extern u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX]; extern u16 g_3d_wide[192][WIDE_WMAX];
    extern int g_3d_hd_w[2], g_3d_hd_s[2], g_3d_hd_ext[2], g_hd_back, g_hd_front, g_3d_wide_ext; extern u64 g_hd_used;
    g_hd_used = g_frames;   /* (keep the high-resolution 3D rendered) */
    gpu3d_hd_need();
    float s = (float)g_ch / 192.0f;
    int hb = g_3d_hd_s[g_hd_back] >= 2 ? g_hd_back : g_hd_front, S = g_3d_hd_s[hb], w;
    if (S >= 2 && g_3d_hd_w[hb] >= 256 * S) {
        int hw = g_3d_hd_w[hb], hh = 192 * S; w = hw / S;
        size_t n = (size_t)hw * hh;
        if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
        if (!g_ocbuf) return;
        for (int y = 0; y < hh; y++) {
            const u16 *r = g_3d_hd[hb][y]; u32 *o = g_ocbuf + (size_t)y * hw;
            for (int x = 0; x < hw; x++) o[x] = (r[x] & 0x8000) ? rgb555(r[x]) : 0xFF000000u;
        }
        main_layer(g_ocbuf, hw, hh, (g_cw - w * s) * 0.5f, 0, w * s, (float)g_ch);
    } else {   /* (no high-resolution 3D: the DS-sized one, as wide as it was drawn) */
        w = 256 + 2 * g_3d_wide_ext; if (w > WIDE_WMAX) w = WIDE_WMAX;
        size_t n = (size_t)w * 192;
        if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
        if (!g_ocbuf) return;
        for (int y = 0; y < 192; y++) for (int x = 0; x < w; x++) { u16 c = g_3d_wide[y][x]; g_ocbuf[(size_t)y * w + x] = (c & 0x8000) ? rgb555(c) : 0xFF000000u; }
        main_layer(g_ocbuf, w, 192, (g_cw - w * s) * 0.5f, 0, w * s, (float)g_ch);
    }
    int jw = job_width(g_job_flute);
    if (jw >= 256) ROLE(R2D_UI, blit(g_job_flute, jw, 192, 0, 0, jw, 192, (g_cw - jw * s) * 0.5f, 0, jw * s, (float)g_ch, 256, 0, 0, 1));
    g_touch_place = (Placed){(g_cw - w * s) * 0.5f, 0, s, w, 192, touch, w > 256};   /* (the pointer slides the pipes: the touch screen's touches) */
    g_touch_ok = 1;
    /* The touch screen's text box (nightly 7, the Lokomo duets: "I'm going to start by teaching you how to play the
     * Spirit Flute" and the rest of the lesson are on the touch screen, which this view leaves out: the lesson wasn't
     * shown at all). Drawn at the foot of the picture as other views draw that screen's box, from the box's own sprites
     * (assist_st_touch_msgbox; Action taps it there to turn the page) */
    {   int r[4]; int assist_st_touch_msgbox(int r[4]);
        if (!g_game_ph && assist_st_touch_msgbox(r)) {
            static u32 tmp[256 * 192];
            for (int eng = 0; eng < 2; eng++) {
                const u32 *im = g_s2d[eng][1]; int lit = 0;
                memset(tmp, 0, sizeof tmp);
                for (int y = r[1]; y < r[3]; y++) for (int x = r[0]; x < r[2]; x++) { tmp[y * 256 + x] = im[y * 256 + x]; lit += (im[y * 256 + x] >> 24) != 0; }
                if (lit < (r[2] - r[0]) * (r[3] - r[1]) / 2) continue;
                int bw, bh; const u32 *box = message_box(tmp, &bw, &bh);
                if (!box) continue;
                float bs = (float)g_ch / 192.0f * 0.8f;
                if (bw * bs > g_cw * 0.62f) bs = g_cw * 0.62f / bw;
                ROLE(R2D_UI, blit(box, bw, bh, 0, 0, bw, bh, (g_cw - bw * bs) * 0.5f, g_ch * 0.96f - bh * bs, bw * bs, bh * bs, 250, 0, 0, 1));
                break;
            }
        }
    }
}
/* Screen k's high-resolution 3D as the main picture without leaving the graphics card (Crayk's fight: both
 * screens 3D in turn). The same buffer place_view picks, put through the card's composition with every pixel
 * marked "3D, nothing over it" (kind 1), so it shows the 3D alone, as place_view does. place_view read the
 * picture back from the card, converted it and sent it back every frame: at 8x, 25 ms a frame (reported as
 * lag). 0: not on the card (the software renderer, no window on the card): place_view then. */
static int pov_card(int k, float ox, float oy, float dw, float dh) {
    int glshow_active(void);
    int glshow_hd_compose(int slot, const u32 *lo, int W, int ext, const u8 *mk, const u8 *bl, int *w, int *h, int *scale);
    extern int g_3d_hd_card[2], g_3d_hd_w[2], g_3d_hd_s[2], g_hd_back, g_hd_front; extern u64 g_hd_used;
    if (!g_split_ok || g_mainl.on || !glshow_active()) return 0;
    g_hd_used = g_frames;   /* (keep it rendered) */
    int w = g_s3d_w[k], other = k ^ 1;
    if (w < 256 || w > 448) return 0;
    int latest = g_s3d_frame[other] == ~0ull || g_s3d_frame[k] >= g_s3d_frame[other];
    /* (a picture left on the card has no size here until something reads it back: g_3d_hd_s stays 0, so
     * "drawn on the card" is the test; glshow_hd_compose checks its size and widening itself) */
    /* (on the card the picture this frame shows is in the front buffer, as the field's composition uses it,
     * gpu2d_hd_gl; the one before is in the back buffer) */
    int prev = !latest && g_s3d_frame[k] != ~0ull && g_s3d_frame[other] - g_s3d_frame[k] <= 2 && g_3d_hd_card[g_hd_back];
    if (!latest && !prev) return 0;
    int hb = prev ? g_hd_back : g_hd_front;
    if (!g_3d_hd_card[hb]) return 0;
    (void)g_3d_hd_w; (void)g_3d_hd_s;
    static u8 mk[448 * 192 * 4], bl[448 * 192 * 4]; static u32 lo[448 * 192]; static int made;
    if (!made) { for (int i = 0; i < 448 * 192; i++) mk[i * 4] = 1; made = 1; }
    int pw, ph, ps;
    if (!glshow_hd_compose(hb, lo, w, (w - 256) / 2, mk, bl, &pw, &ph, &ps)) return 0;
    g_mainl.px = NULL; g_mainl.w = pw; g_mainl.h = ph; g_mainl.x = ox; g_mainl.y = oy; g_mainl.dw = dw; g_mainl.dh = dh;
    g_mainl.on = 1; g_mainl.gl = 1; g_mainl.soft = 0;
    return 1;
}
static void place_view_at(int k, int pov, float ox, float oy, float dw, float dh);
static void place_view(int k, float ox, float oy, float dw, float dh) { place_view_at(k, 0, ox, oy, dw, dh); }
/* pov: the buffers as Crayk's fight has them (the picture this frame shows in the front buffer, the one
 * before in the back one: the other way round showed each screen's picture in the other's place) */
static void place_view_at(int k, int pov, float ox, float oy, float dw, float dh) {
    int w = g_s3d_w[k];
    extern u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX];
    extern int g_3d_hd_w[2], g_3d_hd_s[2], g_hd_back, g_hd_front; extern u64 g_hd_used;
    g_hd_used = g_frames;   /* (keep it rendered) */
    int other = k ^ 1, latest = g_s3d_frame[other] == ~0ull || g_s3d_frame[k] >= g_s3d_frame[other];
    /* with 3D on both screens the game draws them in turn: on the other screen's frames this screen's high-resolution
     * picture is the one before (the front buffer), not the DS-sized one. Fishing showed the DS-sized picture on every
     * other frame, which read as a lower resolution than the rest of the game (reported) */
    int prev = !latest && g_s3d_frame[k] != ~0ull && g_s3d_frame[other] - g_s3d_frame[k] <= 2 && g_3d_hd_s[pov ? g_hd_back : g_hd_front] >= 2;
    if (latest || prev) {
        gpu3d_hd_need();   /* (... and brought back to memory) */
        int hb = prev ? g_hd_front : g_3d_hd_s[g_hd_back] >= 2 ? g_hd_back : g_hd_front;
        if (pov) hb = prev ? g_hd_back : g_hd_front;
        int S = g_3d_hd_s[hb];
        if (getenv("PH_VIEWLOG")) fprintf(stderr, "[view] f%llu k %d S %d hw %d w %d\n", (unsigned long long)g_frames, k, S, g_3d_hd_w[hb], w);
        if (S >= 2 && g_3d_hd_w[hb] == w * S) {
            int hw = w * S, hh = 192 * S;
            size_t n = (size_t)hw * hh;
            if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
            if (g_ocbuf) {
                for (int y = 0; y < hh; y++) {
                    const u16 *r = g_3d_hd[hb][y]; u32 *o = g_ocbuf + (size_t)y * hw;
                    for (int x = 0; x < hw; x++) o[x] = (r[x] & 0x8000) ? rgb555(r[x]) : 0xFF000000u;
                }
                main_layer(g_ocbuf, hw, hh, ox, oy, dw, dh);
                return;
            }
        }
    }
    main_layer(g_s3d[k], w, 192, ox, oy, dw, dh);
}
/* THE SALVAGE ARM (sea_salvage): the game draws the dive on both screens in turn from one camera, and parts of the
 * scene (the lit water above the arm) only on every other picture: on the DS's two screens the eye mixes the two
 * into a half-lit sea. One camera, or one screen's pictures, showed them one after the other: the sea flashed light
 * and dark every frame (reported, "flickering textures"). Here the two latest pictures (high resolution when they
 * are, the same size) are mixed half and half, which is what the DS shows to the eye. */
static void place_blend_view(float ox, float oy, float dw, float dh) {
    extern u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX];
    extern int g_3d_hd_w[2], g_3d_hd_s[2], g_hd_back, g_hd_front; extern u64 g_hd_used;
    g_hd_used = g_frames;
    gpu3d_hd_need();
    int a = g_hd_back, b = g_hd_front, S = g_3d_hd_s[a];
    if (S >= 2 && g_3d_hd_s[b] == S && g_3d_hd_w[a] == g_3d_hd_w[b]) {
        int hw = g_3d_hd_w[a], hh = 192 * S;
        size_t n = (size_t)hw * hh;
        if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
        if (g_ocbuf) {
            for (int y = 0; y < hh; y++) {
                const u16 *r = g_3d_hd[a][y], *q = g_3d_hd[b][y]; u32 *o = g_ocbuf + (size_t)y * hw;
                for (int x = 0; x < hw; x++) {
                    u32 c1 = (r[x] & 0x8000) ? rgb555(r[x]) : 0xFF000000u, c2 = (q[x] & 0x8000) ? rgb555(q[x]) : 0xFF000000u;
                    o[x] = 0xFF000000u | (((c1 & 0xFEFEFEu) >> 1) + ((c2 & 0xFEFEFEu) >> 1));
                }
            }
            main_layer(g_ocbuf, hw, hh, ox, oy, dw, dh);
            return;
        }
    }
    int w = g_s3d_w[1];
    if (g_s3d_w[0] == w) {   /* (DS-sized pictures: the two screens' own) */
        size_t n = (size_t)w * 192;
        if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
        if (g_ocbuf) {
            for (size_t i = 0; i < n; i++) g_ocbuf[i] = 0xFF000000u | (((g_s3d[0][i] & 0xFEFEFEu) >> 1) + ((g_s3d[1][i] & 0xFEFEFEu) >> 1));
            main_layer(g_ocbuf, w, 192, ox, oy, dw, dh);
            return;
        }
    }
    main_layer(g_s3d[1], w, 192, ox, oy, dw, dh);
}
/* Remarks over the map (Spirit Tracks: Zelda on the train, "Watch out!", "Oof!"; Phantom
 * Hourglass: Linebeck at sea, "Course set! Let's go!", "Enemy sighted!"): on the DS a pale,
 * see-through box across the bottom of the upper screen, over the map. In the corner map it
 * would be a smudge, so while it is up it is shown on its own, readable: ST at the top of the
 * view under the hearts, PH at the bottom centre (playtest: more room there at sea; the top
 * has the hearts, the sailing panel and the chart). Found by colour: the box's rows are
 * near-white, the map's never are. */
static u32 g_remark[256 * 56];
int g_remark_shown;   /* (test: the frame a remark was last drawn) */
int g_remark_text;    /* (test: 1 when it was drawn from the game's text, 0 when cut from the picture) */
/* PH: the remark drawn again from its text, in the game's dialogue font at the port's size,
 * crisp at any window size. The line is the one the game last looked up in sea.bmg
 * (dialogue_recent; Linebeck's remarks are messages 136-164), checked against the words on
 * the DS screen by their width so a stale lookup is never shown. Colour codes: 0 the ink,
 * any other red (the DS shows "Leap" in "Hazard ahead! Leap it!" red). */
static int remark_seg(float x, float y, float px, const char *line, int draw) {
    char buf[256]; int n = 0; u32 col = 0xFF2A241Au; float pen = 0;
    for (const char *q = line;; q++) {
        if (*q == 1 || !*q || *q == '\n' || n == (int)sizeof buf - 1) {
            buf[n] = 0;
            if (n) pen += draw ? draw_text(x + pen, y, px, buf, col, 256) : text_width(buf, px);
            n = 0;
            if (*q == 1 && q[1]) { col = q[1] == '0' ? 0xFF2A241Au : 0xFFC8281Eu; q++; continue; }
            if (!*q || *q == '\n') break;
        }
        buf[n++] = *q;
    }
    return (int)ceilf(pen);
}
/* once a remark is drawn from its text, the DS's own box (sprites on the top screen) is
 * hidden from the corner map while it stays up (assist.c): g_remark_latch holds the
 * lookup it was matched to; a new lookup lets one frame through to be checked again */
int g_remark_latch; u64 g_remark_latch_at;
/* the file the remark comes from: PH sea.bmg; ST any file (Zelda on the train, a call from off screen in a
 * village: "Heeeeeey! Link! Over here!"), tried from the latest lookup back, matched by the words' width */
const char *g_remark_fname = "sea";
const char *g_remark_force_file;   /* (test: remarkforce FILE N) */
static const char *remark_file(void) { return g_remark_fname; }
/* A message's pages: a blank line starts a page, and a page holds at most three lines (the
 * game's own paging, tools/dialogue/bmg.py pages()). The remark shows one page at a time, the
 * one the DS's bubble holds now. */
typedef struct { const char *ln[3]; int nl, w; } RPage;
static int remark_pages(const char *t, RPage *pg, int max) {
    int np = 0;
    const char *q = t;
    while (*q && np < max) {
        RPage *p = &pg[np]; p->nl = 0; p->w = 0;
        while (*q && p->nl < 3) {
            if (*q == '\n') { q++; if (p->nl) break; continue; }   /* (a blank line: the page ends) */
            p->ln[p->nl++] = q;
            const char *e = strchr(q, '\n');
            int w = remark_seg(0, 0, 1.0f, q, 0); if (w > p->w) p->w = w;
            q = e ? e + 1 : q + strlen(q);
            if (e && e[1] == '\n') break;
        }
        if (p->nl) np++;
    }
    return np;
}
/* the DS bubble's words as the game draws them now (its sprites, hidden or not: palette 15,
 * priority 0, on the top screen's lower part): their width in DS pixels and number of lines */
/* The DS bubble's words (palette 15, priority 0 sprites on the upper screen): their ink's width and
 * line count, read from the sprites even while the port hides them. Phantom Hourglass's bubbles sit in
 * the screen's lower third; Spirit Tracks puts a bubble wherever its speaker is on the map (the castle's
 * guards, a call from across the village), so there it is looked for over the whole screen. */
static int remark_box_words(int *w, int *lines) {
    int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
    static u8 rows[80]; static u32 img[64 * 64];
    int e = gpu_a_on_top() ? 0 : 1, x0 = 999, x1 = -1, ytop = 999, miny = g_game_ph ? 120 : -64;
    memset(rows, 0, sizeof rows);
    for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int a0 = o[0] | o[1] << 8, a1 = o[2] | o[3] << 8, a2 = o[4] | o[5] << 8;
        if (!(a0 & 0x100) && (a0 & 0x200)) continue;
        int y = a0 & 0xFF; if (y >= 192) y -= 256;
        if ((a2 >> 12) != 15 || ((a2 >> 10) & 3) != 0 || y < miny) continue;
        if (!pass) { if (y < ytop) ytop = y; continue; }   /* (first the words' top) */
        int sw, sh;
        if (!gpu2d_obj_image(e, i, img, 64, 64, &sw, &sh)) continue;
        int x = a1 & 0x1FF; if (x >= 256) x -= 512;
        int base = g_game_ph ? 120 : ytop;
        for (int yy = 0; yy < sh; yy++) for (int xx = 0; xx < sw; xx++) {
            if (!(img[yy * sw + xx] >> 24)) continue;
            int X = x + xx, Y = y + yy - base;
            if (X < (g_game_ph ? 14 : 0) || X > (g_game_ph ? 241 : 255) || Y < 0 || Y >= 80) continue;
            rows[Y] = 1; if (X < x0) x0 = X; if (X > x1) x1 = X;
        }
    }
    if (x1 < 0) return 0;
    int n = 0;
    for (int y = 0; y < 80; ) {
        if (!rows[y]) { y++; continue; }
        int a = y; while (y < 80 && (rows[y] || (y + 1 < 80 && rows[y + 1]) || (y + 2 < 80 && rows[y + 2]))) y++;   /* (gaps of 2 inside a line) */
        if (y - a >= 4) n++;
    }
    *w = x1 - x0 + 1; *lines = n;
    return 1;
}
/* Spirit Tracks: the bubble's box (palette 14 sprites at priority 0-1 around the words), for cutting the
 * words from the picture when no message text matches them */
static int remark_box_rect(int *bx0, int *by0, int *bx1, int *by1) {
    int gpu2d_obj_tight(int e, int i, int *x0, int *y0, int *x1, int *y1);
    int e = gpu_a_on_top() ? 0 : 1, n = 0; *bx0 = *by0 = 999; *bx1 = *by1 = -999;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int a0 = o[0] | o[1] << 8, a1 = o[2] | o[3] << 8, a2 = o[4] | o[5] << 8;
        if (!(a0 & 0x100) && (a0 & 0x200)) continue;
        if ((a2 >> 12) != 14 || ((a2 >> 10) & 3) > 1) continue;
        int tx0, ty0, tx1, ty1;
        if (!gpu2d_obj_tight(e, i, &tx0, &ty0, &tx1, &ty1)) continue;
        int x = a1 & 0x1FF; if (x >= 256) x -= 512;
        int y = a0 & 0xFF; if (y >= 192) y -= 256;
        if (x + tx0 < *bx0) *bx0 = x + tx0; if (y + ty0 < *by0) *by0 = y + ty0;
        if (x + tx1 > *bx1) *bx1 = x + tx1; if (y + ty1 > *by1) *by1 = y + ty1; n++;
    }
    if (*by0 < 0) *by0 = 0; if (*by1 > 192) *by1 = 192;
    return n && *by1 - *by0 >= 14 && *bx1 - *bx0 >= 24;
}
static int remark_page_match(const RPage *pg, int np, int ink_w, int lines, int cur) {
    int best = -1, bd = 1 << 30;
    for (int i = 0; i < np; i++) {
        int d = abs(ink_w - pg[i].w);
        if (d > 6 + pg[i].w / 6) continue;
        if (lines > 0 && lines != pg[i].nl) d += 40;
        if (i == cur) d -= 1;   /* (a tie keeps the page shown) */
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}
static int remark_text(int ink_w) {
    static char t[512];
    static int page;   /* the page shown (latched) */
    extern int g_recent_force;
    RPage pg[12]; int np = 0, m = -1, sel = -1;
    /* (both games: the message may come from any file, tried from the latest lookup back; PH's
     * remarks were sea.bmg 136-164 only, so longer lines of Linebeck's and calls on islands, such
     * as Romanos's, stayed in the corner map or were cut from the picture, three lines at most) */
    for (int k = 0; k < (ink_w < 0 ? 1 : 6); k++) {
        if (ink_w >= 0) {
            const char *dialogue_st_recent_file(int k, int max_age), *dialogue_ph_recent_file(int k, int max_age);
            extern const char *g_remark_force_file;
            const char *f = g_recent_force >= 0 ? (g_remark_force_file ? g_remark_force_file : g_game_ph ? "sea" : "st:train")
                          : g_game_ph ? dialogue_ph_recent_file(k, 600) : dialogue_st_recent_file(k, 600);
            if (!f) return 0;
            g_remark_fname = f;
        }
        m = dialogue_recent(remark_file(), 600, t, sizeof t);
        if (m < 0) { if (ink_w < 0) return 0; continue; }
        if (!t[0]) continue;
        np = remark_pages(t, pg, 12);
        if (!np) continue;
        if (g_recent_force >= 0) { sel = page < np ? page : 0; break; }
        if (ink_w < 0) {   /* latched: the page the bubble holds now (it is hidden, its sprites are still there) */
            int bw, bl;
            sel = page < np ? page : 0;
            if (np > 1 && remark_box_words(&bw, &bl)) { int s2 = remark_page_match(pg, np, bw, bl, sel); if (s2 >= 0) sel = s2; }
            break;
        }
        int bw = -1, bl = 0;
        remark_box_words(&bw, &bl);
        sel = remark_page_match(pg, np, ink_w, bl, -1);
        if (sel >= 0) break;
    }
    if (sel < 0 || sel >= np) return 0;
    page = sel;
    const char **ln = pg[sel].ln; int nl = pg[sel].nl;
    if (getenv("PH_REMARKLOG")) { int bw = -1, bl = -1; remark_box_words(&bw, &bl);
        fprintf(stderr, "[remark] f%llu msg %d ink %d page %d/%d w %d lines %d | box words %d x %d lines\n", (unsigned long long)g_frames, m, ink_w, sel, np, pg[sel].w, nl, bw, bl); }
    float px = g_ch * 2.6f / 900.0f; if (px < 1) px = 1;
    float lh = 16.0f * snap_px(px), pad = 0.55f * lh, w = 0;
    for (int i = 0; i < nl; i++) { float lw = (float)remark_seg(0, 0, px, ln[i], 0); if (lw > w) w = lw; }
    w += 2 * pad; float hh = nl * lh + 1.1f * pad;
    /* PH at the bottom centre (more room there at sea); ST at the top centre, in the sky over the line
     * (the bottom holds the train's nose, cannon and Route / Menu) */
    float x = (g_cw - w) * 0.5f, y = g_game_ph ? g_ch * 0.965f - hh : g_ch * 0.035f;
    fill(x + px, y + px * 2, w, hh, 0xFF10140Cu, 90, hh * 0.3f > lh * 0.6f ? lh * 0.6f : hh * 0.3f);   /* (its shadow) */
    fill(x, y, w, hh, 0xFFF3F0E2u, 240, hh * 0.3f > lh * 0.6f ? lh * 0.6f : hh * 0.3f);
    for (int i = 0; i < nl; i++) {
        float lw = (float)remark_seg(0, 0, px, ln[i], 0);
        remark_seg(x + (w - lw) * 0.5f, y + pad * 0.55f + i * lh, px, ln[i], 1);
    }
    g_remark_shown = (int)g_frames; g_remark_text = 1;
    if (ink_w >= 0 && g_recent_force < 0) { g_remark_latch = 1; g_remark_latch_at = dialogue_recent_frame(remark_file()); }
    return 1;
}
static void top_remark(const u32 *top) {
    { extern int g_recent_force;   /* (test: remarkforce FILE N draws that message as the caption) */
      if (g_recent_force >= 0 && !g_game_ph && g_remark_force_file) { g_remark_fname = g_remark_force_file; remark_text(-1); return; } }
    if (g_game_ph && !course_is("sea") && !course_is("boss_last2")) {   /* PH on islands: only with the DS bubble's words up (its sprites) */
        int bw, bl;
        if (!remark_box_words(&bw, &bl)) { g_remark_latch = 0; return; }
    }
    if (g_remark_latch && remark_text(-1)) return;   /* (its box is hidden: drawn from the text it was matched to) */
    int y0 = -1, y1 = -1;
    if (!g_game_ph) {   /* ST: a bubble anywhere on the upper screen, measured from its sprites */
        int bw, bl, bx0, by0, bx1, by1;
        if (remark_box_words(&bw, &bl) && remark_text(bw)) return;
        if (remark_box_rect(&bx0, &by0, &bx1, &by1) && (by0 < 140 || by1 > 192)) { y0 = by0 + 2; y1 = by1 - 3; }
    }
    if (y0 < 0) for (int y = 140; y < 192; y++) {
        int wht = 0;
        for (int x = 8; x < 248; x += 2) {
            u32 c = top[y * 256 + x]; int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
            if (r > 185 && g > 185 && b > 170) wht++;
        }
        if (wht * 100 >= 120 * 55) { if (y0 < 0) y0 = y; y1 = y; }
    }
    if (y0 < 0 || y1 - y0 < 14) return;
    /* the words alone (dark on the pale box; the map shows through the box only pale) */
    int h = y1 - y0 + 1; if (h > 56) h = 56;
    int tx0 = 256, tx1 = -1, ty0 = 56, ty1 = -1;
    for (int y = 0; y < h; y++) for (int x = 0; x < 256; x++) {
        u32 c = top[(y0 + y) * 256 + x]; int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255, l = r + g + b;
        int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        int red = r > 150 && g < 110 && b < 110 && r - g > 70;   /* a word in red (PH: "Hazard ahead! Leap it!") */
        int inside = x > (g_game_ph ? 19 : 14) && x < 242 && y > 2 && y < h - 3;   /* (PH's lines start at x 24, the chart's marks show through left of it) */
        int ink = ((l < 210 && mx - mn < 48) || red) && inside;   /* (dark and grey: the letters, not the box's edge or the map) */
        g_remark[y * 256 + x] = ink ? (c | 0xFF000000u) : 0;
        if (g_game_ph && !ink && !red && inside && l < 560 && mx - mn < 40) {   /* PH: the letters' grey edges too, as ink
                                                                                   * with partial cover (dropping them thinned the letters) */
            int a = (690 - l) * 255 / 480; if (a > 255) a = 255;
            g_remark[y * 256 + x] = (u32)a << 24 | 0x2A241Au;
            continue;   /* (the edges don't widen the line's extent) */
        }
        if (ink) { if (x < tx0) tx0 = x; if (x > tx1) tx1 = x; if (y < ty0) ty0 = y; if (y > ty1) ty1 = y; }
    }
    if (tx1 < 0 || tx1 - tx0 < 4) return;
    {   /* the words only: the widest run of ink columns whose gaps stay under 12 pixels (word spaces are narrower)
         * (a map icon showing through the box at its edge is not part of the line) */
        int col[256] = {0};
        for (int y = 0; y < h; y++) for (int x = tx0; x <= tx1; x++) if (g_remark[y * 256 + x]) col[x]++;
        int best0 = tx0, best1 = tx0, run0 = -1, last = -100, bestn = -1, n = 0;
        for (int x = tx0; x <= tx1 + 1; x++) {
            int ink = x <= tx1 && col[x];
            if (ink && x - last > 12) { run0 = x; n = 0; }
            if (ink) { last = x; n += col[x]; if (n > bestn) { bestn = n; best0 = run0; best1 = x; } }
        }
        for (int y = 0; y < h; y++) for (int x = tx0; x <= tx1; x++) if (x < best0 || x > best1) g_remark[y * 256 + x] = 0;
        tx0 = best0; tx1 = best1; ty0 = 56; ty1 = -1;
        for (int y = 0; y < h; y++) for (int x = tx0; x <= tx1; x++) if (g_remark[y * 256 + x]) { if (y < ty0) ty0 = y; if (y > ty1) ty1 = y; }
        if (ty1 < 0) return;
    }
    if (remark_text(tx1 - tx0 + 1)) return;
    if (g_game_ph && !course_is("sea") && !course_is("boss_last2")) return;   /* (PH on islands: only a line matched to its text) */
    int st = (int)lroundf(g_ch / 320.0f); if (st < 1) st = 1;
    float pad = 7.0f * st, w = (tx1 - tx0 + 1) * st + 2 * pad, hh = (ty1 - ty0 + 1) * st + 2 * pad * 0.8f;
    float x = (g_cw - w) * 0.5f, y = g_game_ph ? g_ch * 0.965f - hh : g_ch * 0.035f;
    g_remark_shown = (int)g_frames; g_remark_text = 0;
    fill(x + st, y + st * 2, w, hh, 0xFF10140Cu, 90, hh * 0.3f);          /* (its shadow) */
    fill(x, y, w, hh, 0xFFF3F0E2u, 240, hh * 0.3f);
    ROLE(R2D_UI, blit(g_remark, 256, 56, tx0, ty0, tx1 - tx0 + 1, ty1 - ty0 + 1, x + pad, y + pad * 0.8f, (tx1 - tx0 + 1) * st, (ty1 - ty0 + 1) * st, 256, 0, 0, 1));
}

/* THE STORYBOOK (Spirit Tracks' stained-glass narration: the intro, ...): on the DS the
 * picture is 3D on the touch screen and the narration is white text alone on the black
 * upper screen. Here it reads like a picture book: the window large at the top, the words
 * under it in a caption band of their own, at a whole-number scale so the letters stay
 * sharp, never over the art. The DS centres the lines around y 100, so a fixed band of
 * the upper screen (rows 64..144) keeps them steady as they type out. */
static u32 g_cap[256 * 80];
static u64 g_sts_plate;   /* the last frame the storybook's framed plate showed */
static int st_story(int a_top) {
    if (g_game_ph || game_mode() != 2) { g_sts_plate = 0; return 0; }
    /* no HUD on the touch screen (in play there is always the Menu button) */
    int e = a_top ? 1 : 0, vis = 0;
    u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
    if (dc & 0x1000) for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2) continue;   /* hidden */
        int y = o[0]; if (y >= 192 && y < 224) continue;
        vis++;
    }
    if (vis) { g_sts_plate = 0; return 0; }
    /* ... and the picture is a framed plate on black: a cutscene between lines of talk has no
     * sprites either, but its 3D runs to the screen's edges (taking it for the storybook made
     * the view shrink and grow with every line) */
    int w; const u32 *img = touch_picture(0, &w);
    if (!img || w < 64) return 0;
    int lit = 0, n = 0;
    for (int y = 8; y < 184; y += 8)
        for (int k = 0; k < 2; k++) {
            int x0 = k ? w - w / 12 : 0, x1 = k ? w : w / 12;
            for (int x = x0; x < x1; x += 3) {
                u32 c = img[y * w + x]; n++;
                if ((int)((c >> 16) & 255) + (int)((c >> 8) & 255) + (int)(c & 255) > 36) lit++;
            }
        }
    if (lit * 50 < n) { g_sts_plate = g_frames; return 1; }   /* (under 2% lit: the black round the plate) */
    /* Between pages the camera pans along the stained glass to the next picture, and for
     * about 70 frames the glass fills the touch screen. That is still the storybook: the pan
     * plays in the picture's window (taken for a cutscene, the picture filled the whole screen
     * for a moment and went back). It ends when the camera pulls back from the window into
     * the room, a letterboxed cutscene. */
    u32 dc_a; memcpy(&dc_a, &g_io9[0], 4);
    u16 wv; memcpy(&wv, &g_io9[0x44], 2);
    int cine = (dc_a & 0x2000) && ((wv >> 8) > 8 || ((wv & 0xFF) < 184 && (wv & 0xFF) > (wv >> 8)));
    if (cine) g_sts_plate = 0;
    return g_sts_plate && g_frames - g_sts_plate < 150;
}
/* Phantom Hourglass's opening (Niko's picture story): the pictures on the touch screen, the
 * narration typing out in white on the black upper screen (rows 77..126). Over the picture
 * the words came and went with the length of the line (a short one didn't read as a text
 * box) and sat on the art in thin letters, and the picture's widescreen sides showed the
 * room the picture board is set up in. So it reads as Spirit Tracks' storybook does: the
 * picture alone, the words in their own band under it. Only plain words on black (a
 * talk box is a solid panel), and through the short pauses between pages. */
static u64 g_phs_text;
static int ph_story(const u32 *img) {
    if (!course_is("demo_op")) { g_phs_text = 0; return 0; }
    int n = 0, x0 = 256, y0 = 192, x1 = -1, y1 = -1;
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) {
        if (is_dark(img[y * 256 + x])) continue;
        n++; if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
    }
    if (!n) {   /* between pages (about 90 frames, the next picture sliding in): still the story while the
                 * picture fills the screen; when the camera pulls back from it, the scene after it begins */
        if (!g_phs_text || g_frames - g_phs_text >= 150) return 0;
        int w; const u32 *pic = touch_picture(0, &w);
        if (!pic || w < 256) return 0;
        int x0p = (w - 256) / 2, dark = 0, tot = 0;
        for (int y = 2; y < 192; y += 187) for (int x = x0p; x < x0p + 256; x += 4) { tot++; dark += is_dark(pic[y * w + x]); }
        return dark * 4 < tot;   /* (top and bottom rows under a quarter dark) */
    }
    int area = (x1 - x0 + 1) * (y1 - y0 + 1);   /* (a box is large and solid; the first letter of a page is small and solid) */
    if (y0 < 56 || y1 > 150 || (area >= 3000 && n * 100 > area * 45)) { g_phs_text = 0; return 0; }
    g_phs_text = g_frames;
    return 1;
}
static void place_story(const u32 *top2d) {
    g_ctx_name = "storybook";
    int st = (int)lroundf(g_ch * 0.22f / 80.0f); if (st < 1) st = 1;
    float band = 80.0f * st, m = g_ch * 0.025f;
    float ph = g_ch - band - 2.5f * m;
    place_main_rect(0, g_cw * 0.5f, m, ph);
    {   /* the picture's own 256 columns: the widescreen sides are the room around it (PH), or
         * the glass beside the page while the camera pans to the next one (ST) */
        int w; touch_picture(0, &w);
        float s = ph / 192.0f, ext = (w - 256) * 0.5f * s, dx = g_cw * 0.5f - w * 0.5f * s;
        if (ext > 0.5f) { fill(dx - 1, m - 1, ext + 1, ph + 2, 0xFF000000u, 256, 0); fill(dx + w * s - ext, m - 1, ext + 1, ph + 2, 0xFF000000u, 256, 0); }
    }
    if (!top2d) return;
    for (int y = 0; y < 80; y++) for (int x = 0; x < 256; x++) {   /* the words alone: the black stays the canvas's */
        u32 c = top2d[(64 + y) * 256 + x];
        int l = (int)((c >> 16) & 255) + (int)((c >> 8) & 255) + (int)(c & 255);
        g_cap[y * 256 + x] = (c >> 24) && l >= 90 ? c : 0;
    }
    ROLE(R2D_UI, blit(g_cap, 256, 80, 0, 0, 256, 80, g_cw * 0.5f - 128.0f * st, m + ph + 0.5f * m, 256.0f * st, band, 256, 0, 0, 1));
}

/* Spirit Tracks scenes shown as the DS's two halves even with the seam camera chosen: the upper screen's list alone
 * holds what matters and the two screens are one tall view, so the halves read as one picture (measured, twin-notes
 * 71): Malladus's beast (b_last2) is staged on the upper screen only; the lower list has Link and the floor, and a
 * few green flecks of the beast. Stagnox (b_forest, build 24): the two screens are one tall view and his upper half
 * (head and antlers) is in the upper list only, so the seam camera lost his head through the entrance and the fight;
 * the halves show him whole, with no crease where the screens meet. Malladus's last fight (b_last23, build 24): the
 * same in his entrance (he is in the upper list only), and in the fight the seam view left its top black. */
/* a text box on the lower screen (its sprites, found by assist_st.c), held 12 frames (they are on the engine showing that
 * screen, which changes every frame with 3D on both screens) */
static int st_lower_box(void) {
    int r[4]; int assist_st_touch_msgbox(int r[4]);
    static u64 seen; static u32 scene;
    u32 sc = gs_scene_key();
    if (sc != scene) { scene = sc; seen = 0; }
    if (assist_st_touch_msgbox(r)) seen = g_frames;   /* (its sprites are on the engine showing that screen: every other frame) */
    return seen && g_frames - seen < 12;
}
/* Malladus's last fight: Link is the player's now, or was within the last 4 seconds in this visit (a line of
 * Zelda's or a short stagger keeps the bubble; the fight's end, a long cutscene, goes back to the halves) */
static int st_last_bubble(void) {
    u64 assist_st_ctl_age(void);
    static u64 seen; static u32 scene;
    u32 sc = gs_scene_key();
    if (sc != scene) { scene = sc; seen = 0; }
    if (assist_st_ctl_age() <= 4) seen = g_frames;
    return seen && g_frames - seen < 240;
}
static int st_halves_scene(void) {
    return course_is("b_last2") || course_is("b_forest") || course_is("b_last23");
}
static int g_oc_pause;   /* (place_one_camera under the pause screen: no HUD, no text boxes) */
static void place_one_camera(int touch) {
    g_ctx_name = g_seam_cam ? "seam camera" : "one camera";
    int k = g_s3d_frame[0] != ~0ull && (g_s3d_frame[1] == ~0ull || g_s3d_frame[0] > g_s3d_frame[1]) ? 0 : 1;
    if (g_seam_cam) k = g_seam_k;   /* (the list the seam camera draws: the other half's renders are skipped) */
    int w = g_s3d_w[k];
    float s = (float)g_ch / 192.0f, dw = w * s;
    if (dw < g_cw) { s = (float)g_cw / w; dw = (float)g_cw; }   /* (cover the canvas) */
    float ox = (g_cw - dw) * 0.5f, oy = (g_ch - 192 * s) * 0.5f;
    extern u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX]; extern u8 g_3d_hd_alpha[2][192 * HD_SMAX][448 * HD_SMAX];
    extern int g_3d_hd_w[2], g_3d_hd_s[2], g_hd_back, g_hd_front; extern u64 g_hd_used;
    g_hd_used = g_frames;   /* (keep it rendered) */
    gpu3d_hd_need();   /* (... and brought back to memory) */
    int hb = g_3d_hd_s[g_hd_back] >= 2 ? g_hd_back : g_hd_front, S = g_3d_hd_s[hb];
    if (S >= 2 && g_3d_hd_w[hb] == w * S) {
        int hw = w * S, hh = 192 * S;
        size_t n = (size_t)hw * hh;
        if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
        if (g_ocbuf) {
            for (int y = 0; y < hh; y++) {
                const u16 *r = g_3d_hd[hb][y]; u32 *o = g_ocbuf + (size_t)y * hw;
                for (int x = 0; x < hw; x++) o[x] = (r[x] & 0x8000) ? rgb555(r[x]) : 0xFF000000u;
            }
            main_layer(g_ocbuf, hw, hh, ox, oy, dw, 192 * s);
        } else blit(g_s3d[k], w, 192, 0, 0, w, 192, ox, oy, dw, 192 * s, 256, 0, 0, 0);
    } else main_layer(g_s3d[k], w, 192, ox, oy, dw, 192 * s);
    /* the lower screen inside that picture: x = w/2 + (X - 128) / sx, y = 96 - 96 (1 - Y/96 - cy) / sy */
    float sx = g_union_params[0], sy = g_union_params[1], cy = g_union_params[2];
    g_touch_place = (Placed){ox + s * (w * 0.5f - 128.0f / sx), oy + s * 96.0f * (1.0f - (1.0f - cy) / sy), s / sx, 256, 192, touch, 0};
    (void)sy;
    g_touch_ok = 1;
    /* the game's text boxes: the upper screen's at the top, the lower's (outside play) at the bottom */
    int playing = game_mode() == 2;
    for (int scr = 0; scr < 2 && !g_oc_pause; scr++) {
        if (scr == 1 && playing) continue;
        for (int eng = 0; eng < 2; eng++) {
            int bw, bh; const u32 *box = text_box_of(g_s2d[eng][scr], &bw, &bh);
            if (!box) continue;
            float bs = (float)g_ch / 192.0f * 0.8f;
            if (bw * bs > g_cw * 0.62f) bs = g_cw * 0.62f / bw;
            ROLE(R2D_UI, blit(box, bw, bh, 0, 0, bw, bh, (g_cw - bw * bs) * 0.5f, scr == 0 ? g_ch * 0.10f : g_ch * 0.96f - bh * bs, bw * bs, bh * bs, 250, 0, 0, 1));
            break;
        }
    }
    if (playing && !g_oc_pause) draw_hud(touch);
    /* Spirit Tracks' title (the seam camera's scene): the DS's "Touch the screen!" and copyright
     * were on the lower screen; here the prompt names the button, as on Phantom Hourglass's */
    if (!g_game_ph && game_mode() == 1) {
        /* only once the title is up: its banner and copyright are sprites on the lower screen
         * (about 46; none during the opening flight, which a press skips to the title) */
        /* (while the logo is up the game swaps which engine shows which screen every frame, for its
         * 3D on both: taking the engine by the screen it was on picked the wrong one every other frame
         * and the prompt flickered; the banner's engine is the one holding its sprites) */
        int te = 0, vis = 0;
        for (int e = 0; e < 2; e++) {
            int n = 0;
            for (int i = 0; i < 128; i++) {
                const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
                if ((o[1] & 3) == 2 || (o[0] >= 192 && o[0] < 224)) continue;
                n++;
            }
            if (n > vis) { vis = n; te = e; }
        }
        u16 mb; memcpy(&mb, &g_io9[te ? 0x46C : 0x6C], 2);
        /* (and the game draws the banner's sprites only every other frame then: the words stay up for a
         * few frames after the banner was last seen, not while the screen fades) */
        static u64 seen;
        if (vis >= 20 && (!((mb >> 14) & 3) || (mb & 31) < 4)) seen = g_frames;
        else if (vis >= 20) seen = 0;
        if (seen && g_frames - seen <= 3) draw_title_words();
    }
}

/* FISHING: waiting for a bite, the upper screen looks out to sea (where the fish
 * bites) and the lower one down the line; with a fish on, both show the same view
 * (the upper one with the gauge and the distance); at the catch one shows Link
 * holding the fish up on the deck and the other the sky above. One camera made a
 * tall view of the two that looked up into a stretched sky at the catch. Here one
 * screen's own view is the picture, rendered as wide as the canvas: the upper
 * screen's, but the other one when the upper is the bare sky (measured: the catch
 * shot is kept as the lower screen's here); the upper screen's gauge (at the
 * picture's left edge, as on the DS) and distance over it */
static int fish_sky(int k) {   /* the picture is mostly the deep blue sky */
    int w = g_s3d_w[k], n = 0, sky = 0;
    for (int y = 0; y < 192; y += 6) for (int x = 0; x < w; x += 6) {
        u32 c = g_s3d[k][y * w + x]; n++;
        sky += ((c >> 16) & 255) < 90 && ((c >> 8) & 255) < 110 && (c & 255) > 170;
    }
    return n && sky * 100 > n * 45;
}
static void place_fish_view(int touch) {
    g_ctx_name = "fishing";
    static int k; static u64 kf;
    if (g_frames != kf) {   /* (eased: a few frames either way before it changes) */
        static int run; kf = g_frames;
        int fresh1 = g_s3d_frame[1] != ~0ull && g_frames - g_s3d_frame[1] < 6, fresh0 = g_s3d_frame[0] != ~0ull && g_frames - g_s3d_frame[0] < 6;
        int want = !fresh0 || (fresh1 && fish_sky(0) && !fish_sky(1)) ? 1 : 0;
        run = want != k ? run + 1 : 0;
        if (run >= 3 || (k == 1 && !fresh1)) { k = want; run = 0; }
    }
    int w = g_s3d_w[k];
    float s = (float)g_ch / 192.0f, dw = w * s;
    if (dw < g_cw) { s = (float)g_cw / w; dw = (float)g_cw; }   /* (cover the canvas) */
    float ox = (g_cw - dw) * 0.5f, oy = (g_ch - 192 * s) * 0.5f;
    place_view(k, ox, oy, dw, 192 * s);
    float lx = ox + (w - 256) * 0.5f * s;   /* (the DS's 4:3 middle of the picture) */
    g_touch_place = (Placed){lx, oy, s, 256, 192, touch, 0};   /* (the lower screen looks the same way while a fish is on) */
    g_touch_ok = 1;
    int playing = game_mode() == 2;
    float gs = s * 0.75f;   /* (the gauge a little smaller than the DS's) */
    for (int eng = 0; eng < 2 && !g_oc_pause; eng++) {
        int bw, bh; const u32 *box = text_box_of(g_s2d[eng][0], &bw, &bh);
        if (box) {   /* the upper screen's text box at the top, as one camera's */
            float bs = (float)g_ch / 192.0f * 0.8f;
            if (bw * bs > g_cw * 0.62f) bs = g_cw * 0.62f / bw;
            ROLE(R2D_UI, blit(box, bw, bh, 0, 0, bw, bh, (g_cw - bw * bs) * 0.5f, g_ch * 0.10f, bw * bs, bh * bs, 250, 0, 0, 1));
            continue;
        }
        if (!playing) continue;
        const u32 *l = g_s2d[eng][0];
        ROLE(R2D_UI, blit(l, 256, 192, 0, 0, 40, 192, g_ch * 0.015f, oy + 96 * (s - gs), 40 * gs, 192 * gs, 256, 0, 0, 1));
        ROLE(R2D_UI, blit(l, 256, 192, 40, 0, 216, 192, lx + 40 * s, oy, 216 * s, 192 * s, 256, 0, 0, 1));
    }
    if (playing && !g_oc_pause) draw_hud(touch);
}

/* THE SHOP LEDGER (shops, single-screen): the DS shows the shopkeeper on the upper
 * screen and the wares on a counter below, touched where they stand. Here it is one
 * board: the shopkeeper and what she says on the left, the wares as a list on the
 * right with their names and the game's own prices (assist.c asks each ware), moved
 * through with the stick / D-pad and picked with Action; Buy and Leave (or Put back)
 * as buttons. The game itself still runs the shop: a pick, a Buy, a Quit are its own
 * touches, made by assist.c. */
static const char *const k_ware_name[23] = {
    "?", "Sold out", "Bombs", "Arrows", "Bombchus", "Heart Container", "Bomb Bag", "Quiver",
    "Bombchu Bag", "Ship Part", "Treasure", "Courage Gem", "Power Gem", "Wisdom Gem",
    "Wooden Shield", "Red Potion", "Purple Potion", "Yellow Potion", "Big Bomb Bag",
    "Big Quiver", "Big Bombchu Bag", "Ship", "Ship"};
/* Spirit Tracks: the game's own rupee (the shop's wallet icon at the touch screen's top left, two sprites; assist_st.c
 * copies them once seen: 2026-12-19, "drawing the in-game rupee sprites for the shop now instead of the custom one").
 * Its opaque part, at a whole-number scale near the height asked for. Until it has been seen, the drawn one below. */
extern u32 g_st_rupee_px[16 * 24]; extern int g_st_rupee_ok;
static int st_rupee_box(int *x0, int *y0, int *w, int *h) {
    if (g_game_ph || !g_st_rupee_ok) return 0;
    int a = 16, b = 24, c = -1, d = -1;
    for (int y = 0; y < 24; y++) for (int x = 0; x < 16; x++) if (g_st_rupee_px[y * 16 + x] >> 24) { if (x < a) a = x; if (x > c) c = x; if (y < b) b = y; if (y > d) d = y; }
    if (c < 0) return 0;
    *x0 = a; *y0 = b; *w = c - a + 1; *h = d - b + 1; return 1;
}
static float rupee_scale(float h, int hh) {   /* (as tall as asked; a whole number when near one, so the pixels stay even) */
    float s = h / hh, r = floorf(s + 0.5f);
    if (r >= 1 && fabsf(s - r) < 0.25f) s = r;
    return s < 0.5f ? 0.5f : s;
}
static float rupee_w(float h) {
    int x0, y0, w, hh;
    if (st_rupee_box(&x0, &y0, &w, &hh)) return floorf(w * rupee_scale(h, hh));
    return 8 * floorf(h / 13.0f);
}
/* one text background's pixels over a DS rectangle (0xAARRGGBB, 0 where the layer is see-through): the game's own 2D
 * picture of something, read from VRAM as the engine would draw it (the layer's scroll applied; affine and bitmap layers
 * give nothing). Returns 0 when that layer is off or not a text layer. */
int single_bg_crop(int e, int bg, int x0, int y0, int w, int h, u32 *out) {
    u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
    if (!(dc & (0x100u << bg))) return 0;
    int mode = dc & 7;
    if (bg == 3 && mode >= 1) return 0;
    if (bg == 2 && (mode == 2 || mode >= 4)) return 0;
    if (bg == 0 && (dc & 8) && !e) return 0;   /* (BG0 is the 3D) */
    u16 cnt; memcpy(&cnt, &g_io9[(e ? 0x400 : 0) + 0x08 + bg * 2], 2);
    u16 hofs, vofs; memcpy(&hofs, &g_io9[(e ? 0x400 : 0) + 0x10 + bg * 4], 2); memcpy(&vofs, &g_io9[(e ? 0x400 : 0) + 0x12 + bg * 4], 2);
    hofs &= 0x1FF; vofs &= 0x1FF;
    u32 charbase = ((cnt >> 2) & 15) * 0x4000 + (e ? 0 : ((dc >> 24) & 7) * 0x10000);
    u32 scrbase = ((cnt >> 8) & 31) * 0x800 + (e ? 0 : ((dc >> 27) & 7) * 0x10000);
    int c256 = cnt & 0x80, size = cnt >> 14, bw = (size & 1) ? 512 : 256, bh = (size & 2) ? 512 : 256;
    #define BGV(o) (e ? vram_bg_b((o) & 0x1FFFF) : vram_bg_a((o) & 0x7FFFF))
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        int xx = (x0 + i + hofs) & (bw - 1), yy = (y0 + j + vofs) & (bh - 1);
        u32 block = (xx >= 256 ? 1 : 0) + (yy >= 256 ? (bw == 512 ? 2 : 1) : 0);
        u32 me = scrbase + block * 0x800 + ((yy & 255) >> 3) * 64 + ((xx & 255) >> 3) * 2;
        u16 ent; memcpy(&ent, BGV(me), 2);
        int tile = ent & 0x3FF, px = xx & 7, py = yy & 7;
        if (ent & 0x400) px = 7 - px;
        if (ent & 0x800) py = 7 - py;
        int ci, idx;
        if (c256) { ci = *BGV(charbase + tile * 64 + py * 8 + px); idx = ci; }   /* (extended palettes not read: 8-bit layers use the plain one here) */
        else { u8 bb = *BGV(charbase + tile * 32 + py * 4 + (px >> 1)); ci = (px & 1) ? bb >> 4 : bb & 15; idx = (ent >> 12) * 16 + ci; }
        u32 c = 0;
        if (ci) { u16 col; memcpy(&col, &g_pal[(e ? 0x400 : 0) + idx * 2], 2);
            u32 r = (col & 31) * 255 / 31, g = ((col >> 5) & 31) * 255 / 31, b2 = ((col >> 10) & 31) * 255 / 31;
            c = 0xFF000000u | r << 16 | g << 8 | b2; }
        out[j * w + i] = c;
    }
    #undef BGV
    return 1;
}
/* The game's own rupee picture: the shop's Rupee counter on the touch screen has it as one sprite (Phantom Hourglass:
 * a 32x32 sprite holding the green gem). It is found by what it looks like (a hash of the sprite's picture, as the
 * item icons are), cut to its drawn pixels and kept for the session; until it has been seen, the board draws its own
 * pixel-art copy. PH_RUPEELOG=1 logs the hashes of the candidates (to add another game's or another picture's). */
#define RUPEE_HASHES 0x5dd280c3383b979full /* PH: the shop's counter (13x20 drawn) */
static u32 g_rupee_px[32 * 32]; static int g_rupee_w, g_rupee_h;
/* The counter's digits: sprites beside the rupee, one per digit (PH: 16x16, 9 px apart). All ten are in VRAM, one
 * after another (tile = first + stride x digit), so once the wallet's own digits tell which tile is which digit, every
 * digit can be read out of VRAM as the engine would draw it. Kept with the rows the ten share (their union). */
static u32 g_dig_px[10][32 * 32]; static int g_dig_ok, g_dig_w, g_dig_h, g_dig_adv, g_dig_x0, g_dig_x1;
static void digits_capture(int e, int rx, int ry, int wallet) {
    char want[16]; if (wallet < 0) return; snprintf(want, sizeof want, "%d", wallet);
    int n = 0, xs[16], ts[16], at[16][3];
    for (int i = 0; i < 128 && n < 16; i++) {   /* the digits: same-size sprites in the counter's row, right of the rupee */
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int a0 = o[0] | o[1] << 8, a1 = o[2] | o[3] << 8, a2 = o[4] | o[5] << 8;
        if ((a0 & 0x300) == 0x200 || (a0 & 0x100) || ((a0 >> 10) & 3) >= 2) continue;   /* (hidden, affine, window / bitmap) */
        int x = a1 & 0x1FF, y = a0 & 0xFF; if (x >= 256) x -= 512; if (y >= 192) y -= 256;
        if (y < ry - 12 || y > ry + 24 || x <= rx || x > rx + 110) continue;
        int k = n++; xs[k] = x; ts[k] = a2 & 0x3FF; at[k][0] = a0; at[k][1] = a1; at[k][2] = a2;
    }
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && xs[j] < xs[j - 1]; j--) {   /* (by x) */
        int t; t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t; t = ts[j]; ts[j] = ts[j - 1]; ts[j - 1] = t;
        for (int q = 0; q < 3; q++) { t = at[j][q]; at[j][q] = at[j - 1][q]; at[j - 1][q] = t; }
    }
    {   /* the digits are the group of one look (shape, size, colours, row) with as many sprites as the wallet has digits
         * (the counter's plaque behind them is other sprites) */
        int m = 0, len = (int)strlen(want);
        for (int g = 0; g < n && !m; g++) {
            int key0 = at[g][0] & 0xE0FF, key1 = at[g][1] & 0xC000, key2 = at[g][2] & 0xF000, c = 0;
            for (int k = 0; k < n; k++) if ((at[k][0] & 0xE0FF) == key0 && (at[k][1] & 0xC000) == key1 && (at[k][2] & 0xF000) == key2) c++;
            if (c != len) continue;
            for (int k = 0; k < n; k++) if ((at[k][0] & 0xE0FF) == key0 && (at[k][1] & 0xC000) == key1 && (at[k][2] & 0xF000) == key2) {
                xs[m] = xs[k]; ts[m] = ts[k]; at[m][0] = at[k][0]; at[m][1] = at[k][1]; at[m][2] = at[k][2]; m++;
            }
        }
        n = m;
    }
    if (getenv("PH_RUPEELOG")) { fprintf(stderr, "[digits] e%d rupee %d,%d wallet %s:", e, rx, ry, want); for (int k = 0; k < n; k++) fprintf(stderr, " %d,t%d,a0 %04x a1 %04x a2 %04x", xs[k], ts[k], at[k][0], at[k][1], at[k][2]); fprintf(stderr, "\n"); }
    if (n < 1 || n != (int)strlen(want)) return;
    static const u8 k_dim[3][4][2] = {{{8,8},{16,16},{32,32},{64,64}}, {{16,8},{32,8},{32,16},{64,32}}, {{8,16},{8,32},{16,32},{32,64}}};
    int shp = (at[0][0] >> 14) & 3, sz = (at[0][1] >> 14) & 3; if (shp == 3) return;
    int W = k_dim[shp][sz][0], H = k_dim[shp][sz][1], c256 = (at[0][0] >> 13) & 1, pal = (at[0][2] >> 12) & 15;
    if (W > 32 || H > 32) return;
    for (int k = 1; k < n; k++) if (((at[k][0] ^ at[0][0]) & 0xE000) || ((at[k][1] ^ at[0][1]) & 0xC000) || ((at[k][2] ^ at[0][2]) & 0xF000)) return;
    u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
    if (!(dc & 0x10)) return;   /* (1D sprite mapping only) */
    int bnd = (dc >> 20) & 3, unit = 32 << bnd, bytes = W * H * (c256 ? 8 : 4) / 8;
    if (bytes % unit) return;
    int stride = bytes / unit, d0 = want[0] - '0', t0 = ts[0] - stride * d0;
    if (t0 < 0) return;
    for (int k = 0; k < n; k++) if (ts[k] != t0 + stride * (want[k] - '0')) return;   /* (not the counter's digits) */
    int adv = n > 1 ? xs[1] - xs[0] : W * 9 / 16;
    for (int k = 2; k < n; k++) if (xs[k] - xs[k - 1] != adv) return;
    int ymin = H, ymax = -1, xmin = W, xmax = -1;
    for (int d = 0; d < 10; d++) {
        u32 base = (u32)(t0 + stride * d) * (u32)unit;
        for (int py = 0; py < H; py++) for (int px = 0; px < W; px++) {
            int tile = (py >> 3) * (W >> 3) + (px >> 3), ci;
            u32 off = base + (u32)tile * (c256 ? 64u : 32u) + (u32)((py & 7) * (c256 ? 8 : 4)) + (u32)(c256 ? (px & 7) : ((px & 7) >> 1));
            u8 b = *(e ? vram_obj_b(off & 0x1FFFF) : vram_obj_a(off & 0x3FFFF));
            ci = c256 ? b : ((px & 1) ? b >> 4 : b & 15);
            u32 c = 0;
            if (ci) { u16 col; memcpy(&col, &g_pal[(e ? 0x600 : 0x200) + (c256 ? ci : pal * 16 + ci) * 2], 2);
                c = 0xFF000000u | ((col & 31) * 255 / 31) << 16 | (((col >> 5) & 31) * 255 / 31) << 8 | ((col >> 10) & 31) * 255 / 31;
                if (py < ymin) ymin = py; if (py > ymax) ymax = py; if (px < xmin) xmin = px; if (px > xmax) xmax = px; }
            g_dig_px[d][py * 32 + px] = c;
        }
    }
    if (ymax < 0) return;
    g_dig_w = W; g_dig_h = ymax - ymin + 1; g_dig_adv = adv; g_dig_x0 = xmin; g_dig_x1 = xmax + 1;
    for (int d = 0; d < 10; d++) {   /* the shared rows to the top, rows 32 wide */
        if (ymin) memmove(g_dig_px[d], g_dig_px[d] + ymin * 32, (size_t)g_dig_h * 32 * 4);
    }
    g_dig_ok = 1;
}
static void rupee_find(int wallet) {
    int gpu2d_obj_tight(int e, int i, int *x0, int *y0, int *x1, int *y1);
    static const u64 k_rupee_hash[] = { RUPEE_HASHES };
    static int logit = -1; if (logit < 0) logit = getenv("PH_RUPEELOG") != NULL;
    if (g_rupee_w && g_dig_ok && !logit) return;
    int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
    static u32 img[64 * 64];
    int fe = -1, fx = 0, fy = 0;
    for (int e = 0; e < 2; e++) for (int i = 0; i < 128; i++) {
        int x0, y0, x1, y1, w, h;
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        if (x1 - x0 < 6 || y1 - y0 < 10 || x1 - x0 > 24 || y1 - y0 > 32) continue;
        if (!gpu2d_obj_image(e, i, img, 64, 64, &w, &h) || w > 32 || h > 32) continue;
        u64 hh = 1469598103934665603ull;
        for (int k = 0; k < w * h; k++) { u32 c = img[k] >> 24 ? img[k] : 0; hh = (hh ^ c) * 1099511628211ull; }
        if (logit && g_frames % 60 == 0) fprintf(stderr, "[rupee] 0x%016llxull engine %d obj %d tight %d,%d-%d,%d\n", (unsigned long long)hh, e, i, x0, y0, x1, y1);
        for (size_t k = 0; k < sizeof k_rupee_hash / sizeof k_rupee_hash[0]; k++) {
            if (!k_rupee_hash[k] || k_rupee_hash[k] != hh) continue;
            { const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8]; fe = e; fx = (o[2] | (o[3] & 1) << 8); if (fx >= 256) fx -= 512; fy = o[0]; if (fy >= 192) fy -= 256; }
            if (g_rupee_w) continue;
            g_rupee_w = x1 - x0; g_rupee_h = y1 - y0;
            for (int yy = 0; yy < g_rupee_h; yy++) for (int xx = 0; xx < g_rupee_w; xx++) {
                u32 c = img[(y0 + yy) * w + x0 + xx]; g_rupee_px[yy * g_rupee_w + xx] = c >> 24 ? c : 0;
            }
        }
    }
    if (fe >= 0 && !g_dig_ok) digits_capture(fe, fx, fy, wallet);
}
/* the scale the rupee is drawn at for a box of height h (see rupee()); the digits use the same, as on the DS */
static float rupee_k(float h) {
    float s0 = floorf(h / 13.0f); if (s0 < 1) s0 = 1;
    if (!g_rupee_w) return s0;
    float k = 13 * s0 / (float)g_rupee_h, kr = roundf(k);
    return kr >= 1 && fabsf(k - kr) < 0.15f * kr ? kr : k;
}
/* a number in the counter's own digits at scale k, its middle at y; returns the width (draw 0: measure only) */
static float digits_draw(float x, float ymid, float k, const char *t, int alpha, int draw) {
    int n = (int)strlen(t); if (!g_dig_ok || !n) return 0;
    float w = ((n - 1) * g_dig_adv + g_dig_x1 - g_dig_x0) * k;
    if (!draw) return w;
    for (int i = 0; i < n; i++) {
        int d = t[i] - '0'; if (d < 0 || d > 9) continue;
        ROLE(R2D_HUD, blit(g_dig_px[d], 32, g_dig_h, g_dig_x0, 0, g_dig_x1 - g_dig_x0, g_dig_h, floorf(x + i * g_dig_adv * k), floorf(ymid - g_dig_h * k * 0.5f),
                           (g_dig_x1 - g_dig_x0) * k, g_dig_h * k, alpha, 0, 0, 1));
    }
    return w;
}
/* the scale for the counter's look on the board: whole steps (crisp), digits about as tall as the board's text */
static float price_k(float u) { float k = roundf(22 * u / 13.0f); return k < 1 ? 1 : k; }
/* rupee + number in the game's counter look (both captured: g_rupee_w && g_dig_ok), its middle at ymid; align 0 from x,
 * 1 ending at x, 2 centred on x; returns the width */
static float price_draw(float x, float ymid, float k, const char *t, int align, int alpha) {
    float gap = 3 * k, rw = g_rupee_w * k, w = rw + gap + digits_draw(0, 0, k, t, alpha, 0);
    if (align == 1) x -= w; else if (align == 2) x -= w * 0.5f;
    ROLE(R2D_HUD, blit(g_rupee_px, g_rupee_w, g_rupee_h, 0, 0, g_rupee_w, g_rupee_h, floorf(x), floorf(ymid - g_rupee_h * k * 0.5f), rw, g_rupee_h * k, alpha, 0, 0, 1));
    digits_draw(x + rw + gap, ymid, k, t, alpha, 1);
    return w;
}
/* a rupee: the game's own picture once seen (rupee_find), else drawn as pixel art like it */
static void rupee(float x, float y, float h, int alpha) {
    if (g_rupee_w) {   /* the same height as the pixel art below, right-aligned in its box (callers put the number after it);
                        * a whole-number scale when one is near (crisp), else smooth */
        float s0 = floorf(h / 13.0f); if (s0 < 1) s0 = 1;
        float k = rupee_k(h), dh = g_rupee_h * k, dw = g_rupee_w * k;
        ROLE(R2D_HUD, blit(g_rupee_px, g_rupee_w, g_rupee_h, 0, 0, g_rupee_w, g_rupee_h, floorf(x + 8 * s0 - dw), floorf(y + (h - dh) * 0.5f),
                           dw, dh, alpha, 0, 0, 1));
        return;
    }
    {   int x0, y0, w, hh;
        if (st_rupee_box(&x0, &y0, &w, &hh)) {
            float s = rupee_scale(h, hh);
            ROLE(R2D_HUD, blit(g_st_rupee_px, 16, 24, x0, y0, w, hh, floorf(x), floorf(y + (h - hh * s) * 0.5f), floorf(w * s), floorf(hh * s), alpha, 0, 0, 1));
            return;
        }
        if (!g_game_ph) return;   /* (Spirit Tracks before the game's own has been seen: none for a moment, not another) */
    }
    static const char *k_rp[13] = {"...KK...", "..KLGK..", ".KLLGGK.", "KLLGGGGK", "KLGGGGGK", "KLGGGGGK", "KLGGGGGK",
                                   "KLGGGGGK", "KLGGGGDK", "KLGGGGDK", ".KGGGDK.", "..KGDK..", "...KK..."};
    static u32 px[13 * 8]; static int made;
    if (!made) {
        for (int j = 0; j < 13; j++) for (int i = 0; i < 8; i++) {
            char c = k_rp[j][i];
            px[j * 8 + i] = c == 'K' ? 0xFF1E5E2Au : c == 'L' ? 0xFFB9F2B5u : c == 'G' ? 0xFF3FB14Fu : c == 'D' ? 0xFF2C8A3Au : 0;
        }
        made = 1;
    }
    float s = floorf(h / 13.0f); if (s < 1) s = 1;
    ROLE(R2D_HUD, blit(px, 8, 13, 0, 0, 8, 13, floorf(x), floorf(y + (h - 13 * s) * 0.5f), 8 * s, 13 * s, alpha, 0, 0, 1));
}
/* a rounded box with a border of its own colour */
static void bordered(float x, float y, float w, float h, float r, float b, u32 edge, u32 in, int alpha) {
    fill(x, y, w, h, edge, alpha, r);
    fill(x + b, y + b, w - 2 * b, h - 2 * b, in, alpha, r - b > 0 ? r - b : 0);
}
/* a brown button: the device's button for it, then a word; returns its width */
static float ledger_button(float x, float y, float h, int g, const char *word, int focus, int draw) {
    float px = h * 0.44f / 14.0f * 1.25f, ih = h * 0.72f, pad = h * 0.16f;
    float w = pad + glyph_w(ih, g) + h * 0.24f + text_width(word, px) + h * 0.42f;
    if (!draw) return w;
    if (focus) fill(x - h * 0.09f, y - h * 0.09f, w + h * 0.18f, h * 1.18f, 0xFFFFC23Cu, 256, h * 0.59f);
    fill(x, y, w, h, 0xFF5A3C22u, 256, h * 0.5f);
    float cx = x + pad;
    cx += glyph(cx, y + (h - ih) * 0.5f, ih, g, 256) + h * 0.24f;
    draw_text(cx, y + (h - 14 * px) * 0.5f - px * 0.5f, px, word, 0xFFF6F1E4u, 256);
    return w;
}
/* ---- the wares' pictures: each ware cut out of the counter view by its polygon ID
 * and scaled once to the size it is drawn at (straight alpha) */
typedef struct { u32 *px; int w, h, ok, id; float bx, by, bw, bh; } WareIcon;   /* id, box: what was cut (DS pixels of the view) */
static WareIcon g_wicon[16];
static int g_wicon_gen;   /* counts every remake (the kept ledger is redrawn then) */
/* B: the counter view (ledger_grab); cx, cy: the ware's middle in it (DS pixels);
 * tw x th: the size wanted (canvas pixels) */
static void ware_icon(WareIcon *ic, const LedgerPic *B, float cx, float cy, int tw, int th) {
    ic->ok = 0;
    int S = B->S, mx = (int)(cx * S), my = (int)(cy * S);
    /* the ID most seen near its middle (farther out for a ware with nothing at its middle: a necklace's ring) */
    int cnt[64] = {0}, id = 0;
    for (int near = 9; near <= 22 && (!id || cnt[id] < 8); near += 13) {
        memset(cnt, 0, sizeof cnt); id = 0;
        for (int y = my - near * S; y <= my + near * S; y += S > 2 ? 2 : 1)
            for (int x = mx - near * S; x <= mx + near * S; x += S > 2 ? 2 : 1) {
                if (x < 0 || y < 0 || x >= B->w || y >= B->h) continue;
                u32 t = B->px[(size_t)y * B->w + x] >> 24;
                if ((t & 0x80) && (t & 63)) cnt[t & 63]++;
            }
        for (int k = 1; k < 64; k++) if (cnt[k] > cnt[id]) id = k;
    }
    if (!id || cnt[id] < 8) return;
    u32 want = 0x80u | (u32)id;
    /* its box (no further than a counter place from the middle) */
    int reach = 46 * S, x0 = B->w, y0 = B->h, x1 = -1, y1 = -1;
    for (int y = my - reach < 0 ? 0 : my - reach; y < B->h && y <= my + reach; y++) {
        const u32 *row = &B->px[(size_t)y * B->w];
        for (int x = mx - reach < 0 ? 0 : mx - reach; x < B->w && x <= mx + reach; x++)
            if (row[x] >> 24 == want) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
    }
    if (x1 < x0 || y1 < y0) return;
    int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
    {   /* thin gaps in the cut (an opaque edge under a translucent body keeps the ID of what lies under):
         * a pixel with the ware on both sides of it, left-right or up-down within S pixels, is the ware's */
        for (int pass = 0; pass < 2; pass++)
            for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
                u32 *c = (u32 *)&B->px[(size_t)y * B->w + x];
                if (*c >> 24 == want || !(*c >> 24)) continue;
                int l = 0, r = 0;
                for (int k = 1; k <= S && !l; k++) { int q = pass ? y - k : x - k; if (q >= (pass ? y0 : x0)) l = B->px[pass ? (size_t)q * B->w + x : (size_t)y * B->w + q] >> 24 == want; }
                for (int k = 1; k <= S && !r; k++) { int q = pass ? y + k : x + k; if (q <= (pass ? y1 : x1)) r = B->px[pass ? (size_t)q * B->w + x : (size_t)y * B->w + q] >> 24 == want; }
                if (l && r) *c = (*c & 0xFFFFFFu) | 0x40000000u | (want << 24 & 0x3F000000u);   /* marked 0x40 | ID: filled in below */
            }
        for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
            u32 *c = (u32 *)&B->px[(size_t)y * B->w + x];
            if (*c >> 24 == (0x40u | (want & 63u))) *c = (*c & 0xFFFFFFu) | want << 24;
        }
    }
    ic->id = id; ic->bx = (x0 + bw * 0.5f) / S; ic->by = (y0 + bh * 0.5f) / S; ic->bw = (float)bw / S; ic->bh = (float)bh / S;
    if (tw < 4 || th < 4) return;
    if (!ic->px || ic->w != tw || ic->h != th) { free(ic->px); ic->px = malloc((size_t)tw * th * 4); ic->w = tw; ic->h = th; }
    if (!ic->px) return;
    /* fitted with a little room around it, middle on middle */
    float k = (tw * 0.90f) / bw; if ((th * 0.90f) / bh < k) k = (th * 0.90f) / bh;
    float inv = 1.0f / k, ox = x0 + bw * 0.5f - tw * 0.5f * inv, oy = y0 + bh * 0.5f - th * 0.5f * inv;
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++) {
            /* the source pixels under this one (at least one): colour of the ware's, coverage */
            float fx0 = ox + x * inv, fy0 = oy + y * inv, fx1 = fx0 + inv, fy1 = fy0 + inv;
            int ax = (int)floorf(fx0), ay = (int)floorf(fy0), bx = (int)ceilf(fx1), by = (int)ceilf(fy1);
            if (bx <= ax) bx = ax + 1; if (by <= ay) by = ay + 1;
            float r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int yy = ay; yy < by; yy++) {
                float wy = (yy + 1 < fy1 ? yy + 1 : fy1) - (yy > fy0 ? yy : fy0); if (wy <= 0) continue;
                for (int xx = ax; xx < bx; xx++) {
                    float wx = (xx + 1 < fx1 ? xx + 1 : fx1) - (xx > fx0 ? xx : fx0); if (wx <= 0) continue;
                    float wgt = wx * wy; n += wgt;
                    if (xx < x0 || yy < y0 || xx > x1 || yy > y1) continue;
                    u32 c = B->px[(size_t)yy * B->w + xx];
                    if (c >> 24 != want) continue;
                    r += ((c >> 16) & 255) * wgt; g += ((c >> 8) & 255) * wgt; b += (c & 255) * wgt; a += wgt;
                }
            }
            u32 o = 0;
            if (a > 0 && n > 0) {
                int al = (int)(a / n * 255 + 0.5f); if (al > 255) al = 255;
                o = (u32)al << 24 | (u32)(r / a + 0.5f) << 16 | (u32)(g / a + 0.5f) << 8 | (u32)(b / a + 0.5f);
            }
            ic->px[(size_t)y * tw + x] = o;
        }
    ic->ok = 1;
}
/* A ware whose own cut-out can't be had (its ID shared with the counter, or none read back from the graphics card):
 * the counter view round its place instead, a framed picture of it with soft edges (as Spirit Tracks shows a
 * treasure's model) */
static void ware_crop(WareIcon *ic, const LedgerPic *B, float cx, float cy, int tw, int th) {
    ic->ok = 0;
    if (tw < 4 || th < 4 || !B->px) return;
    if (!ic->px || ic->w != tw || ic->h != th) { free(ic->px); ic->px = malloc((size_t)tw * th * 4); ic->w = tw; ic->h = th; }
    if (!ic->px) return;
    int S = B->S;
    float sw = 50.0f * S, sh = sw * th / tw, x0 = cx * S - sw * 0.5f, y0 = cy * S - sh * 0.5f;
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++) {
            int sx = (int)(x0 + (x + 0.5f) * sw / tw), sy = (int)(y0 + (y + 0.5f) * sh / th);
            u32 c = sx >= 0 && sy >= 0 && sx < B->w && sy < B->h ? B->px[(size_t)sy * B->w + sx] : 0;
            float ex = 1.0f - fabsf((x + 0.5f) / tw * 2 - 1), ey = 1.0f - fabsf((y + 0.5f) / th * 2 - 1);
            float e = (ex < ey ? ex : ey) * 5.0f; if (e > 1) e = 1;   /* (edges fade out) */
            ic->px[(size_t)y * tw + x] = c && (c & 0xFFFFFFu) ? (u32)(e * 255) << 24 | (c & 0xFFFFFFu) : 0;
        }
    ic->id = 0; ic->bx = cx; ic->by = cy; ic->bw = ic->bh = 50;
    ic->ok = 1;
}
/* an icon over the canvas, pixel for pixel, with a soft shadow under it */
static void draw_icon(const WareIcon *ic, int x, int y, int alpha, int shadow) {
    if (!ic->ok) return;
    touched(x, y, x + ic->w + shadow, y + ic->h + shadow);
    for (int pass = shadow ? 0 : 1; pass < 2; pass++)
        for (int yy = 0; yy < ic->h; yy++) {
            int cy = y + yy + (pass ? 0 : shadow); if (cy < 0 || cy >= g_ch) continue;
            u32 *row = &g_canvas[(size_t)cy * g_cw]; const u32 *src = &ic->px[(size_t)yy * ic->w];
            for (int xx = 0; xx < ic->w; xx++) {
                int cx = x + xx + (pass ? 0 : shadow); if (cx < 0 || cx >= g_cw) continue;
                int a = (int)(src[xx] >> 24); if (!a) continue;
                a = (a + (a >> 7)) * alpha >> 8;
                if (pass) row[cx] = mix(row[cx], src[xx] | 0xFF000000u, a);
                else row[cx] = mix(row[cx], 0xFF3A2A16u, a * 70 >> 8);
            }
        }
}

/* The ledger changes little from frame to frame: only the shopkeeper moves and her
 * words appear. Everything else is drawn once into the canvas and kept (g_lkeep);
 * later frames put back what they drew over (canvas_restore) and draw the two moving
 * pieces. It is drawn afresh when anything it shows changes (ledger_key). */
static struct { u32 *px; size_t cap; u32 key; int valid, cw, ch; } g_lkeep;
/* Spirit Tracks' shop board: what the shopkeeper says, from the game's message (assist_st.c), not a copy of its box */
static int st_shop_say(char *out, int max) {
    /* (the latest message the game looked up, whichever file it is in: the shop's own lines, and the item-get pages
     * after a purchase) */
    const char *dialogue_st_recent_file(int k, int max_age);
    const char *f = NULL;
    for (int k = 0; k < 6 && !f; k++) {   /* (the shopkeeper's own file and the item-get pages; not a name looked up for a label) */
        const char *g = dialogue_st_recent_file(k, 1 << 30);
        if (!g) break;
        if (!strcmp(g, "st:shop") || !strcmp(g, "st:maingame")) f = g;
    }
    char t[1024]; int m = f ? dialogue_recent(f, 1 << 30, t, sizeof t) : -1;
    int assist_st_shop_line(const char *file, int msg, char *out, int max);
    if (m < 0 || assist_st_shop_line(f + 3, m, out, max) <= 0) { out[0] = 0; return 0; }
    /* (only what was said since the board opened) */
    u64 dialogue_recent_frame(const char *file); u64 assist_st_shop_open_frame(void);
    if (dialogue_recent_frame(f) < assist_st_shop_open_frame()) { out[0] = 0; return 0; }
    if (!strchr(out, ' ') && strlen(out) < 16) { out[0] = 0; return 0; }   /* (a button's label the game looked up: "Buy") */
    return 1;
}
static u32 str_hash(const char *s) { u32 h = 2166136261u; while (*s) h = (h ^ (u8)*s++) * 16777619u; return h; }
static u32 ledger_key(const ShopView *v, int boxw, int boxh, int portrait) {
    u32 h = 2166136261u;
#define K(x) h = (h ^ (u32)(x)) * 16777619u
    K(g_cw); K(g_ch); K(v->n); K(v->picked); K(v->pick); K(v->focus); K(v->focus_btn); K(v->rupees); K(v->talking);
    for (int i = 0; i < v->n; i++) { K(v->id[i]); K(v->price[i]); }
    K(boxw); K(boxh); K(portrait); K(g_wicon_gen); K(dialogue_scheme()); K(keybind_generation()); K(padbind_generation());
#undef K
    return h;
}
/* ledger layout, shared by the kept part and the moving pieces: canvas pixels */
typedef struct { float u, ox, oy; } LedgerGeo;
static LedgerGeo ledger_geo(void) {
    LedgerGeo g; g.u = g_ch / 720.0f; if (g_cw / 1280.0f < g.u) g.u = g_cw / 1280.0f;
    g.ox = (g_cw - 1280 * g.u) * 0.5f; g.oy = (g_ch - 720 * g.u) * 0.5f;
    return g;
}
/* Phantom Hourglass's treasures: the shop item's ItemId (ActorShopItem +0x164, the decomp's mItemId) 0x30..0x37 */
static const char *const k_treasure_model[8] = {"gd_sango", "gd_perlA", "gd_perlB", "gd_uroko", "gd_mineral", "gd_crown", "gd_wing", "gd_ring"};
static const char *const k_treasure_name[8] = {"Pink Coral", "White Pearl Loop", "Dark Pearl Loop", "Zora Scale", "Goron Amber",
                                               "Ruto Crown", "Helmaroc Plume", "Regal Ring"};
static int ware_treasure(const ShopView *v, int i) {   /* 0..7, or -1 */
    if (!g_game_ph || i < 0 || i >= v->n || v->id[i] != 10 || !v->actor[i]) return -1;
    u32 a = v->actor[i];
    if (a < 0x02000000u || a >= 0x02400000u) return -1;
    u32 item = rd32(a + 0x164);
    return item >= 0x30 && item <= 0x37 ? (int)(item - 0x30) : -1;
}
/* a ware's own item-get 3D model (Player/get/<model>.nsbmd from the player's dump), for its row, the turning highlight and
 * the enlarged pick: Spirit Tracks from the game's ItemId table (assist_st.c); Phantom Hourglass by ware kind (the shop's
 * ware ids, k_ware_name). Ship parts and treasures have no one model: their rows keep the counter's cut-out pictures */
static int ware_model(const ShopView *v, int i, char mdl[16]) {
    if (i < 0 || i >= v->n) return 0;
    if (!g_game_ph) {
        const char *assist_st_ware_model(int id, char out[8]); char m8[8];
        if (v->id[i] >= 0x100 && assist_st_ware_model(v->id[i] - 0x100, m8)) { snprintf(mdl, 16, "%s", m8); return 1; }
        return 0;
    }
    static const char *const k_model[23] = {
        NULL, NULL, "gd_bmset", "gd_arrowset", "gd_bomchu", "gd_heart_utu", "gd_bmbagM", "gd_arrowpod",
        "gd_bcbagM", NULL, NULL, "gd_minaY", "gd_minaP", "gd_minaC",
        "gd_shA", "gd_rev_bin", "gd_rev_binP", "gd_rev_binY", "gd_bmbagL",
        "gd_arrowpodL", "gd_bcbagL", NULL, NULL};
    int id = v->id[i];
    if (getenv("PH_SHOPCROPS")) return 0;
    int t = ware_treasure(v, i);
    if (t >= 0) { snprintf(mdl, 16, "%s", k_treasure_model[t]); return 1; }
    if (id < 0 || id > 22 || !k_model[id]) return 0;
    snprintf(mdl, 16, "%s", k_model[id]);
    return 1;
}
static const char *ware_name(const ShopView *v, int i) {
    const char *assist_st_ware_name(int id);
    if (!g_game_ph) return v->id[i] >= 0x100 ? assist_st_ware_name(v->id[i] - 0x100) : "?";
    int t = ware_treasure(v, i);
    if (t >= 0) return k_treasure_name[t];
    return v->id[i] >= 0 && v->id[i] <= 22 ? k_ware_name[v->id[i]] : "?";
}
static int ledger_keep_ok(const ShopView *v, u32 *key_out);
static inline int ceil_i(float v) { int i = (int)v; return v > (float)i ? i + 1 : i; }   /* (no ceilf: a new import moves the save states' pinned memory, twin-notes 111) */
int assist_st_shop_early(void);   /* (assist_st.c: the counter coming) */
static void place_trainboard(const TrainView *v, int kept);   /* (trainboard.inc, below) */
static int train_keep_ok(const TrainView *v);
static struct { u32 *px; size_t cap; u32 key, gen; int valid, nhit, pending; u64 at; HudHit hit[24]; } g_tkeep;   /* (the kept train board) */
static void place_shipboard(const YardView *v, int kept);   /* (shipboard.inc, below) */
static int ship_keep_ok(const YardView *v);
static struct { u32 *px; size_t cap; u32 key; int valid, nhit; HudHit hit[24]; } g_skeep;   /* (the kept shipyard board) */
static void place_ledger(const ShopView *v, int kept) {
    g_ctx_name = "shop";
    extern u64 g_hd_used; g_hd_used = g_frames;   /* (keep the high-resolution views coming) */
    rupee_find(v->rupees);
    LedgerGeo G = ledger_geo(); float u = G.u, ox = G.ox, oy = G.oy;
#define LX(a) (ox + (a) * u)
#define LY(a) (oy + (a) * u)
    const float lw = 380;
    const LedgerPic *P = &g_lpic[0];
    int portrait = P->px && g_frames - P->frame < 30;
    int bw = 0, bh = 0; const u32 *box = NULL;
    static char say[1024]; int st_say = !g_game_ph && v->n > 0 && st_shop_say(say, sizeof say);   /* (none while the wares are still coming) */
    if (g_game_ph) for (int eng = 0; eng < 2 && !box; eng++) box = text_box_of(g_s2d[eng][0], &bw, &bh);
    float said_y = LY(390), bs = box ? lw * u / bw : 0, said_h = box ? bh * bs : 0;
    if (st_say) { bw = (int)str_hash(say); bh = 1; said_h = 190 * u; }
    float top = 132, bottom = 592, rowh = v->n ? (bottom - top) / v->n : 80;
    if (rowh > 92) rowh = 92;
    float rx = 520, rw = 1168 - rx;

    if (!box && !st_say) bw = bh = 0;
    /* the counter behind the board, soft and dark (a layer of its own under the canvas
     * when the window can; else part of the kept canvas) */
    if (g_s3d_w[1] && (!kept || g_split_ok)) backdrop_blur(g_s3d[1], g_s3d_w[1], 192, 150);

    /* the wares' pictures: made while none is picked (a picked one is lifted to the
     * camera, the others hidden behind it), again when the counter view is new
     * (Phantom Hourglass; Spirit Tracks draws each ware's own model, below) */
    if (g_game_ph) {
        const LedgerPic *B = &g_lpic[1];
        static u64 made_from = ~0ull, made_at, tried_at; static int made_n, made_w, made_ids, made_still, made_times, fails;
        float ich = rowh - 22, icw = ich * 1.25f;
        int tw = (int)(icw * u), th = (int)(ich * u), ids = 0;
        for (int i = 0; i < v->n; i++) ids = ids * 31 + v->id[i];
        int have = made_from != ~0ull && made_n == v->n && made_w == tw && made_ids == ids;
        if (!have) made_times = 0;
        /* once more a moment after the first time (the view may still have been settling) */
        int again = have && made_times == 1 && v->still && g_frames - made_at > 40;
        if (B->px && B->frame != made_from && g_frames - B->frame < 4 && (!have || again || (v->still && !made_still))) {
            static WareIcon tmp[16];
            int good = 1, fine[16] = {0};
            for (int i = 0; i < v->n && i < 16; i++) {
                float cx = v->sx[i] - k_lcrop[1][0], cy = v->sy[i] + 3 - k_lcrop[1][1];
                ware_icon(&tmp[i], B, cx, cy, tw, th);
                /* the counter seen from above: every ware found, where it should be, one ID each */
                fine[i] = !(!tmp[i].ok || fabsf(tmp[i].bx - cx) > 14 || fabsf(tmp[i].by - cy) > 16 || tmp[i].bw > 90 || tmp[i].bh > 90);
                for (int k = 0; k < i && fine[i]; k++) if (tmp[k].ok && tmp[k].id == tmp[i].id) fine[i] = fine[k] = 0;
                if (!fine[i]) good = 0;
                if (getenv("PH_LEDGERLOG")) fprintf(stderr, "[ware] %d at %.0f,%.0f ok %d id %d box %.0f,%.0f %.0fx%.0f good %d\n", i, cx, cy, tmp[i].ok, tmp[i].id, tmp[i].bx, tmp[i].by, tmp[i].bw, tmp[i].bh, good);
            }
            made_from = B->frame;
            /* (sometimes no view gives every ware: after a few tries the ones that came out are kept, and the rest are
             * shown as framed pieces of the counter view, rather than the rows staying empty) */
            static int fails_ids, fails_w; if (fails_ids != ids || fails_w != tw) { fails = 0; fails_ids = ids; fails_w = tw; }
            if (!good && ++fails >= 5) {
                if (!have && v->still) {
                    for (int i = 0; i < v->n && i < 16; i++)
                        if (!fine[i]) ware_crop(&tmp[i], B, v->sx[i] - k_lcrop[1][0], v->sy[i] + 3 - k_lcrop[1][1], tw, th);
                    good = 1;
                } else if (have) { made_times = 2; made_still = v->still; fails = 0; }   /* (the good ones there are kept) */
            }
            if (good) {
                fails = 0;
                for (int i = 0; i < v->n && i < 16; i++) { WareIcon t = g_wicon[i]; g_wicon[i] = tmp[i]; tmp[i] = t; }
                made_at = g_frames; made_n = v->n; made_w = tw; made_ids = ids; made_still = v->still; made_times++; g_wicon_gen++;
                have = 1;
            }
        }
        /* the counter view is asked for when there are no pictures for these wares at
         * this size (again every few frames until a good one comes), when the ones there
         * were made while a ware was off its place, and once more after the first */
        again = have && made_times == 1 && v->still && g_frames - made_at > 40;
        if ((!have || again || (v->still && !made_still)) && g_frames - tried_at >= 6) { g_ledger_want_wares = 1; tried_at = g_frames; }
        if (!have) for (int i = 0; i < 16; i++) g_wicon[i].ok = 0;
    }

    if (!kept) {
        /* the board: a leather rim around parchment */
        fill(LX(70), LY(54), 1140 * u, 640 * u, 0xFF000000u, 110, 34 * u);
        fill(LX(70), LY(40), 1140 * u, 640 * u, 0xFF5A3C22u, 256, 30 * u);
        fill(LX(84), LY(54), 1112 * u, 612 * u, 0xFFF1E3C0u, 256, 22 * u);
        /* the shopkeeper's frame */
        bordered(LX(112), LY(82), lw * u, 290 * u, 18 * u, 5 * u, 0xFF8A6A3Au, 0xFFD9C79Au, 256);
        /* the wallet */
        if (v->rupees >= 0) {
            char t[32]; snprintf(t, sizeof t, "%d", v->rupees);
            float rh = 36 * u, px = 30 * u / 14.0f;
            float x;
            if (g_dig_ok && g_rupee_w) x = LX(116) + price_draw(LX(116), LY(606) + rh * 0.5f, price_k(u), t, 0, 256) + 12 * u;
            else {
                rupee(LX(116), LY(606), rh, 256);
                x = LX(116) + rupee_w(rh) + 12 * u;
                x += draw_text(x, LY(606) + (rh - 14 * px) * 0.5f - px * 0.5f, px, t, 0xFF2E2416u, 256) + 12 * u;
            }
            float sp = 19 * u / 14.0f;
            draw_text(x, LY(606) + (rh - 14 * sp) * 0.5f, sp, "in your wallet", 0xFF7A6648u, 256);
        }
        /* the wares */
        { float px = 32 * u / 14.0f; draw_text(LX(rx + 4), LY(76), px, "Wares", 0xFF5A3C22u, 256); }
        for (int i = 0; i < v->n; i++) {
            float y = top + i * rowh, h = rowh - 10;
            int sold = v->id[i] <= 1, focus = v->picked ? i == v->pick : i == v->focus;
            int a = sold ? 150 : v->picked && !focus ? 190 : 256;
            if (focus) {
                fill(LX(rx - 6), LY(y - 6), (rw + 12) * u, (h + 12) * u, 0xFFFFC23Cu, 70, 20 * u);   /* glow */
                bordered(LX(rx), LY(y), rw * u, h * u, 16 * u, 4 * u, 0xFFFFC23Cu, 0xFFFFF8E2u, 256);
            }
            /* the ware itself on a plain tile */
            float ich = rowh - 22, icw = ich * 1.25f;
            fill(LX(rx + 8), LY(y + 6), icw * u, ich * u, focus ? 0xFFF3E6C2u : 0xFFE6D5ABu, a, 12 * u);
            char mdl[16]; int hasm = ware_model(v, i, mdl);
            if (g_game_ph && !hasm && i < 16 && g_wicon[i].ok)
                draw_icon(&g_wicon[i], (int)(LX(rx + 8) + (icw * u - g_wicon[i].w) * 0.5f), (int)(LY(y + 6) + (ich * u - g_wicon[i].h) * 0.5f), a, (int)(3 * u));
            if (hasm && !(!v->picked && i == v->focus)) {   /* (the item's own model from the player's dump; the highlighted
                                                            * one turns, drawn each frame below) */
                float side = (ich < icw ? ich : icw) * u;
                const u32 *px = itemicon_get(mdl, (int)ceilf(side), 0, 0.30f, 0, 0.86f);
                if (px) { int n = itemicon_size_of(px); ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, LX(rx + 8) + (icw * u - side) * 0.5f, LY(y + 6) + (ich * u - side) * 0.5f, side, side, a, 0, 0, 1)); }
            }
            const char *name = ware_name(v, i);
            float px = (h > 60 ? 27 : h * 0.45f) * u / 14.0f;
            draw_text(LX(rx + 8 + icw + 20), LY(y) + (h * u - 14 * px) * 0.5f - px * 0.5f, px, name, 0xFF2E2416u, a);
            if (!sold && v->price[i] < 0 && !g_game_ph) {   /* (ST: a price comes from the game's own price call, made while the
                                                          * shopkeeper speaks; right after a save state's load there is none
                                                          * until he does, so a quiet "..." rather than no price) */
                float tw = text_width("...", px);
                draw_text(LX(rx + rw - 20) - tw, LY(y) + (h * u - 14 * px) * 0.5f - px * 0.5f, px, "...", 0xFF8A7A60u, a);
            }
            if (!sold && v->price[i] > 0) {
                char t[16]; snprintf(t, sizeof t, "%d", v->price[i]);
                if (g_dig_ok && g_rupee_w) price_draw(LX(rx + rw - 20), LY(y) + h * u * 0.5f, price_k(u), t, 1, a);   /* (the game's own rupee and digits) */
                else {
                    float tw = text_width(t, px), x = LX(rx + rw - 20) - tw;
                    draw_text(x, LY(y) + (h * u - 14 * px) * 0.5f - px * 0.5f, px, t, 0xFF2E7D32u, a);
                    rupee(x - rupee_w(26 * u) - 8 * u, LY(y) + (h * u - 26 * u) * 0.5f, 26 * u, a);
                }
            }
        }
    }
    /* what a click means (every frame: the hit list starts empty) */
    for (int i = 0; i < v->n; i++) {
        float y = top + i * rowh, h = rowh - 10;
        if (!v->picked && v->id[i] > 1) hit(LX(rx), LY(y), rw * u, h * u, HUD_SHOP + i);
    }
    if ((box || st_say) && v->talking) hit(LX(112), said_y, lw * u, said_h, HUD_SHOP + 102);   /* (a click turns the page) */
    /* the buttons */
    float bth = 52 * u, by = LY(612), gap = 16 * u;
    if (v->talking) {
        float w = ledger_button(0, 0, bth, G_ACTION, "Continue", 0, 0);
        if (!kept) ledger_button(LX(1168) - w, by, bth, G_ACTION, "Continue", 0, 1);
        hit(LX(1168) - w, by, w, bth, HUD_SHOP + 102);
    } else if (v->picked) {
        float w2 = ledger_button(0, 0, bth, G_ROLL, "Put back", 0, 0), w1 = ledger_button(0, 0, bth, G_ACTION, "Buy", 0, 0);
        float x2 = LX(1168) - w2, x1 = x2 - gap - w1;
        if (!kept) { ledger_button(x1, by, bth, G_ACTION, "Buy", v->focus_btn == 0, 1); ledger_button(x2, by, bth, G_ROLL, "Put back", v->focus_btn == 1, 1); }
        hit(x1, by, w1, bth, HUD_SHOP + 100); hit(x2, by, w2, bth, HUD_SHOP + 101);
    } else {
        float w2 = ledger_button(0, 0, bth, G_ROLL, "Leave", 0, 0), w1 = ledger_button(0, 0, bth, G_ACTION, "Pick", 0, 0);
        float x2 = LX(1168) - w2, x1 = x2 - gap - w1;
        if (!kept) { ledger_button(x1, by, bth, G_ACTION, "Pick", 0, 1); ledger_button(x2, by, bth, G_ROLL, "Leave", 0, 1); }
        if (v->focus >= 0) hit(x1, by, w1, bth, HUD_SHOP + v->focus);
        hit(x2, by, w2, bth, HUD_SHOP + 101);
    }
    if (!kept) {   /* this much stays: keep it */
        size_t n = (size_t)g_cw * g_ch;
        if (n > g_lkeep.cap) { free(g_lkeep.px); g_lkeep.px = malloc(n * 4); g_lkeep.cap = g_lkeep.px ? n : 0; }
        g_lkeep.valid = 0;
        if (g_lkeep.px) {
            memcpy(g_lkeep.px, g_canvas, n * 4);
            g_lkeep.key = ledger_key(v, bw, bh, portrait); g_lkeep.cw = g_cw; g_lkeep.ch = g_ch; g_lkeep.valid = 1;
            g_canvas_kept = 1;
        }
    }
    /* the moving pieces: the shopkeeper, and what she says (the game's own message box, at reading size) */
    if (portrait) {
        /* cover the frame: the picture's middle, as wide as the frame's shape allows */
        float fw = (lw - 10) * u, fh = 280 * u;
        int cw = P->w, ch = (int)(P->w * fh / fw);
        if (ch > P->h) { ch = P->h; cw = (int)(P->h * fw / fh); }
        blit(P->px, P->w, P->h, (P->w - cw) / 2, 0, cw, ch, LX(117), LY(87), fw, fh, 256, 13 * u, 0, 0);
    }
    if (box) ROLE(R2D_UI, blit(box, bw, bh, 0, 0, bw, bh, LX(112), said_y, bw * bs, said_h, 256, 0, 0, 1));
    if (st_say) {   /* (Spirit Tracks: the words on a parchment card under the shopkeeper, in the game's font) */
        bordered(LX(112), said_y, lw * u, said_h, 14 * u, 4 * u, 0xFF8A6A3Au, 0xFFFBF3DCu, 256);
        int nl = 0; for (const char *q = say; *q; q++) nl += *q == '\n' && q[1] && q[1] != '\n';
        nl++;
        float lh = 33 * u; if (nl > 4) lh = (said_h - 28 * u) / nl;   /* (two pages of the game's: one card) */
        float px = (lh < 33 * u ? lh / 33.0f * 25.0f : 25.0f) * u / 14.0f, ty = said_y + 14 * u;
        char ln[256]; const char *q = say;
        for (int l = 0; *q && l < 8; l++) {
            int k = 0; while (*q && *q != '\n' && k < 255) ln[k++] = *q++;
            ln[k] = 0; if (*q == '\n') q++;
            if (!k) continue;   /* (a blank line: the game's next page; here the words simply go on) */
            remark_seg(LX(130), ty, px, ln, 1); ty += lh;
        }
    }
    /* Spirit Tracks: the highlighted ware turns in its row; a picked ware comes forward, enlarged and turning, over the list
     * (2026-12-19: "I want the currently selected/hovered over item to spin ... when the player presses to select an
     * item, it focuses the item, enlarging it"). Both turn together (one clock), so a ware keeps its angle as it grows. */
    {
        enum { STEPS = 72 };   /* (one turn in 144 frames: 2.4 s) */
        int step = (int)((g_frames / 2) % STEPS);
        static float zt; static int zrow = -1;   /* (0: in its row .. 1: enlarged; the ware it is) */
        char mdl[16];
        int want = (v->picked || v->going) && ware_model(v, v->pick, mdl) ? v->pick : -1;
        if (want >= 0 && want != zrow) { zrow = want; if (zt > 0.5f) zt = 0.5f; }
        static u64 zlast; float dt = g_frames > zlast && g_frames - zlast < 8 ? (float)(g_frames - zlast) : 1; zlast = g_frames;
        zt += (want >= 0 ? 1 : -1) * dt / 12.0f; if (zt > 1) zt = 1;
        if (zt <= 0) { zt = 0; if (want < 0) zrow = -1; }
        float ich = rowh - 22, icw = ich * 1.25f, side0 = (ich < icw ? ich : icw) * u;
        /* the highlighted ware, turning in its row */
        int hov = !v->picked && ware_model(v, v->focus, mdl) && !(zrow == v->focus && zt > 0) ? v->focus : -1;
        /* (the enlarged pictures: drawn at most 384 px and scaled, on the background thread, from the moment a ware is
         * highlighted, so they are ready, or nearly, when it is picked) */
        float area_h = bottom - top - 104, big = (rw < area_h ? rw : area_h) * u;
        int bigpx = ceil_i(big) < 384 ? ceil_i(big) : 384;
        { int pre = want >= 0 ? want : hov;
          if (pre >= 0 && ware_model(v, pre, mdl)) itemicon_spin_prefetch(mdl, bigpx, STEPS, 0.30f, 0.86f, step + 3); }
        if (hov >= 0 && ware_model(v, hov, mdl)) {
            float x = LX(rx + 8) + (icw * u - side0) * 0.5f, y = LY(top + hov * rowh + 6) + (ich * u - side0) * 0.5f;
            int n = 0; const u32 *px = itemicon_spin(mdl, ceil_i(side0), step, STEPS, 0.30f, 0.86f, &n);
            if (!px) { px = itemicon_get(mdl, ceil_i(side0), 0, 0.30f, 0, 0.86f); n = px ? itemicon_size_of(px) : 0; }
            if (px) ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, x, y, side0, side0, 256, 0, 0, 1));
        }
        /* the picked ware, coming forward */
        if (zrow >= 0 && zt > 0 && zrow < v->n && ware_model(v, zrow, mdl)) {
            float e = zt * zt * (3 - 2 * zt);
            float bx = LX(rx + rw * 0.5f) - big * 0.5f, byy = LY(top + 4) + (area_h * u - big) * 0.5f;
            float sx0 = LX(rx + 8) + (icw * u - side0) * 0.5f, sy0 = LY(top + zrow * rowh + 6) + (ich * u - side0) * 0.5f;
            float sd = side0 + (big - side0) * e, x = sx0 + (bx - sx0) * e, y = sy0 + (byy - sy0) * e;
            /* the list behind it fades back */
            fill(LX(rx - 8), LY(top - 8), (rw + 16) * u, (bottom - top + 8) * u, 0xFFF1E3C0u, (int)(250 * e), 18 * u);
            fill(x + sd * 0.12f, y + sd * 0.12f, sd * 0.76f, sd * 0.76f, 0xFFFFF8E2u, (int)(200 * e), sd * 0.38f);   /* (a soft light behind it) */
            /* (only sharp pictures here, never the row's enlarged (playtest 2026-12-19: "a low quality version of the
             * item initially"): the clock's angle when it is drawn, else the next one along from the last shown, else the
             * nearest drawn before the clock (PH: the background draws every 8th angle first), else the last shown again;
             * the very first, drawn now if the background has none yet) */
            static int bstep = -1; static char bmdl[8];
            if (strcmp(bmdl, mdl)) { bstep = -1; snprintf(bmdl, sizeof bmdl, "%s", mdl); }
            int n = 0; const u32 *px = itemicon_spin_ready(mdl, bigpx, step, STEPS, 0.30f, 0.86f, &n);
            if (px) bstep = step;
            else if (bstep >= 0 && (px = itemicon_spin_ready(mdl, bigpx, bstep + 1, STEPS, 0.30f, 0.86f, &n))) bstep = (bstep + 1) % STEPS;
            else if ((px = itemicon_spin_near(mdl, bigpx, step, STEPS, 0.30f, 0.86f, &n))) {}
            else if (bstep >= 0) px = itemicon_spin_ready(mdl, bigpx, bstep, STEPS, 0.30f, 0.86f, &n);
            if (!px) { px = itemicon_spin_now(mdl, bigpx, step, STEPS, 0.30f, 0.86f, &n); if (px) bstep = step; }
            if (!px) { px = itemicon_get(mdl, ceil_i(side0), 0, 0.30f, 0, 0.86f); n = px ? itemicon_size_of(px) : 0; }
            if (px) ROLE(R2D_NONE, blit(px, n, n, 0, 0, n, n, x, y, sd, sd, 256, 0, 0, 1));
            if (e > 0.6f) {   /* its name and price under it */
                int a = (int)(256 * (e - 0.6f) / 0.4f);
                const char *name = ware_name(v, zrow);
                float tp = 34 * u / 14.0f, ty = byy + big + 8 * u;
                float tw = text_width(name, tp);
                draw_text(LX(rx + rw * 0.5f) - tw * 0.5f, ty, tp, name, 0xFF2E2416u, a);
                if (v->price[zrow] > 0) {
                    char t[16]; snprintf(t, sizeof t, "%d", v->price[zrow]);
                    float pp = 30 * u / 14.0f, pw = text_width(t, pp), rh = 28 * u, rwid = rupee_w(rh);
                    float px0 = LX(rx + rw * 0.5f) - (rwid + 8 * u + pw) * 0.5f, py = ty + 14 * tp + 10 * u;
                    if (g_dig_ok && g_rupee_w) price_draw(LX(rx + rw * 0.5f), py + 14 * pp * 0.5f, price_k(u), t, 2, a);
                    else {
                        rupee(px0, py + (14 * pp - rh) * 0.5f, rh, a);
                        draw_text(px0 + rwid + 8 * u, py, pp, t, 0xFF2E7D32u, a);
                    }
                }
            }
        }
    }
#undef LX
#undef LY
}
/* may this frame keep the ledger as drawn? (asked before the canvas is begun) */
static int ledger_keep_ok(const ShopView *v, u32 *key_out) {
    (void)key_out;
    if (!g_lkeep.valid || !g_lkeep.px || g_lkeep.cw != g_cw || g_lkeep.ch != g_ch) return 0;
    if (strcmp(g_ctx_name ? g_ctx_name : "", "shop")) return 0;   /* (the last frame wasn't the ledger) */
    const LedgerPic *P = &g_lpic[0];
    int portrait = P->px && g_frames - P->frame < 30;
    int bw = 0, bh = 0; const u32 *box = NULL;
    if (g_game_ph) { for (int eng = 0; eng < 2 && !box; eng++) box = text_box_of(g_s2d[eng][0], &bw, &bh); if (!box) bw = bh = 0; }
    else { static char say[1024]; if (st_shop_say(say, sizeof say)) { bw = (int)str_hash(say); bh = 1; } }
    return ledger_key(v, bw, bh, portrait) == g_lkeep.key;
}
/* MARKING A PICTURE (the torch painting on the Isle of Ember, assist.c): the DS
 * shows the painting on the touch screen and the island's map (with the player's
 * notes) above it, to compare. Here they stand side by side at the same size: the
 * map on the left, the painting on the right with the pen cursor on it, and under
 * them what the buttons do and how many of the three marks are made. */
static void place_mark(const u32 *top, int made, int marking) {
    g_ctx_name = "mark";
    int w; const u32 *img = touch_picture(0, &w);
    int ext = (w - 256) / 2;
    backdrop_blur(img, w, 192, 165);
    float gap = g_ch * 0.035f, pw = (g_cw - 3 * gap) * 0.5f, ph = pw * 192 / 256;
    if (ph > g_ch * 0.74f) { ph = g_ch * 0.74f; pw = ph * 256 / 192; }
    float y = g_ch * 0.085f, xl = (g_cw - 2 * pw - gap) * 0.5f, xr = xl + pw + gap;
    framed(top, 256, 192, 0, 0, 256, 192, xl, y, pw, ph, 256);
    const u32 *gpu2d_hd_picture(int *w, int *h, int *scale);
    int hw, hh, hs; const u32 *hd = gpu2d_hd_picture(&hw, &hh, &hs);
    if (hd && hw == w * hs) framed(hd, hw, hh, ext * hs, 0, 256 * hs, 192 * hs, xr, y, pw, ph, 256);
    else framed(img, w, 192, ext, 0, 256, 192, xr, y, pw, ph, 256);
    g_touch_place = (Placed){xr, y, pw / 256, 256, 192, 0, 0};
    g_touch_ok = 1;
    /* captions */
    float h = g_ch * 0.062f, px = h * 0.56f / 16.0f, cy = y + ph + g_ch * 0.03f;
    {   const char *t = "Your map";
        float tw = text_width(t, px) + h * 0.8f, x = xl + (pw - tw) * 0.5f;
        fill(x, cy, tw, h, 0xFF1B1D24u, 200, h * 0.3f);
        draw_text(x + h * 0.4f, cy + (h - 14 * px) / 2 - px, px, t, 0xFFF6F1E4u, 256);
    }
    {   /* [stick] Move   [A] Mark a torch   and three pips */
        float g2 = h * 0.25f, pip = h * 0.42f;
        float w1 = pill(0, 0, h, -1, G_STICK, "Move", 255, 0), w2 = pill(0, 0, h, -1, G_ACTION, "Mark a torch", 255, 0);
        float pw3 = h * 0.4f * 2 + 3 * pip + 2 * pip * 0.5f, tot = w1 + g2 + w2 + g2 + pw3, x = xr + (pw - tot) * 0.5f;
        int a = marking ? 245 : 120;
        pill(x, cy, h, -1, G_STICK, "Move", a, 1); x += w1 + g2;
        pill(x, cy, h, -1, G_ACTION, "Mark a torch", a, 1); x += w2 + g2;
        fill(x, cy, pw3, h, 0xFF1B1D24u, 200, h * 0.3f);
        for (int i = 0; i < 3; i++) {
            float cx = x + h * 0.4f + i * pip * 1.5f, py = cy + (h - pip) * 0.5f;
            fill(cx, py, pip, pip, i < made ? 0xFFF0703Au : 0xFF4A4E5Au, 255, pip * 0.5f);
            if (i < made) fill(cx + pip * 0.28f, py + pip * 0.28f, pip * 0.44f, pip * 0.44f, 0xFFFFE070u, 255, pip * 0.22f);
        }
    }
}

/* THE SHIPYARD (Customize, touch-screen mode 21): the DS shows the ship on the top
 * screen (turned to the part being looked at) and the parts panel on the touch
 * screen. The ship is what this is all about, so it is the big picture here, on the
 * left, at the 3D's own resolution; the panel stands beside it at a reading size,
 * with what the buttons do under it. */
int assist_yard_list(void);
int assist_ship_view(void);
int game_ui_mode(void);
u32 single_touch_rgb(int x, int y) {
    if ((unsigned)x >= 256 || (unsigned)y >= 192) return 0;
    return g_job_touch[y * 256 + x];
}
static void place_shipyard(const u32 *top) {
    g_ctx_name = "shipyard";
    /* the board: dark wood, a little lighter in the middle */
    fill(0, 0, (float)g_cw, (float)g_ch, 0xFF24190Fu, 256, 0);
    fill(g_cw * 0.015f, g_ch * 0.025f, g_cw * 0.97f, g_ch * 0.95f, 0xFF35261Au, 256, g_ch * 0.03f);
    float m = g_ch * 0.05f;
    /* the panel: right, half the height */
    float ps = g_ch * 0.5f / 192.0f, pw = 256 * ps, ph = 192 * ps;
    float px = g_cw - m * 1.2f - pw, py = (g_ch - ph) * 0.45f;
    /* the ship: the rest, on the left, as large as it fits. The 3D alone (the DS's
     * gilt frame is its own here), at the 3D's high resolution when there is one */
    float aw = px - 2.4f * m, ah = g_ch - 2.4f * m - g_ch * 0.08f;   /* (room under it for the set line) */
    float vs = aw / 256; if (ah / 192 < vs) vs = ah / 192;
    float vw = 256 * vs, vh = 192 * vs, vx = m * 1.2f + (aw - vw) * 0.5f, vy = (g_ch - vh - g_ch * 0.08f) * 0.5f;
    float b = g_ch * 0.012f;
    fill(vx - 2 * b + g_ch * 0.006f, vy - 2 * b + g_ch * 0.01f, vw + 4 * b, vh + 4 * b, 0xFF000000u, 110, b * 2.5f);   /* shadow */
    fill(vx - 2 * b, vy - 2 * b, vw + 4 * b, vh + 4 * b, 0xFFE2BE58u, 256, b * 2.5f);   /* gilt */
    fill(vx - b * 0.9f, vy - b * 0.9f, vw + 1.8f * b, vh + 1.8f * b, 0xFF7A5A22u, 256, b * 1.2f);
    int sw = g_s3d_w[0], ext = (sw - 256) / 2;
    int fresh = g_s3d_frame[0] != ~0ull && g_frames - g_s3d_frame[0] < 6;
    int drawn = 0;
    if (fresh) {
        extern u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX];
        extern int g_3d_hd_w[2], g_3d_hd_s[2], g_hd_back, g_hd_front; extern u64 g_hd_used;
        g_hd_used = g_frames; gpu3d_hd_need();
        int hb = g_3d_hd_s[g_hd_back] >= 2 ? g_hd_back : g_hd_front, S = g_3d_hd_s[hb];
        if (S >= 2 && g_3d_hd_w[hb] == sw * S) {
            int hw = 256 * S, hh = 192 * S, x0 = ext * S;
            size_t n = (size_t)hw * hh;
            if (n > g_ocn) { free(g_ocbuf); g_ocbuf = malloc(n * 4); g_ocn = g_ocbuf ? n : 0; }
            if (g_ocbuf) {
                for (int y = 0; y < hh; y++) {
                    const u16 *r = &g_3d_hd[hb][y][x0]; u32 *o = g_ocbuf + (size_t)y * hw;
                    for (int x = 0; x < hw; x++) o[x] = (r[x] & 0x8000) ? rgb555(r[x]) : 0xFFD0B478u;
                }
                blit(g_ocbuf, hw, hh, 0, 0, hw, hh, vx, vy, vw, vh, 256, b, 0, 0);
                drawn = 1;
            }
        }
        if (!drawn && sw >= 256) { blit(g_s3d[0], sw, 192, ext, 0, 256, 192, vx, vy, vw, vh, 256, b, 0, 0); drawn = 1; }
    }
    if (!drawn) blit(top, 256, 192, 0, 0, 256, 192, vx, vy, vw, vh, 256, b, 0, 0);
    {   /* under the ship: how many of its eight parts are of one set (the parts it
         * has on, a pip each, coloured by set; the largest set's count) */
        u32 im = rd32(0x027E0FB4);
        if (im >= 0x02000000u && im < 0x02400000u) {
            int set[8], cnt[9] = {0}, best = 0;
            for (int i = 0; i < 8; i++) { set[i] = (int)rd32(im + 0x28 + 4 * i); if (set[i] < 0 || set[i] > 8) set[i] = 0; cnt[set[i]]++; }
            for (int k = 0; k < 9; k++) if (cnt[k] > best) best = cnt[k];
            static const u32 col[9] = {0xFF9A6A3Cu, 0xFFF2EEE2u, 0xFF7E8C9Au, 0xFFA59E8Eu, 0xFF6E9C5Au, 0xFFB0303Cu, 0xFF2FB0A0u, 0xFF4A62C8u, 0xFFE6BE3Au};
            /* the pips in set order, so a set's pips stand together */
            int ord[8], n = 0;
            for (int k = 0; k < 9; k++) for (int i = 0; i < 8; i++) if (set[i] == k) ord[n++] = k;
            float h = g_ch * 0.05f, tp = h * 0.5f / 14.0f, pip = h * 0.5f, gap = pip * 0.45f;
            const char *t = "Matching parts"; char c[16]; snprintf(c, sizeof c, "%d of 8", best);
            float tw = text_width(t, tp), cw2 = text_width(c, tp), pw8 = 8 * pip + 7 * gap;
            float tot = h * 0.4f + tw + h * 0.4f + pw8 + h * 0.4f + cw2 + h * 0.4f, x = vx + (vw - tot) * 0.5f, y = vy + vh + g_ch * 0.03f;
            fill(x, y, tot, h, 0xFF1B140Cu, 200, h * 0.3f);
            draw_text(x + h * 0.4f, y + (h - 14 * tp) * 0.5f - tp, tp, t, 0xFFD9C79Au, 256);
            float qx = x + h * 0.4f + tw + h * 0.4f, qy = y + (h - pip) * 0.5f;
            for (int i = 0; i < 8; i++) {
                fill(qx + i * (pip + gap), qy, pip, pip, 0xFF000000u, 120, pip * 0.5f);
                fill(qx + i * (pip + gap) + pip * 0.12f, qy + pip * 0.12f, pip * 0.76f, pip * 0.76f, col[ord[i]], 256, pip * 0.38f);
            }
            draw_text(qx + pw8 + h * 0.4f, y + (h - 14 * tp) * 0.5f - tp, tp, c, best == 8 ? 0xFFFFD54Au : 0xFFF1E3C0u, 256);
        }
    }
    ROLE(R2D_UI, framed(g_job_touch, 256, 192, 0, 0, 256, 192, px, py, pw, ph, 256));
    g_touch_place = (Placed){px, py, ps, 256, 192, 1, 0};
    g_touch_ok = 1;
    int list = assist_yard_list();
    {   /* a title over the panel */
        float th = g_ch * 0.06f, tp = th * 0.62f / 14.0f;
        const char *t = list ? "Choose a part" : "Customize your ship";
        draw_text(px + g_ch * 0.008f, py - th - g_ch * 0.01f + (th - 14 * tp) * 0.5f, tp, t, 0xFFF1E3C0u, 256);
    }
    {   /* what the buttons do, under it */
        float h = g_ch * 0.046f, g2 = h * 0.26f, cy = py + ph + g_ch * 0.03f;
        const char *a = list ? "Try on / Attach" : "Open";
        float w1 = pill(0, 0, h, -1, G_STICK, "Choose", 255, 0), w2 = pill(0, 0, h, -1, G_ACTION, a, 255, 0), w3 = pill(0, 0, h, -1, G_ROLL, "Back", 255, 0);
        float tot = w1 + g2 + w2 + g2 + w3, x = px + (pw - tot) * 0.5f;
        if (x + tot > g_cw - m * 0.4f) x = g_cw - m * 0.4f - tot;
        pill(x, cy, h, -1, G_STICK, "Choose", 235, 1); x += w1 + g2;
        pill(x, cy, h, -1, G_ACTION, a, 235, 1); x += w2 + g2;
        pill(x, cy, h, -1, G_ROLL, "Back", 235, 1);
        if (list) {
            float sp = h * 0.42f / 14.0f;
            const char *t = "The first press tries a part on, the second attaches it";
            draw_text(px + (pw - text_width(t, sp)) * 0.5f, cy + h + g_ch * 0.018f, sp, t, 0xFFB9A47Au, 256);
        }
    }
}

/* VIEW SHIP (touch-screen mode 31, at the shipyard or in the Collection): the ship
 * on the touch screen, turned by dragging it, + and - beside it. Here it is the big
 * picture on the left (at the 3D's resolution); the DS's top screen only said to
 * touch the ship, so its place goes to what turns and zooms it here. */
static void place_shipview(void) {
    g_ctx_name = "view ship";
    fill(0, 0, (float)g_cw, (float)g_ch, 0xFF24190Fu, 256, 0);
    fill(g_cw * 0.015f, g_ch * 0.025f, g_cw * 0.97f, g_ch * 0.95f, 0xFF35261Au, 256, g_ch * 0.03f);
    int w; const u32 *img = touch_picture(0, &w);
    int ext = (w - 256) / 2;
    const u32 *gpu2d_hd_picture(int *w, int *h, int *scale);
    int hw, hh, hs; const u32 *hd = gpu2d_hd_picture(&hw, &hh, &hs);
    float m = g_ch * 0.05f, side = g_cw * 0.27f;
    float aw = g_cw - side - 3 * m, ah = g_ch - 2 * m;
    /* (the whole widened picture: its Back button stands out in the widening) */
    float s = aw / w; if (ah / 192 < s) s = ah / 192;
    float pw = w * s, ph = 192 * s, x = m + (aw - pw) * 0.5f, y = (g_ch - ph) * 0.5f;
    (void)ext;
    if (hd && hw == w * hs) framed(hd, hw, hh, 0, 0, hw, hh, x, y, pw, ph, 256);
    else framed(img, w, 192, 0, 0, w, 192, x, y, pw, ph, 256);
    g_touch_place = (Placed){x, y, s, w, 192, 0, 1};
    g_touch_ok = 1;
    /* the card: what turns it, what zooms it, the way back */
    float cx = x + pw + m, cw = g_cw - cx - m, h = g_ch * 0.056f, gap = h * 0.55f;
    float ch = h * 5.6f, cy = (g_ch - ch) * 0.5f;
    fill(cx, cy, cw, ch, 0xFF1B140Cu, 210, h * 0.4f);
    float tp = h * 0.62f / 14.0f;
    draw_text(cx + h * 0.5f, cy + h * 0.35f, tp, "Your ship", 0xFFF1E3C0u, 256);
    float ly = cy + h * 1.45f, lx = cx + h * 0.5f, sp = h * 0.48f / 14.0f;
    int kbm = dialogue_scheme() == DLG_KBM;
    struct { int g; const char *t; } row[3] = {{G_STICK, "Turn it (or drag it)"}, {G_CAM, kbm ? "Zoom out / in" : "Zoom (or the D-pad)"}, {G_ROLL, "Back"}};
    for (int i = 0; i < 3; i++) {
        float gw = glyph(lx, ly, h * 0.8f, row[i].g, 240);
        draw_text(lx + gw + h * 0.35f, ly + (h * 0.8f - 14 * sp) * 0.5f - sp, sp, row[i].t, 0xFFD9C79Au, 256);
        ly += h * 0.8f + gap;
    }
}

void single_compose(void) {
    int seen_cine = 0;   /* (a cutscene's focus only while the field picture says so) */
    g_peek = g_peek_key && g_frames - g_peek_since >= 12;
    (void)tetra_vision();   /* (it follows the course every frame, whichever layout comes next: the opening's returns early) */
    if (!g_canvas) return;
    int a_top = gpu_a_on_top();
    int touch = a_top ? 1 : 0, other = 1 - touch;
    const u32 *top = g_job_top;
    u32 dc_a; memcpy(&dc_a, &g_io9[0], 4);
    int a_has_3d = (dc_a & 8) && (dc_a & 0x100);
    int capture = g_last_capture_frame != ~0ull && g_frames - g_last_capture_frame < 8;
    /* the Collection with its screens swapped (touch-screen mode 31: what you touch is
     * now on the upper screen's engine): the same one board as the Collection */
    int coll_sw = 0;
    { int game_ui_mode(void); coll_sw = game_mode() == 2 && game_ui_mode() == 31; }
    g_touch_ok = 0; g_hud_ok = 0; g_nmoved = 0; g_hud_alpha = 0; g_nhit = 0; g_mini_drawn = 0;
    if (g_hud_press > 0) g_hud_press--;
    double cpt0 = cp_on() ? host_seconds() : 0;
    g_mainl.on = 0;
    { static int env = -1; if (env < 0) { env = getenv("PH_SPLIT") != NULL; if (env) g_split_ok = 1; } }   /* (harness: test the layered path) */
    /* this frame's 2D layers belong to the screens the engines are on now */
    memcpy(g_s2d[0][a_top ? 0 : 1], g_job_a2d, sizeof g_s2d[0][0]);
    memcpy(g_s2d[1][a_top ? 1 : 0], g_job_b2d, sizeof g_s2d[0][0]);
    /* a shop (assist.c knows its wares): the ledger; kept from frame to frame while nothing on it changes */
    ShopView shop;
    /* (Spirit Tracks: also while the game's camera is coming down onto the counter, before its shop screen is up and
     * the screens are captured: assist_st.c, the counter coming) */
    int ledger = g_game_ph ? capture && assist_shop_view(&shop) && shop.n > 0
                           : assist_shop_view(&shop) && (shop.n > 0 || assist_st_shop_early()) && (capture || assist_st_shop_early());
    if (getenv("PH_LEDGERLOG") && !ledger && g_frames % 20 == 0) { ShopView t; int sv = assist_shop_view(&t); fprintf(stderr, "[ledger] f%llu none: capture %d shop %d n %d picked %d\n", (unsigned long long)g_frames, capture, sv, sv ? t.n : -1, sv ? t.picked : -1); }
    if (ledger) {
        /* steadied for the eye: the "waiting for a press" flag is read on alternate
         * frames (the two views take turns), and while a ware is being lifted and
         * described nothing is "focused" yet: it is still the one that was chosen */
        static int talk_hold, last_focus = -1;
        if (shop.talking) talk_hold = 4; else if (talk_hold > 0) { talk_hold--; shop.talking = 1; }
        if (shop.still && !shop.picked) last_focus = shop.focus;
        else if (!shop.picked && last_focus >= 0 && last_focus < shop.n) { shop.focus = last_focus; shop.talking = 1; }
    }
    /* a train board (Alfonzo's Arrange Cars, Linebeck's Purchase Car; trainboard.inc) */
    {   /* (a board's screen being changed to or from while the game's own screens would show: the board stays: tb_where) */
        extern int g_tb_hold; int from, to;
        g_tb_hold = !g_game_ph && !capture && (touch == 1 || coll_sw) && game_mode() == 2 && gs_ui_change(&from, &to) &&
                    (from == 14 || from == 19 || to == 14 || to == 19);
    }
    TrainView tv; int trainb = !g_game_ph && !getenv("PH_NOTRAINBOARD") && assist_train_view(&tv) && menuart_train_load();
    if (trainb) ledger = 0;
    g_train_board = trainb;
    int train_kept = trainb && train_keep_ok(&tv);
    if (!trainb) g_tkeep.valid = 0;
    /* the shipyard board (the shipwright's Customize; shipboard.inc) */
    YardView sv; int shipb = g_game_ph && !trainb && !getenv("PH_NOSHIPBOARD") && assist_yard_view(&sv) && menuart_ship_load();
    if (shipb) ledger = 0;
    g_yard_board = shipb;
    int ship_kept = shipb && ship_keep_ok(&sv);
    if (!shipb) g_skeep.valid = 0;
    int ledger_kept = ledger && ledger_keep_ok(&shop, NULL) && !getenv("PH_LEDGERFULL");
    { static int lg = -1; if (lg < 0) lg = getenv("PH_LEDGERLOG") != NULL;
      if (lg && ledger) fprintf(stderr, "[ledger] f%llu kept %d: n %d picked %d pick %d focus %d btn %d talking %d still %d\n", (unsigned long long)g_frames, ledger_kept, shop.n, shop.picked, shop.pick, shop.focus, shop.focus_btn, shop.talking, shop.still); }
    if (train_kept) canvas_restore(g_tkeep.px);
    else if (ship_kept) canvas_restore(g_skeep.px);
    else if (ledger_kept) canvas_restore(g_lkeep.px);
    else canvas_begin(g_split_ok);   /* (transparent: the presentation puts black, or the main picture, under it) */
    if (cp_on()) g_cp[0] += host_seconds() - cpt0;
    /* the opening at sea before the title (course demo_title until the title's
     * object appears at 027E0E20) */
    /* (the title object's pointer stays set after the title has gone, through play and
     * into the next opening after Save and Quit: only a live object, by its type's
     * table at +0, with the logo up, counts. Otherwise the opening's upper camera
     * showed as "the title", with the logo missing) */
    u32 tob = gs_title_object();
    int title_live = tob >= 0x02000000u && tob < 0x02400000u && rd32(tob) == RGN(0x021897D8u, 0x02189858u, 0x02188A98u, 0x0218AE78u) && (rd8(tob + 0x14) & 0xFF) != 0;   /* (+0x14: 0 while the opening plays: after Save and Quit the object lives through it, and the opening comes back when the title idles; 2, 4 with the logo up) */
    int one_view = capture && course_is("demo_title") && !title_live;
    /* the title (the logo over the sky): the DS shows the logo's sky above and the
     * ship's deck below from two cameras that don't continue each other, so stacked
     * they showed a seam. The upper camera's shot alone is the picture (rendered as
     * wide as the canvas); the port letters the prompt and the copyright line the
     * lower screen carried (the DS's "Touch the screen!" is part of that shot) */
    int title_view = capture && course_is("demo_title") && title_live && !getenv("PH_TITLESTITCH");
    int fish_view = capture && g_game_ph && course_is("sea_fishing") && !getenv("PH_FISHUNION");   /* (place_fish_view) */
    int salv_view = capture && g_game_ph && course_is("sea_salvage") && !getenv("PH_SALVUNION");   /* (place_blend_view) */
    int view_k = title_view ? 0 : 1;   /* the screen a one-screen view shows */
    if (g_seam_cam && !fish_view) view_k = g_seam_k;
    /* ONE CAMERA (setting "Two-screen scenes"): a scene the DS splits over both
     * screens (fights, some cutscenes) drawn as one picture from the lower screen's
     * camera, widened to take in what the upper screen showed (gpu3d.c g_3d_union);
     * PH_UNION="sx,sy,cy" overrides the framing */
    /* a train board (Alfonzo's Arrange Cars, Linebeck's Purchase Car; trainboard.inc) */
    g_ledger_on = ledger; g_shop_ledger = ledger;
    if (!ledger) g_lkeep.valid = 0;
    int one_cam = 0;
    {
        extern float g_3d_view_sx, g_3d_view_sy, g_3d_view_cy; extern int g_3d_union;
        static int env = -1; static float ux = 2, uy = 2, uc = 1;
        if (env < 0) { const char *u = getenv("PH_UNION"); env = u != NULL; if (u) sscanf(u, "%f,%f,%f", &ux, &uy, &uc); }
        static int oc_env = -2; if (oc_env == -2) { const char *e = getenv("PH_ONECAM"); oc_env = e ? atoi(e) : -1; }   /* (harness: force the setting) */
        int want_one = oc_env >= 0 ? oc_env : g_one_camera;
        /* Spirit Tracks' opening and title (the train demo under the logo): the two
         * halves don't meet cleanly there, so the seam camera, whatever the setting */
        int st_title = !g_game_ph && gs_mode() == GS_STARTUP && oc_env < 0;
        if (st_title) want_one = 2;
        one_cam = capture && (want_one || env) && !course_is("demo_title") && !course_is("boss_pluck") && !fish_view && !salv_view;
        /* SEAM CAMERA (2): one camera aimed at the line where the two screens meet:
         * the lower screen's camera with its view moved up by cy (in screen heights)
         * and widened by s, drawn from the lower screen's own list only. The game's
         * culling follows the changed view, so the list holds what that camera sees;
         * nothing from the other screen's list is merged (Spirit Tracks stages
         * separate copies of a model per screen, which merging showed twice), and the
         * other screen's renders are skipped. Drawn from the upper list (g_seam_k 0)
         * the view moves down by cy instead: the same camera when the two screens
         * continue each other. PH_SEAM="s,cy" overrides the framing, PH_SEAMK the list. */
        static float ss0 = 1.5f, sc0 = 1.0f; static int seam_env = -1;
        if (seam_env < 0) { const char *e = getenv("PH_SEAM"); seam_env = e != NULL; if (e) { sscanf(e, "%f,%f", &ss0, &sc0); g_seam_scale = ss0; g_seam_cy = sc0; } }
        float ss = st_title ? ss0 : g_seam_scale, sc = st_title ? sc0 : g_seam_cy;
        g_seam_cam = one_cam && want_one == 2 && !env;
        /* Spirit Tracks' opening and title draw the upper list (the logo is in it); everything else the lower one.
         * Set every frame: it was set to 1 outside the title and never back, so any frame before the title that
         * wasn't the start-up mode (the boot screens) left the title on the lower list, and the logo was missing */
        g_seam_k = st_title ? 0 : 1;
        { const char *e = getenv("PH_SEAMK"); if (e) g_seam_k = atoi(e); }
        /* Spirit Tracks outside its opening (build 21: no stacked halves in fights or cutscenes): the seam
         * camera on the lower screen's list at scale 2, which takes in exactly what both screens showed, as one
         * picture. Measured per scene (twin-notes 71): the lower list has Link and the boss in every fight and
         * cutscene tried, the upper one leaves Link out (Stagnox, Cragma, Skeldritch). Scenes where only the upper
         * screen's list holds something that matters, with the two screens one tall view, keep the halves
         * (st_halves_scene) */
        /* (PH too: its lower screen's list has Link; the upper one's view cut him off) */
        if (g_seam_force_k >= 0) g_seam_k = g_seam_force_k;
        if (!g_game_ph && !st_title && g_seam_cam && st_halves_scene()) one_cam = g_seam_cam = 0;
        /* Spirit Tracks' shop counter (UI 16; nightly 7): the two screens are two shots, the shopkeeper over a close-up
         * of the wares on the counter, and the game takes a ware's tap where the close-up draws it. The seam camera's
         * view of the lower list (scale 2) showed the counter at half the size, so a ware had to be clicked about twice
         * as far from the screen's foot as it was drawn (the red potion halfway up the screen). The DS's two shots */
        if (!g_game_ph && !st_title && game_mode() == 2 && game_ui_mode() == 16) one_cam = g_seam_cam = 0;
        {   /* halves that aren't one camera (the shop's portrait over its counter): the
             * DS's two halves, until the scene changes (a new course or map) */
            extern int g_union_good; static int bad, off, good_seen; static u32 scene;
            u32 sc = gs_scene_key();
            if (sc != scene || !capture) { scene = sc; bad = 0; off = 0; good_seen = 0; }
            /* only a scene whose halves never fit (two different shots) goes back to the halves;
             * one that fitted keeps one camera through frames that don't (a boss fight's
             * moving parts: gpu3d.c keeps the last good map), never stacked */
            if (one_cam && !g_seam_cam && !off) {
                if (g_union_good == 1) { bad = 0; good_seen = 1; }
                else if (g_union_good == 0 && !good_seen && ++bad > 45) off = 1;
            }
            { static int ul = -1; if (ul < 0) ul = getenv("PH_UNIONLOG") != NULL;
              if (ul && g_frames % 30 == 0) { extern float g_union_ytop, g_3d_view_sy, g_3d_view_cy; fprintf(stderr, "[union] f%llu capture %d one_cam %d seam %d good %d bad %d off %d seen %d ytop %.2f view %.2f %.2f\n", (unsigned long long)g_frames, capture, one_cam, g_seam_cam, g_union_good, bad, off, good_seen, g_union_ytop, g_3d_view_sy, g_3d_view_cy); } }
            if (off && !g_seam_cam) one_cam = 0;
        }
        if (ledger) one_cam = g_seam_cam = 0;
        /* the title (Spirit Tracks: the logo is part of the 3D, the same on both screens): the seam framing
         * that suits the opening's flight puts the logo against the top edge, so once the logo is up
         * (gpu3d.c g_3d_cam_alt) the view eases to the screens' own centre, a little wider: sky above the
         * logo, the tower and the track below it, the prompt over the grass */
        float vs = ss, vc = sc;
        if (st_title && g_seam_cam) {
            extern int g_3d_cam_alt; static float k; static u64 kf;
            if (g_frames != kf) { kf = g_frames; k += ((g_3d_cam_alt >= 4 ? 1.0f : 0.0f) - k) * 0.06f; if (k < 0.002f) k = 0; if (k > 0.998f) k = 1; }
            float ts = 2.2f; { const char *e = getenv("PH_TITLEVIEW"); if (e) ts = (float)atof(e); }
            vs = ss + (ts - ss) * k; vc = sc * (1.0f - k);
        }
        if (g_seam_cam) { g_3d_union = 0; g_3d_view_sx = vs; g_3d_view_sy = vs; g_3d_view_cy = g_seam_k ? vc : -vc;
                          g_union_params[0] = vs; g_union_params[1] = vs; g_union_params[2] = vc; }   /* (params: the lower screen's place, for touches) */
        else if (one_cam) {
            /* fitted to the scene: from the lower screen's bottom edge up to how high the
             * upper screen's picture reaches in this camera (gpu3d.c g_union_ytop), eased */
            extern float g_union_ytop; static float fs = 2, fc = 1; static u64 ff;
            if (!env && g_frames != ff) {
                ff = g_frames;
                /* the highest reach of the last two seconds (the boss comes and goes, the
                 * view shouldn't pump with it): grows within a second, shrinks slowly */
                static float hist[120]; static int hn;
                hist[hn++ % 120] = g_union_ytop;
                float top = 0; for (int i = 0; i < 120 && i < hn; i++) if (hist[i] > top) top = hist[i];
                top += 0.10f; if (top < 1.6f) top = 1.6f; if (top > 6.0f) top = 6.0f;
                float ts = (top + 1) * 0.5f, tc = (top - 1) * 0.5f;
                float k = ts > fs ? 0.06f : 0.015f;
                fs += (ts - fs) * k; fc += (tc - fc) * k;
                ux = uy = fs; uc = fc;
            }
            g_3d_union = 1; g_3d_view_sx = ux; g_3d_view_sy = uy; g_3d_view_cy = uc; g_union_params[0] = ux; g_union_params[1] = uy; g_union_params[2] = uc; }
        else { g_3d_union = 0; g_3d_view_sx = 1; g_3d_view_sy = 1; g_3d_view_cy = 0; }
    }
    { extern float g_3d_zoom; static float z = 1; const char *ze = getenv("PH_OPZOOM");
      float want = one_view && course_is("demo_title") ? (ze ? (float)atof(ze) : 1.35f) : 1.0f;
      if (title_view) { const char *tz = getenv("PH_TITLEZOOM"); want = tz ? (float)atof(tz) : 1.5f; }   /* (the logo with sky round it, room for the words) */
      int vision = tetra_vision();
      if (vision) {   /* the DS's picture across the whole width (a third larger at 16:9), its top and bottom cut */
          float m = (float)g_cw * 192.0f / ((float)g_ch * 256.0f);
          if (m < 1) m = 1; if (m > 1.34f) m = 1.34f;
          want = 1.0f / m;
      }
      z += (want - z) * 0.25f; if (fabsf(z - want) < 0.01f || vision) z = want; g_3d_zoom = z; }
    { /* one view with the views alternating: skip the top renders (they halve the frame
       * time there). If the bottom picture stops being fresh, the parity was wrong */
      extern int g_3d_skip_parity; static int par = 0; static u64 flipped;
      int alt = g_s3d_seen[0] != ~0ull && g_s3d_seen[1] != ~0ull && g_frames - g_s3d_seen[0] < 4 && g_frames - g_s3d_seen[1] < 4;
      extern int g_3d_union;
      /* (one camera too: it draws on the lower screen's turn only, from that list and the
       * upper one's kept polygons: half the drawing of rendering both) */
      if ((one_view || title_view || g_seam_cam || g_3d_union) && alt && !getenv("PH_NOSKIP3D")) {
          if (g_s3d_frame[view_k] != ~0ull && g_frames - g_s3d_frame[view_k] >= 3 && g_3d_skip_parity >= 0 && g_frames - flipped >= 8) { par ^= 1; flipped = g_frames; }
          g_3d_skip_parity = par;
      } else g_3d_skip_parity = -1; }
    for (int k = 0; k < g_nljobs; k++)
        if (g_ljobs[k].out == g_job_hud && g_ljobs[k].done && !a_top) { memcpy(g_hudw, g_job_hud, sizeof g_hudw); g_hudw_w = g_ljobs[k].w; }

    static int slog = -1; if (slog < 0) slog = getenv("PH_SINGLELOG") != NULL;
    if (slog) fprintf(stderr, "[single] f%llu menu want=%d bg=%d,%d w=%d,%d cov=%d,%d a2d=%d\n", (unsigned long long)g_frames,
        g_want_menu, g_menu_bg[0], g_menu_bg[1], job_width(g_job_mb[0]), job_width(g_job_mb[1]), coverage(g_job_mb[0]), coverage(g_job_mb[1]), a_2d_coverage());
    int fs_bgw = g_want_fs ? job_width(g_job_fs_bg) : 0;
    int fs_cover = 0;
    if (fs_bgw) for (int y = 0; y < 192; y += 4) for (int x = 0; x < fs_bgw; x += 4) fs_cover += (g_job_fs_bg[y * fs_bgw + x] >> 24) == 0xFF;
    /* the pause screen in a scene shown through one camera (a boss fight): the game stops its 3D and shows
     * a captured, striped copy on both screens, which fell through to the touch screen alone (the
     * stacked look, stripes and all). The last one-camera picture stays, darkened as the field is behind
     * the pause screen elsewhere, with the pause screen's own buttons over it at full height */
    static u64 oc_seen; static int oc_pause, oc_fish;   /* (oc_fish: the scene was fishing's view, place_fish_view) */
    { int assist_paused(void); int p = g_game_ph && game_mode() == 2 && assist_paused();
      if (!p) oc_pause = 0; else if (!oc_pause && g_frames - oc_seen < 12) oc_pause = 1; }
    if (trainb) {   /* Spirit Tracks' train boards (trainboard.inc): the whole window */
        place_trainboard(&tv, train_kept);
    } else if (shipb) {   /* the shipyard board (shipboard.inc): the whole window */
        place_shipboard(&sv, ship_kept);
    } else if (oc_pause && g_s3d_frame[1] != ~0ull) {
        g_oc_pause = 1; if (oc_fish) place_fish_view(touch); else place_one_camera(touch); g_oc_pause = 0;
        g_ctx_name = "one camera, paused";
        fill(0, 0, (float)g_cw, (float)g_ch, 0xFF000000u, 128, 0);   /* the field darkened, as behind the pause elsewhere */
        float bs = (float)g_ch / 192.0f, ox = (g_cw - 256 * bs) * 0.5f;
        g_touch_place = (Placed){ox, 0, bs, 256, 192, touch, 0};
        g_touch_ok = 1;
        /* the game draws this pause's buttons in its 3D (two-screen scenes have no free backgrounds), and
         * the second came out half drawn; the port draws both where the game's are (a click or the focus
         * ring there still reaches the game's own) */
        static const struct { int y0, y1; const char *t; } btn[2] = {{47, 87, "Continue"}, {105, 145, "Save and Quit"}};
        for (int b = 0; b < 2; b++) {
            float x = ox + 48 * bs, y = btn[b].y0 * bs, w = 160 * bs, h = (btn[b].y1 - btn[b].y0) * bs;
            fill(x + bs, y + bs * 1.5f, w, h, 0xFF000000u, 90, h * 0.18f);          /* shadow */
            fill(x, y, w, h, 0xFF5A4614u, 255, h * 0.18f);                          /* rim */
            fill(x + 2 * bs, y + 2 * bs, w - 4 * bs, h - 4 * bs, 0xFFC9B259u, 255, h * 0.14f);   /* the gold plate */
            fill(x + 3 * bs, y + 3 * bs, w - 6 * bs, (h - 6 * bs) * 0.45f, 0xFFDCC874u, 255, h * 0.12f);   /* its light upper half */
            float px = h * 0.42f / 16.0f, tw = text_width(btn[b].t, px);
            draw_text(x + (w - tw) * 0.5f + px, y + (h - 14 * px) * 0.5f, px, btn[b].t, 0xFF2E2208u, 120);   /* (a soft drop) */
            draw_text(x + (w - tw) * 0.5f, y + (h - 14 * px) * 0.5f - px, px, btn[b].t, 0xFF3A2A0Au, 255);
        }
    } else
    if (!capture && game_mode() == 3 && fs_bgw && fs_cover * 16 >= 48 * (fs_bgw / 4) * 15) {
        /* FILE SELECT: one wooden board, as wide as the screen. The title logo (the top
         * screen's content) sits on the left, the file list (what you touch) on the
         * right at a reading size; no screen boundary anywhere. */
        g_ctx_name = "fileselect";
        { static int once; const char *d = getenv("ST_FSBGDUMP"); if (d && !once) { once = 1; int write_png(const char *, const u32 *, int, int); write_png(d, g_job_fs_bg, fs_bgw, 192); fprintf(stderr, "[fs] board %d wide\n", fs_bgw); } }
        /* the board scaled to cover the canvas (a widened tiled BG would repeat its grain) */
        float bs = (float)g_ch / 192.0f;
        if (g_game_ph) {
            if ((float)g_cw / fs_bgw > bs) bs = (float)g_cw / fs_bgw;
            ROLE(R2D_UI, blit(g_job_fs_bg, fs_bgw, 192, 0, 0, fs_bgw, 192, (g_cw - fs_bgw * bs) * 0.5f, (g_ch - 192 * bs) * 0.5f, fs_bgw * bs, 192 * bs, 256, 0, 0, 0));
        } else {   /* Spirit Tracks' triangles and zigzag edges repeat within 256 px: tiled across at full height,
                    * so the zigzags stay the board's top and bottom edges */
            /* (one 16 px period of it, from the middle: the layer is shaded toward its own left and
             * right edges, which would band if whole screens were tiled; the board's ends get a
             * shading of their own) */
            /* (drawn once and kept: it is the same every frame, and the strips scaled with the filter and the ends'
             * 2 x 10% one-pixel blends took most of the file screen's frame. Playtest 2026-12-21: "The file select
             * screen is a bit laggy still"; his perf log: 14.4 ms a frame there, 9.5 of it this composition) */
            static struct { u32 *px; size_t cap; u64 key; int cw, ch; } keep;
            const int sw = 16, sx0 = fs_bgw / 2 - sw / 2;
            u64 key = 1469598103934665603ull ^ (u64)fs_bgw ^ ((u64)g_cw << 20) ^ ((u64)g_ch << 40) ^ ((u64)g_hd2d << 60) ^ ((u64)tf_active() << 62) ^ ((u64)g_hd2d_style << 56);
            for (int y = 0; y < 192; y++) for (int x = sx0; x < sx0 + sw; x++) key = (key ^ g_job_fs_bg[y * fs_bgw + x]) * 1099511628211ull;
            size_t n = (size_t)g_cw * g_ch;
            if (keep.px && keep.key == key && keep.cw == g_cw && keep.ch == g_ch) { memcpy(g_canvas, keep.px, n * 4); touched_all(); }
            else {
                float tw = sw * bs, x = g_cw * 0.5f - tw * 0.5f;
                while (x > 0) x -= tw;
                for (; x < g_cw; x += tw) ROLE(R2D_UI, blit(g_job_fs_bg, fs_bgw, 192, sx0, 0, sw, 192, x, 0, tw, 192 * bs, 256, 0, 0, 0));
                int ew = (int)(g_cw * 0.10f);
                for (int k = 0; k < ew; k++) {   /* the ends darken a little, as the DS panel's do */
                    float t = 1.0f - (float)k / ew; int a = (int)(64.0f * t * t);
                    if (a <= 0) continue;
                    fill((float)k, 0, 1, (float)g_ch, 0xFF0E2A10u, a, 0);
                    fill((float)(g_cw - 1 - k), 0, 1, (float)g_ch, 0xFF0E2A10u, a, 0);
                }
                if (n > keep.cap) { free(keep.px); keep.px = malloc(n * 4); keep.cap = keep.px ? n : 0; }
                if (keep.px) { memcpy(keep.px, g_canvas, n * 4); keep.key = key; keep.cw = g_cw; keep.ch = g_ch; }
            }
        }
        int side = g_cw >= g_ch * 1.6f;
        float m = g_ch * 0.04f;
        float ts = side ? g_ch * 0.80f / 192 : g_ch * 0.66f / 192;
        float tw = 256 * ts, th = 192 * ts;
        float tx = side ? g_cw - m - tw : (g_cw - tw) * 0.5f, ty = side ? (g_ch - th) * 0.5f : g_ch - m - th;
        ROLE(R2D_UI, blit(g_job_fs_touch, 256, 192, 0, 0, 256, 192, tx, ty, tw, th, 256, 0, 0, 1));
        g_touch_place = (Placed){tx, ty, ts, 256, 192, touch, 0};
        g_touch_ok = 1;
        int x0, y0, x1, y1;
        if (content_box(g_job_fs_top, &x0, &y0, &x1, &y1)) {
            int w = x1 - x0, h = y1 - y0;
            float aw = side ? tx - 2 * m : g_cw - 2 * m, ah = side ? g_ch - 2 * m : ty - 2 * m;
            float ls = aw / w; if (ah / h < ls) ls = ah / h; if (ls > ts * 1.15f) ls = ts * 1.15f;
            float lx = side ? m + (aw - w * ls) * 0.5f : (g_cw - w * ls) * 0.5f;
            float ly = side ? (g_ch - h * ls) * 0.46f : m + (ah - h * ls) * 0.5f;
            if (!g_game_ph) {   /* the frieze's window: a dark wooden frame with a shadow, like the file panels */
                float f = ls * 4.0f, r = ls * 3.0f;
                fill(lx - f + ls * 3, ly - f + ls * 4, w * ls + 2 * f, h * ls + 2 * f, 0xFF0A1A08u, 90, r);
                fill(lx - f, ly - f, w * ls + 2 * f, h * ls + 2 * f, 0xFF4A2A12u, 256, r);
            }
            ROLE(R2D_UI, blit(g_job_fs_top, 256, 192, x0, y0, w, h, lx, ly, w * ls, h * ls, 256, 0, 0, 1));
        }
        {   /* the port's settings, from the file screen too: a button in the corner
             * with the key / buttons that open them anywhere */
            int sch = dialogue_scheme();
            const char *k = sch == DLG_KBM ? "Esc" : sch == DLG_PS ? "PS" : sch == DLG_NS ? "Home" : "Guide";
            float h = g_ch * 0.062f, px = h * 0.56f / 16.0f, kp = h * 0.5f / 16.0f * 1.6f;
            float kw = text_width(k, kp) + h * 0.6f, ww = text_width("Settings", px);
            float w = h * 0.2f + kw + h * 0.25f + ww + h * 0.35f, x = g_ch * 0.03f, y = g_ch * 0.03f;
            fill(x, y, w, h, 0xFF1B1D24u, 200, h * 0.3f);
            float kx = x + h * 0.2f, ky = y + h * 0.13f, kh = h * 0.74f;
            fill(kx, ky + kh * 0.08f, kw, kh, 0xFF15130Fu, 190, kh * 0.22f);
            fill(kx, ky, kw, kh * 0.92f, 0xFFEDE6D2u, 256, kh * 0.22f);
            draw_text(kx + (kw - text_width(k, kp)) * 0.5f, ky + (kh * 0.92f - 16 * kp) * 0.5f + kp, kp, k, 0xFF2A241Au, 256);
            draw_text(kx + kw + h * 0.25f, y + (h - 14 * px) / 2 - px, px, "Settings", 0xFFF6F1E4u, 256);
            hit(x, y, w, h, HUD_SETTINGS);
        }
    } else if (!capture && touch == 0 && a_has_3d && assist_ship_view() && !getenv("PH_NOYARD")) {
        place_shipview();
    } else if (!capture && touch == 0 && a_has_3d && !coll_sw) {
        /* FIELD: the 3D view with the HUD; the top screen is the map (or a text box, or nothing) */
        int bx0, by0, bx1, by1;
        int kind = classify_top(top, &bx0, &by0, &bx1, &by1);
        int halted = gs_msg_halted();
        int made = 0, marking = 0, mark = kind == TOP_PICTURE && assist_mark_scene(&made, &marking);
        static int story_was;
        int story = g_game_ph ? ph_story(top) : (kind == TOP_TEXT || kind == TOP_EMPTY) && st_story(a_top);
        if (story && g_game_ph) place_story(story_was ? (a_top ? g_job_a2d : g_job_b2d) : NULL);   /* (the words' layers are drawn from the frame after) */
        else if (story) place_story(story_was ? (a_top ? g_job_a2d : g_job_b2d) : NULL);   /* (the same: from the first letter) */
        else if (mark) place_mark(top, made, marking);
        else { place_main(0); edge_cover(); st_bar_sides(); cinema_bars(); }
        story_was = story;
        if (mark || story) {}
        else if (kind == TOP_TEXT) {
            g_ctx_name = "field+text";
            /* the message box at the top of the picture, just under the hearts row and
             * clear of the item icon, still well above reading size */
            int w, h;
            const u32 *box = message_box(a_top ? g_job_a2d : g_job_b2d, &w, &h);
            if (box) {
                float s = (float)g_ch / 192.0f * 0.8f;
                if (w * s > g_cw * 0.62f) s = g_cw * 0.62f / w;
                ROLE(R2D_UI, blit(box, w, h, 0, 0, w, h, (g_cw - w * s) * 0.5f, g_ch * 0.10f, w * s, h * s, 250, 0, 0, 1));
            }
        } else if (kind == TOP_PICTURE) {
            g_ctx_name = "field";
            /* the corner map belongs to play: it fades with the picture and stays out
             * of cutscenes (letterboxed by window 0) */
            u16 mb; memcpy(&mb, &g_io9[0x6C], 2);
            int mf = (mb >> 14) & 3 ? (mb & 31) > 16 ? 16 : (mb & 31) : 0;
            u16 wv; memcpy(&wv, &g_io9[0x44], 2);
            int cine = (dc_a & 0x2000) && ((wv >> 8) > 8 || ((wv & 0xFF) < 184 && (wv & 0xFF) > (wv >> 8)));
            { extern int g_cine_now; g_cine_now = cine; seen_cine = 1; }   /* (gl3d's cutscene focus) */
            int alpha = 256 * (16 - mf) / 16;
            /* fade the corner map while Link (or what the action prompt points at)
             * is under it, so it never hides him */
            int under = 0;
            {
                float h = mini_h(), w = h * 244 / 170, x = mini_x(w), y = mini_top();
                float lx, ly; assist_link_screen(&lx, &ly);
                const Placed *p = &g_touch_place;
                float X = p->x + (lx + (p->wide ? g_screen_wide_ext : 0)) * p->s, Y = p->y + ly * p->s;
                float m = g_ch * 0.06f;   /* his body around the measured point */
                /* (not at sea: the ship is in the middle of the view, and Link's field position is
                 * stale there; with the larger map sizes it put him "under" the map and the map
                 * faded for the whole voyage) */
                if (!(g_game_ph && course_is("sea")) && X > x - m && X < x + w + m && Y > y - m * 2 && Y < y + h + m * 0.5f) under = 1;
                float ax, ay; const char *verb;
                if (assist_prompt(&ax, &ay, &verb)) {
                    float AX = p->x + (ax + (p->wide ? g_screen_wide_ext : 0)) * p->s, AY = p->y + ay * p->s;
                    if (AX > x - m && AX < x + w + m && AY > y - m && AY < y + h + m * 2) under = 1;
                }
            }
            {   /* aiming an item (a boomerang's path, a bombchu's, a reticle): the whole view is the
                 * player's to point at, so the corner map makes room */
                float ax, ay; int apath;
                if (assist_aim(&ax, &ay, &apath)) under = 2;
                /* answers to a question (speech bubbles at the right of the touch screen, where the
                 * map sits): it steps aside until one is picked */
                int assist_answers_up(void);
                if (assist_answers_up()) under = 2;
                /* the place-name card on entering (ST): over the map or its labels, they step aside */
                int c0, c1, c2, c3;
                if (place_card(&c0, &c1, &c2, &c3)) {
                    float h = mini_h(), w = h * 244 / 170, x = mini_x(w), y = mini_top(); const Placed *p = &g_touch_place;
                    float X0 = p->x + (c0 + (p->wide ? g_screen_wide_ext : 0)) * p->s, X1 = p->x + (c2 + (p->wide ? g_screen_wide_ext : 0)) * p->s;
                    float Y0 = p->y + c1 * p->s, Y1 = p->y + c3 * p->s, lab = g_ch * 0.062f * 3.5f;   /* (the labels' room left of the map) */
                    if (X1 > x - lab && X0 < x + w && Y1 > y && Y0 < y + h) under = 2;
                }
            }
            float want = under == 2 ? 0.0f : under ? 0.18f : 1.0f;
            g_mini_aside = under == 2;
            g_mini_fade += (want - g_mini_fade) * 0.18f;
            /* only in play itself: a panel the game puts over the field (the Slate,
             * ...) is a screen of its own, without the map or the port's HUD */
            int game_ui_mode(void);
            int assist_paused(void);
            int play = game_ui_mode() == 1 && !assist_paused();   /* (the pause screen is no play: no corner map, no HUD) */
            if (!play) g_ctx_name = "panel";
            g_hud_alpha = !halted && !cine && !g_peek && !g_iris && play ? alpha : 0;
            if (g_peek) minimap(top, 1, alpha);
            else if ((course_is("sea") || (!halted && !cine && !g_iris)) && alpha > 0 && !g_mini_hidden && play) minimap(top, 0, (int)(alpha * g_mini_fade));
            if (!g_peek) top_remark(top);
            if (!g_game_ph && !g_peek) top_look(top, alpha, cine);
            /* (at sea the DS keeps the chart up through talk and the spyglass view:
             * Ciela adding a newly found island to it, Linebeck's remarks; it stays
             * in the corner) */
        } else g_ctx_name = "field (no map)";
    } else if (!capture && touch == 1 && a_has_3d && game_ui_mode() == 21 && !course_is("sea") && a_2d_coverage() < 70 &&
               !getenv("PH_NOYARD")) {
        /* (the shipyard's Customize: at sea the Collection is mode 21 too, with the sea's 3D on the upper screen, and
         * was shown as the shipyard's board; on land too where the field's 3D stays on under it. Customize's upper
         * screen is mostly the ship (2D over 15% of it), the Collection's is its panel (all of it)) */
        place_shipyard(top);
    } else if (!capture && (touch == 1 || coll_sw) && (a_2d_coverage() > 70 || coll_sw) && g_want_menu &&
               job_width(g_job_mb[0]) && job_width(g_job_mb[1]) &&
               coverage(g_job_mb[0]) >= 95 && coverage(g_job_mb[1]) >= 95) {
        /* TWO-SCREEN MENU (Collection, ...): one board across the screen, what the
         * top screen shows on its left half, what you touch on its right half */
        g_ctx_name = "menu";
        float s = g_cw / 544.0f; if (g_ch / 224.0f < s) s = g_ch / 224.0f;
        int W = (int)(g_cw / s + 0.999f), H = (int)(g_ch / s + 0.999f);
        if (W > 768) W = 768; if (H > 400) H = 400;
        /* (Spirit Tracks' letters: the upper screen's lowest background is no panel but the picture itself, the
         * map a letter marks; taken for the board it was lost, and its top rows ran along the board's top edge.
         * When it doesn't look like the touch screen's panel, the board is the touch screen's alone and the
         * upper screen's background is shown whole with the rest of that screen) */
        int top_pic = 0;
        if (!g_game_ph) {
            long m[2][3] = {{0}};
            for (int k = 0; k < 2; k++) for (int y = 36; y < 156; y += 6) for (int x = 24; x < 232; x += 6) {
                u32 v = g_job_mb[k][y * 256 + x];
                m[k][0] += (v >> 16) & 255; m[k][1] += (v >> 8) & 255; m[k][2] += v & 255;
            }
            long d = labs(m[0][0] - m[1][0]) + labs(m[0][1] - m[1][1]) + labs(m[0][2] - m[1][2]);
            top_pic = d / (20 * 35) > 90;   /* (mean colours, summed over the three channels) */
        }
        /* (and a model the upper screen shows in 3D, the Collection's treasures and train parts: the 3D isn't in
         * the layers above, so the upper screen goes in whole, as drawn, 3D included, when its picture differs
         * from those layers put together) */
        int top3d = 0;
        int gpu3d_last_polys(void);
        if (!g_game_ph && a_top && a_has_3d && job_width(top) == 256 && gpu3d_last_polys() > 0) {
            int diff = 0;
            for (int y = 0; y < 192; y += 2) for (int x = 0; x < 256; x += 2) {
                u32 c = g_job_mc[0][y * 256 + x], want = (c >> 24) ? c : g_job_mb[0][y * 256 + x], got = top[y * 256 + x];
                int d = abs((int)((want >> 16) & 255) - (int)((got >> 16) & 255)) + abs((int)((want >> 8) & 255) - (int)((got >> 8) & 255)) + abs((int)(want & 255) - (int)(got & 255));
                diff += d > 48;
            }
            top3d = diff > 40;
        }
        if (top3d) top_pic = 1;
        build_board(top_pic ? g_job_mb[1] : g_job_mb[0], g_job_mb[1], W, H);
        ROLE(R2D_UI, blit(g_board, W, H, 0, 0, W, H, 0, 0, W * s, H * s, 256, 0, 0, 0));
        float y0 = (H - 192) * 0.5f, xl = W * 0.25f - 128, xr = W * 0.75f - 128;
        if (top3d) framed(top, 256, 192, 0, 0, 256, 192, xl * s, y0 * s, 256 * s, 192 * s, 256);
        else {
            if (top_pic) ROLE(R2D_UI, framed(g_job_mb[0], 256, 192, 0, 0, 256, 192, xl * s, y0 * s, 256 * s, 192 * s, 256));
            ROLE(R2D_UI, blit(g_job_mc[0], 256, 192, 0, 0, 256, 192, xl * s, y0 * s, 256 * s, 192 * s, 256, 0, 0, 1));
        }
        /* the touch screen's corner buttons (Back, Exit) go to the board's corners */
        static u32 mc[256 * 192];
        memcpy(mc, g_job_mc[1], sizeof mc);
        float m = g_ch * 0.035f;
        for (int side = 0; side < 2; side++) {
            int x0, x1;
            int y0b = 160;
            int ok = corner_button(g_job_mobj, side, &x0, &x1, &y0b);
            if (slog) {
                int lo = 256, hi = -1, top = 999;
                for (int y = 140; y < 192; y++) for (int k = 0; k < 40; k++) { int x = side ? 255 - k : k; if (g_job_mobj[y * 256 + x] >> 24) { if (x < lo) lo = x; if (x > hi) hi = x; if (y < top) top = y; } }
                fprintf(stderr, "[single] corner %d ok=%d lo=%d hi=%d top=%d\n", side, ok, lo, hi, top);
            }
            if (!ok) continue;
            int w = x1 - x0, h = 192 - y0b;
            float dx = side ? g_cw - m - w * s : m, dy = g_ch - m - h * s;
            ROLE(R2D_UI, blit(g_btn[side], 256, 192, x0, y0b, w, h, dx, dy, w * s, h * s, 256, 0, 0, 1));
            g_moved[g_nmoved++] = (Moved){x0, y0b, x1, 192, dx, dy, s};
            for (int y = y0b; y < 192; y++) for (int x = x0; x < x1; x++) if (g_btn[side][y * 256 + x] >> 24) mc[y * 256 + x] = 0;
        }
        /* what the DS cut at its screen edges (Spirit Tracks' page tabs, half out of sight) sits in the
         * middle of the board here: it fades out as if tucked under the board, not sliced */
        if (!g_game_ph)
            for (int y = 0; y < 192; y++)
                for (int k = 0; k < 10; k++)
                    for (int side = 0; side < 2; side++) {
                        u32 *p = &mc[y * 256 + (side ? 255 - k : k)];
                        u32 a = *p >> 24;
                        if (a) { a = a * (u32)(k + 1) / 11u; *p = (*p & 0x00FFFFFFu) | (a ? a : 1) << 24; }
                    }
        ROLE(R2D_UI, blit(mc, 256, 192, 0, 0, 256, 192, xr * s, y0 * s, 256 * s, 192 * s, 256, 0, 0, 1));
        g_touch_place = (Placed){xr * s, y0 * s, s, 256, 192, 1, 0};
        g_touch_ok = 1;
    } else if (!capture && (touch == 1 ? a_2d_coverage() > 70 : !a_has_3d)) {
        /* TWO-PANE MENU (Collection, ...): both screens are menu panels. One menu
         * with the information on the left and what you touch on the right, both
         * large enough to read, over the menu's own background. */
        g_ctx_name = "menu";
        backdrop_blur(g_job_touch, 256, 192, 110);
        float gap = g_ch * 0.03f, pw = (g_cw - 3 * gap) * 0.5f, ph = pw * 192 / 256;
        if (ph > g_ch - 2 * gap) { ph = g_ch - 2 * gap; pw = ph * 256 / 192; }
        float y = (g_ch - ph) * 0.5f, xl = (g_cw - 2 * pw - gap) * 0.5f, xr = xl + pw + gap;
        ROLE(R2D_UI, framed(top, 256, 192, 0, 0, 256, 192, xl, y, pw, ph, 256));
        ROLE(R2D_UI, framed(g_job_touch, 256, 192, 0, 0, 256, 192, xr, y, pw, ph, 256));
        g_touch_place = (Placed){xr, y, pw / 256, 256, 192, 1, 0};
        g_touch_ok = 1;
    } else if (!capture && touch == 1 && a_has_3d) {
        /* MAP ON THE TOUCH SCREEN: the map is the picture, the game a small window */
        /* The map at full height on the left (its Memo/Erase tools stay clear), the
         * live game view in the column that leaves on the right. */
        g_ctx_name = "map";
        float s = (float)g_ch / 192.0f, mw = 256 * s;
        float colx = mw, colw = g_cw - mw;
        if (!g_game_ph && game_ui_mode() == 9) {
            /* THE SPIRIT FLUTE: Link playing (the upper screen, with its row of pipes) is the picture; the
             * buttons are the notes (the legend over the picture, single_draw_flute; assist_st.c plays them) */
            /* (as a single-screen game shows it: the whole picture, Link playing in the wide view at the chosen resolution,
             * the pipes at its foot. The upper screen here is engine A's picture, 3D and all, so it is placed as the field
             * is: high resolution and wide. It was the DS's 256 x 192 picture, 4:3 and blocky: playtest) */
            g_ctx_name = "flute";
            (void)colx; (void)colw; (void)s;
            place_flute(touch);
        } else {
        backdrop_blur(top, 256, 192, 150);   /* the game, blurred, behind everything */
        ROLE(R2D_UI, blit(g_job_touch, 256, 192, 0, 0, 256, 192, 0, 0, mw, (float)g_ch, 256, 0, 0, 0));
        g_touch_place = (Placed){0, 0, s, 256, 192, 1, 0};
        g_touch_ok = 1;
        if (colw > g_ch * 0.2f) {
            float pw = colw - g_ch * 0.05f, ph = pw * 192 / 256;
            framed(top, 256, 192, 0, 0, 256, 192, colx + (colw - pw) * 0.5f, g_ch * 0.04f, pw, ph, 256);
        }
        }
    } else if (ledger) {
        place_ledger(&shop, ledger_kept);
    } else if (capture && course_is("boss_pluck") && g_s3d_frame[0] != ~0ull && g_frames - g_s3d_frame[0] < 6) {
        /* TWO VIEWS (Crayk): the arena (the touch screen) is the picture; Crayk's eye view (the top
         * screen) is a round bubble, the way the fight presents it: you watch Link through the
         * invisible boss's eye. While the top screen tells his entrance (the intro camera, high over
         * the arena, the name card) the top screen is the picture, whole: it was in the bubble,
         * small. It ends when the top camera drops to his eye (the camera manager's +8 camera under
         * 5 units up; the entrance camera is ~19 up, his eye ~1.5-1.8) or the player has Link
         * (PlayerControl +0x7C); after that the bubble stays, except through a long loss of control
         * with the top camera off his eye (the fight's end). Playtests 2026-12-21: the arena was
         * the DS-sized picture (low resolution); "I want the camera to show Crayk when his title
         * card is on screen" and his eye view in the bubble; and the fight ran slowly once the
         * views were high resolution (read back from the graphics card and converted every frame:
         * ~25 ms a frame at 8x). Now the main picture stays on the card (pov_card) and the bubble is
         * the DS-sized eye view, scaled smoothly. */
        static u64 ctl_at; static int ctl_room = -1;
        int top_eye = 0;
        {   u32 pc = rd32(0x027E0FB8u);
            int ctl = pc >= 0x02000000u && pc < 0x02400000u && rd8(pc + 0x7C);
            int room = (int)rd8(rd32(0x027E09A4u) + 0x0A);   /* (a new visit starts over) */
            if (room != ctl_room || g_frames < ctl_at) { ctl_room = room; ctl_at = 0; }
            if (ctl) ctl_at = g_frames;
            u32 cm = rd32(0x027E0F64u), c8 = cm >= 0x02000000u && cm < 0x02400000u ? rd32(cm + 8) : 0;
            if (c8 >= 0x02000000u && c8 < 0x02400000u) top_eye = (s32)rd32(c8 + 0x264) < 5 * 4096;
        }
        int eye = getenv("PH_POVEARLY") || top_eye || (ctl_at && g_frames - ctl_at < 240);
        g_ctx_name = eye ? "pov" : "pov intro";
        int main_k = eye ? 1 : 0, w = g_s3d_w[main_k];
        float s = (float)g_ch / 192.0f, dw = w * s;
        if (main_k == 0 && dw < g_cw) { s = (float)g_cw / w; dw = (float)g_cw; }   /* (the entrance covers the canvas) */
        if (!pov_card(main_k, (g_cw - dw) * 0.5f, (g_ch - 192 * s) * 0.5f, dw, 192 * s))
            place_view_at(main_k, 1, (g_cw - dw) * 0.5f, (g_ch - 192 * s) * 0.5f, dw, 192 * s);
        g_touch_place = (Placed){(g_cw - w * s) * 0.5f, 0, s, w, 192, touch, 1};
        g_touch_ok = eye;
        draw_hud(touch);
        if (!eye) goto pov_done;
        float d = g_ch * 0.40f, bx = g_cw - d - g_ch * 0.035f, by = g_ch * 0.36f;   /* (under the item icon and its "Put Away") */
        int tw = g_s3d_w[0];
        float rim = g_ch * 0.012f;
        u32 ring[1] = {0xFF2A2018u};
        blit(ring, 1, 1, 0, 0, 1, 1, bx - rim * 1.6f + g_ch * 0.006f, by - rim * 1.6f + g_ch * 0.01f, d + rim * 3.2f, d + rim * 3.2f, 90, 0, 1, 0);   /* shadow */
        blit(ring, 1, 1, 0, 0, 1, 1, bx - rim, by - rim, d + 2 * rim, d + 2 * rim, 256, 0, 1, 0);                                             /* rim */
        /* the square middle of the eye view, filling the circle */
        blit(g_s3d[0], tw, 192, (tw - 192) / 2, 0, 192, 192, bx, by, d, d, 256, 0, 1, 0);
        pov_done:;
    } else if (capture && !g_game_ph && course_is("b_last23") && (st_last_bubble() || st_lower_box()) &&
               g_s3d_frame[0] != ~0ull && g_s3d_frame[1] != ~0ull && g_frames - g_s3d_frame[0] < 6 && g_frames - g_s3d_frame[1] < 6) {
        /* TWO VIEWS (Spirit Tracks, Malladus's last fight, b_last23): once Link is the player's, the DS's two screens
         * are two shots: a close shot from behind Link and Zelda up at Malladus (the upper screen) over the arena (the
         * lower one). The arena is the picture, wide and at the chosen resolution; the close shot is a bubble, as
         * Crayk's eye view is in Phantom Hourglass. Before that his entrance is one tall view over both screens and stays
         * the halves (below), and in the talk that follows only the lower screen holds anything (below). Chosen
         * 2026-12-22 from a mockup: "this looks better overall". */
        int bubble = st_last_bubble();
        g_ctx_name = bubble ? "last fight" : "last fight talk";
        int w = g_s3d_w[1];
        float s = (float)g_ch / 192.0f, dw = w * s;
        if (dw < g_cw) { s = (float)g_cw / w; dw = (float)g_cw; }   /* (cover the canvas) */
        float ox = (g_cw - dw) * 0.5f, oy = (g_ch - 192 * s) * 0.5f;
        static int povk = -1; if (povk < 0) { const char *e = getenv("ST_LASTPOV"); povk = e ? atoi(e) : 1; }
        if (!pov_card(1, ox, oy, dw, 192 * s)) place_view_at(1, povk, ox, oy, dw, 192 * s);
        g_touch_place = (Placed){ox, oy, s, w, 192, touch, 1};
        g_touch_ok = 1;
        if (!bubble) {
            /* THE TALK before the fight (Zelda and Link, "You distract Malladus ..."): the upper screen is only sky, the
             * two of them and the text box are the lower screen's; as the halves the box covered their faces. The lower
             * screen whole, its text box at the foot */
            {   /* its text box, built from its own sprites (box palette 14, words 15, page arrow 13) on the engine showing the
                 * lower screen: with 3D on both screens in turn the box is in neither the 2D layers nor the 3D pictures here.
                 * Kept from the last frame it was found (the engines trade screens every frame) */
                static u32 bimg[256 * 192]; static int have, kr[4];
                int r[4]; int assist_st_touch_msgbox(int r[4]);
                int gpu2d_obj_image(int, int, u32 *, int, int, int *, int *);
                if (assist_st_touch_msgbox(r)) {
                    int e = gpu_a_on_top() ? 1 : 0;
                    static u32 px[64 * 64];
                    memset(bimg, 0, sizeof bimg);
                    for (int i = 127; i >= 0; i--) {   /* (sprite 0 drawn last: on top) */
                        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
                        int pal = o[5] >> 4;
                        if ((o[1] & 3) == 2 || pal < 13) continue;
                        int x = (o[2] | o[3] << 8) & 0x1FF, y = o[0], w, h;
                        if (x >= 256) x -= 512; if (y >= 192) y -= 256;
                        if (x >= r[2] || y >= r[3] || !gpu2d_obj_image(e, i, px, 64, 64, &w, &h) || x + w <= r[0] || y + h <= r[1]) continue;
                        for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < w; xx++) {
                            int X = x + xx, Y = y + yy; u32 c = px[yy * w + xx];
                            if (X >= 0 && X < 256 && Y >= 0 && Y < 192 && (c >> 24)) bimg[Y * 256 + X] = c;
                        }
                    }
                    memcpy(kr, r, sizeof kr); have = 1;
                } else if (!st_lower_box()) have = 0;
                if (have) {
                    int bw = kr[2] - kr[0], bh = kr[3] - kr[1];
                    float bs = (float)g_ch / 192.0f * 0.8f;
                    if (bw * bs > g_cw * 0.62f) bs = g_cw * 0.62f / bw;
                    ROLE(R2D_UI, blit(bimg, 256, 192, kr[0], kr[1], bw, bh, (g_cw - bw * bs) * 0.5f, g_ch * 0.96f - bh * bs, bw * bs, bh * bs, 256, 0, 0, 1));
                }
            }
            goto last_done;
        }
        draw_hud(touch);
        /* the close shot: the DS-sized upper picture's 4:3 middle, in a framed bubble at the top right */
        float bh = g_ch * 0.34f, bw = bh * 4 / 3, mg = g_ch * 0.035f, bx = g_cw - bw - mg, by = mg;
        float rim = g_ch * 0.008f;
        u32 shade[1] = {0xFF000000u}, ring[1] = {0xFFB8A878u};
        blit(shade, 1, 1, 0, 0, 1, 1, bx - rim + g_ch * 0.006f, by - rim + g_ch * 0.01f, bw + 2 * rim, bh + 2 * rim, 90, 0, 1, 0);
        blit(ring, 1, 1, 0, 0, 1, 1, bx - rim, by - rim, bw + 2 * rim, bh + 2 * rim, 256, 0, 1, 0);
        int tw = g_s3d_w[0];
        blit(g_s3d[0], tw, 192, (tw - 256) / 2, 0, 256, 192, bx, by, bw, bh, 256, 0, 1, 0);
        /* the upper screen's text box (Zelda's lines in the fight) at the top, clear of the bubble */
        for (int eng = 0; eng < 2; eng++) {
            int tbw, tbh; const u32 *box = text_box_of(g_s2d[eng][0], &tbw, &tbh);
            if (!box) continue;
            float bs = (float)g_ch / 192.0f * 0.8f, room = bx - 2 * mg;
            if (tbw * bs > room) bs = room / tbw;
            ROLE(R2D_UI, blit(box, tbw, tbh, 0, 0, tbw, tbh, mg + (room - tbw * bs) * 0.5f, g_ch * 0.10f, tbw * bs, tbh * bs, 250, 0, 0, 1));
            break;
        }
        last_done:;
    } else if (title_view && g_s3d_frame[0] != ~0ull && g_frames - g_s3d_frame[0] < 6) {
        g_ctx_name = "title";
        int w = g_s3d_w[0];
        float s = (float)g_ch / 192.0f, dw = w * s;
        if (dw < g_cw) { s = (float)g_cw / w; dw = (float)g_cw; }   /* (cover the canvas) */
        place_view(0, (g_cw - dw) * 0.5f, (g_ch - 192 * s) * 0.5f, dw, 192 * s);
        {   /* a click anywhere is a touch on the (unseen) lower screen */
            float ts = fmaxf((float)g_cw / 256, (float)g_ch / 192);
            g_touch_place = (Placed){(g_cw - 256 * ts) * 0.5f, (g_ch - 192 * ts) * 0.5f, ts, 256, 192, touch, 0};
            g_touch_ok = 1;
        }
        draw_title_words();
    } else if (fish_view && ((g_s3d_frame[0] != ~0ull && g_frames - g_s3d_frame[0] < 6) || (g_s3d_frame[1] != ~0ull && g_frames - g_s3d_frame[1] < 6))) {
        place_fish_view(touch); oc_seen = g_frames; oc_fish = 1;   /* (the pause keeps it, as one camera's) */
    } else if (salv_view && g_s3d_frame[1] != ~0ull && g_frames - g_s3d_frame[1] < 6) {
        g_ctx_name = "salvage";
        int w = g_s3d_w[1];
        float s = (float)g_ch / 192.0f, dw = w * s;
        if (dw < g_cw) { s = (float)g_cw / w; dw = (float)g_cw; }   /* (cover the canvas) */
        /* the dive is the lower screen's camera (the upper one watches the ship from the surface); the game builds the
         * sea round the arm only as wide as the DS screen, so the wide picture's sides showed the bare backdrop (light
         * blue panels beside the dark water): the sides are the deep sea's colour instead */
        static int dk = -2; if (dk == -2) { const char *e = getenv("PH_SALVK"); dk = e ? atoi(e) : -1; }
        if (dk == 2) place_blend_view((g_cw - dw) * 0.5f, (g_ch - 192 * s) * 0.5f, dw, 192 * s);   /* (tests) */
        else place_view(dk >= 0 ? dk : 1, (g_cw - dw) * 0.5f, (g_ch - 192 * s) * 0.5f, dw, 192 * s);
        float l = g_cw * 0.5f - 128 * s, r = g_cw * 0.5f + 128 * s, oy = (g_ch - 192 * s) * 0.5f;
        if (dk < 0 && dw > 256 * s + 2) {
            fill(0, 0, l, (float)g_ch, 0xFF081233u, 256, 0); fill(r, 0, g_cw - r, (float)g_ch, 0xFF081233u, 256, 0);
        }
        /* the lower screen's own 2D over the dive (the arm's hearts, the depth line, Back), and a text box from either */
        for (int eng = 0; eng < 2; eng++) {
            int bw, bh; const u32 *box = text_box_of(g_s2d[eng][0], &bw, &bh);
            if (box) {
                float bs = (float)g_ch / 192.0f * 0.8f;
                if (bw * bs > g_cw * 0.62f) bs = g_cw * 0.62f / bw;
                blit(box, bw, bh, 0, 0, bw, bh, (g_cw - bw * bs) * 0.5f, g_ch * 0.10f, bw * bs, bh * bs, 250, 0, 0, 1);
            }
        }
        if (game_mode() == 2) draw_hud(touch);   /* (the lower screen's own sprites: the arm's hearts, its depth line, Back) */
        g_touch_place = (Placed){(g_cw - w * s) * 0.5f, (g_ch - 192 * s) * 0.5f, s, w, 192, touch, 1};
        g_touch_ok = 1;
    } else if (one_view && g_s3d_frame[1] != ~0ull && g_frames - g_s3d_frame[1] < 6) {
        /* ONE VIEW (the opening at sea before the title): the two screens' cameras
         * don't continue each other there, so a stitched picture shows a seam. The
         * lower screen's shot is the picture, rendered as wide as the canvas. */
        g_ctx_name = "one view";
        int k = 1;
        int w = g_s3d_w[k];
        float s = (float)g_ch / 192.0f, dw = w * s;
        if (dw < g_cw) { s = (float)g_cw / w; dw = (float)g_cw; }   /* (cover the canvas) */
        place_view(k, (g_cw - dw) * 0.5f, (g_ch - 192 * s) * 0.5f, dw, 192 * s);
        g_touch_place = (Placed){(g_cw - w * s) * 0.5f, (g_ch - 192 * s) * 0.5f, s, w, 192, touch, 1};
        g_touch_ok = 1;
    } else if (one_cam && ((g_s3d_frame[0] != ~0ull && g_frames - g_s3d_frame[0] < 6) || (g_s3d_frame[1] != ~0ull && g_frames - g_s3d_frame[1] < 6))) {
        place_one_camera(touch); oc_seen = g_frames; oc_fish = 0;
    } else if (capture && g_s3d_frame[0] != ~0ull && g_s3d_frame[1] != ~0ull &&
               g_frames - g_s3d_frame[0] < 6 && g_frames - g_s3d_frame[1] < 6) {
        /* ONE TALL VIEW: the top screen continues the bottom one upward. Each half is
         * rendered wide enough that the two stacked make a 16:9 picture. */
        g_ctx_name = "stitched";
        float s = (float)g_ch / 384.0f;
        for (int k = 0; k < 2; k++) {
            int w = g_s3d_w[k];
            blit(g_s3d[k], w, 192, 0, 0, w, 192, (g_cw - w * s) * 0.5f, k * 192 * s, w * s, 192 * s, 256, 0, 0, 0);
        }
        /* each screen's own 2D layers (HUD, text, logos) over its half; engine B's
         * capture bitmaps are left out, they only redisplay the other 3D frame */
        feather_seam(g_ch / 2, g_ch / 192 > 1 ? g_ch / 192 : 1);   /* one DS pixel: halves come from alternate frames, so only soften the cut */
        int playing = game_mode() == 2;
        for (int k = 0; k < 2; k++)
            for (int eng = 1; eng >= 0; eng--) {
                if (playing && k == 1) continue;   /* the HUD is drawn full size below */
                ROLE(R2D_UI, blit(g_s2d[eng][k], 256, 192, 0, 0, 256, 192, (g_cw - 256 * s) * 0.5f, k * 192 * s, 256 * s, 192 * s, 256, 0, 0, 1));
            }
        g_touch_place = (Placed){(g_cw - 256 * s) * 0.5f, 192 * s, s, 256, 192, touch, 0};
        g_touch_ok = 1;
        if (playing) {
            /* in a fight the HUD (hearts, item, Menu/Items, boss name) keeps the size
             * and place it has everywhere else */
            draw_hud(touch);
        }
    } else {
        /* everything else for now: the touch screen as the picture */
        g_ctx_name = capture ? "dual-3d" : "2d";
        place_main(touch);
    }
    {   /* the focus rings fade with the touch screen (the game's own fades: master brightness) */
        u16 mb; memcpy(&mb, &g_io9[(touch ? 0x400 : 0) + 0x6C], 2);
        int mf = mb & 31; if (mf > 16) mf = 16;
        g_ring_a = ((mb >> 14) & 3) == 1 || ((mb >> 14) & 3) == 2 ? 256 * (16 - mf) / 16 : 256;
    }
    {   /* the answer the action button would pick: a ring around its bubble */
        int cx, cy;
        if (g_touch_ok && assist_choice(&cx, &cy)) {
            const Placed *p = &g_touch_place;
            float X = (float)(cx - 52 + (p->wide ? g_screen_wide_ext : 0)), Y = (float)(cy - 13);
            float x = p->x + X * p->s, y = p->y + Y * p->s, w = 104 * p->s, h = 26 * p->s, t = g_ch * 0.007f;
            focus_ring(x, y, w, h, t);
        }
    }
    {   /* menu focus (assist.c): a ring around the focused button / item */
        int x0, y0, x1, y1, dx;
        if ((g_touch_ok || g_hud_ok) && assist_focus(&x0, &y0, &x1, &y1, &dx)) {
            /* (scenes through one camera draw the touch screen's sprites full size over the view (draw_hud): the ring
             * goes where they are, not on the view's own mapping of the touch screen. Spirit Tracks' Tower lobby, "Do you
             * want to go back to the entrance?": the ring sat on the message's words) */
            const Placed *p = g_hud_ok ? &g_hud_place : &g_touch_place;
            /* (... unless nothing of the HUD is there: a target in the touch screen's 3D, the shop's wares on its counter
             * (nightly 7), is where the scene draws that screen) */
            if (g_hud_ok && g_touch_ok && g_hud_img) {
                int cx = (x0 + x1) / 2 + (g_hud_place.wide ? dx : 0), cy = (y0 + y1) / 2;
                if (cx >= 0 && cy >= 0 && cx < g_hud_place.w && cy < 192 && !(g_hud_img[cy * g_hud_place.w + cx] >> 24)) p = &g_touch_place;
            }
            float X0 = p->x + (x0 + (p->wide ? dx : 0)) * p->s, Y0 = p->y + y0 * p->s, s = p->s;
            for (int i = 0; i < g_nmoved; i++) {   /* a piece drawn elsewhere (menu corner buttons) */
                const Moved *m = &g_moved[i];
                if (x0 >= m->x0 - 2 && x1 <= m->x1 + 2 && y0 >= m->y0 - 2 && y1 <= m->y1 + 2) { X0 = m->dx + (x0 - m->x0) * m->s; Y0 = m->dy + (y0 - m->y0) * m->s; s = m->s; }
            }
            float w = (x1 - x0) * s, h = (y1 - y0) * s, t = g_ch * 0.008f, pad = g_ch * 0.006f;
            float x = X0 - pad, y = Y0 - pad; w += 2 * pad; h += 2 * pad;
            focus_ring(x, y, w, h, t);
        }
    }
    if (game_mode() == 2) { draw_pen(); draw_surface_pen(); draw_aim(); }
    if (game_mode() == 2) { void single_draw_flute(void); single_draw_flute(); }
    if (game_mode() == 2) draw_map_icon(); else g_map_icon = 0;
    { double t = cp_on() ? host_seconds() : 0; if (game_mode() == 2) draw_field_hud(); draw_rub(); if (cp_on()) g_cp[4] += host_seconds() - t; }
    if (game_mode() == 2) draw_prompt();   /* (over the HUD's own buttons: the corner map's Map / Hide covered "Speak" beside it) */
    if (game_mode() == 2) draw_rail_marks();
    if (!seen_cine) { extern int g_cine_now; g_cine_now = 0; }
    draw_fold();
    draw_inspector();
    draw_toast();
    g_want_fs = !capture && game_mode() == 3;
    g_want_menu = !capture && (touch == 1 || coll_sw) && game_mode() == 2;
    {   /* the next frame's needs, from what this one showed */
        int kind = classify_top(top, &(int){0}, &(int){0}, &(int){0}, &(int){0});
        g_need = 0;
        if (capture) {
            /* stitched / bubble: engine A changes screens every frame, so next frame it
             * is on the other one: its 2D layers there, or the HUD if that is the bottom */
            g_need |= NEED_B2D | (a_top ? NEED_HUD : NEED_A2D);
            g_wide_touch_off = strcmp(g_ctx_name, "dual-3d") != 0;
        } else {
            g_need |= NEED_TOP;
            if (touch == 1) g_need |= NEED_TOUCH | NEED_A2D;             /* menus, map */
            if (!a_has_3d) g_need |= NEED_TOUCH;                         /* 2D-only screens */
            if (kind == TOP_TEXT) g_need |= a_top ? NEED_A2D : NEED_B2D; /* the message box */
            if (!strcmp(g_ctx_name, "storybook")) g_need |= a_top ? NEED_A2D : NEED_B2D;   /* (the narration, however short) */
            if (g_bar_linger && !a_top) g_need |= NEED_A2D;              /* Spirit Tracks' menu bar, carried to the edges */
            if (!strcmp(g_ctx_name, "flute")) g_need |= NEED_FLUTE | NEED_A2D | NEED_B2D;   /* the flute's pipes over its own 3D; each screen's 2D (the touch screen's text box) */
            g_wide_touch_off = 0;
        }
    }
    note_bg_layers();
    request_jobs(other);   /* for the next frame */
    if (cp_on()) {
        static double tot; static int n; tot += host_seconds() - cpt0;
        if (++n == 300) {
            char b[256]; int o = snprintf(b, sizeof b, "[comp] %dx%d %s:", g_cw, g_ch, g_ctx_name);
            double sum = 0; for (int i = 0; i < 5; i++) { o += snprintf(b + o, sizeof b - o, " %s %.2f", g_cpn[i], g_cp[i] / n * 1e3); sum += g_cp[i]; g_cp[i] = 0; }
            fprintf(stderr, "%s, other %.2f, total %.2f ms\n", b, (tot - sum) / n * 1e3, tot / n * 1e3); tot = 0; n = 0;
        }
    }
    canvas_end();
    /* stitched scenes want a wider 3D picture than the field view */
    {
        int last_view = !strncmp(g_ctx_name ? g_ctx_name : "", "last fight", 10);   /* (Malladus's last fight: one screen's view, as Crayk's) */
        int want = one_view || one_cam || title_view ? (int)(g_cw * 192.0f / g_ch + 0.5f) + 2
                 : capture && !course_is("boss_pluck") && !last_view ? (int)(g_cw * 384.0f / g_ch + 0.5f) : -1;
        g_3d_ext_override = ledger ? 0 : want < 0 ? -1 : ((want - 256) / 2 > 256 ? 256 : (want - 256) / 2);
    }
}

/* ------------------------------------------------------------- public */
void single_init(int cw, int ch) {
    if (cw > 4096) cw = 4096;   /* (the blitter's column tables) */
    g_cw = cw; g_ch = ch;
    free(g_canvas);
    g_canvas = calloc((size_t)cw * ch, 4);
    memset(g_dnow, 0, sizeof g_dnow); g_dnow_all = 1; g_dacc_all = 1; g_dshown_all = 1;
}
/* the whole picture in memory (the canvas over the main layer): for screenshots,
 * thumbnails, the menu's backdrop and the harness. It is put together on each call
 * (millions of pixels): not for every frame - single_size() answers "how big". */
const u32 *single_canvas(int *w, int *h) { *w = g_cw; *h = g_ch; return g_canvas ? flat() : NULL; }
int single_size(int *w, int *h) { *w = g_cw; *h = g_ch; return g_canvas != NULL; }
/* the canvas as drawn: premultiplied, over the main layer if there is one */
const u32 *single_overlay(int *w, int *h) { *w = g_cw; *h = g_ch; return g_canvas; }
const char *single_context(void) { return g_ctx_name; }
/* the map key: held, it shows the big map (after a moment, so a tap doesn't flash it);
 * tapped, it switches the corner map off or on */
void single_set_peek(int on) {
    if (on && !g_peek_key) { g_peek_key = 1; g_peek_since = g_frames; }
    else if (!on && g_peek_key) {
        g_peek_key = 0;
        if (g_frames - g_peek_since < 12) g_mini_hidden ^= 1;
        g_peek = 0;
    }
}
int single_minimap_hidden(void) { return g_mini_hidden; }

int single_touch(float cx, float cy, int *tx, int *ty) {
    for (int i = 0; i < g_nmoved; i++) {
        const Moved *m = &g_moved[i];
        float X = (cx - m->dx) / m->s + m->x0, Y = (cy - m->dy) / m->s + m->y0;
        if (X >= m->x0 && X < m->x1 && Y >= m->y0 && Y < m->y1) { *tx = (int)X; *ty = (int)Y; return 1; }
    }
    if (g_hud_ok) {   /* a HUD element under the point takes the touch */
        const Placed *h = &g_hud_place;
        int X = (int)((cx - h->x) / h->s), Y = (int)((cy - h->y) / h->s);
        if (X >= 0 && Y >= 0 && X < h->w && Y < 192 && (g_hud_img[Y * h->w + X] >> 24)) {
            *tx = h->wide ? gpu2d_wide_to_ds(h->engine, X, Y) : X; *ty = Y; return 1;
        }
    }
    if (!g_touch_ok) return 0;
    const Placed *p = &g_touch_place;
    if (cy < p->y && cy >= 0) cy = p->y;   /* above a stitched scene: the touch screen's top edge */
    float X = (cx - p->x) / p->s, Y = (cy - p->y) / p->s;
    if (X < 0 || Y < 0 || X >= p->w || Y >= p->h) return 0;
    int ix = (int)X, iy = (int)Y;
    *tx = p->wide ? gpu2d_wide_to_ds(p->engine, ix, iy) : ix;
    *ty = iy;
    return 1;
}

/* ------------------------------------------------------------- settings menu */
/* Drawn with the compositor's helpers into the menu's own buffer (any layout): the
 * game's last picture blurred behind a parchment board, tabs, rows, a help line and
 * the buttons for this device. */
#include "settings.h"
void single_set_minimap_hidden(int h) { g_mini_hidden = h ? 1 : 0; }
MenuBox g_menu_board;   /* where the board was drawn (a click outside it closes the menu) */
static float menu_chip(float x, float y, float h, const char *t, int draw) {
    float px = h * 0.5f / 16.0f * 1.6f, w = text_width(t, px) + h * 0.7f;
    if (w < h) w = h;
    if (draw) {
        fill(x, y + h * 0.08f, w, h, 0xFF15130Fu, 160, h * 0.22f);
        fill(x, y, w, h * 0.92f, 0xFFF7F0DCu, 256, h * 0.22f);
        draw_text(x + (w - text_width(t, px)) * 0.5f, y + (h * 0.92f - 16 * px) * 0.5f + px, px, t, 0xFF3A2A18u, 256);
    }
    return w;
}
/* one hint: a button (an Xbox / PlayStation / Nintendo face button, or a key chip) and a word */
static float menu_hint(float x, float y, float h, int face, const char *keys, const char *word, int draw) {
    float w;
    int sch = dialogue_scheme();
    if (face >= 0 && sch != DLG_KBM) {   /* the menu's own buttons: A selects, B goes back (not remapped) */
        w = h;
        if (draw) {
            int b = face == 3 ? PS_B : PS_A, style = dlg_pad_style(sch);
            static const u32 xcol[2] = {0xFF3F9B3Au, 0xFFC8392Eu}, pcol[2] = {0xFF9CC2F5u, 0xFFF08A8Au};
            u32 one[1] = {style == 1 ? 0xFF262A33u : style == 2 ? 0xFFE6E8ECu : xcol[b]};
            blit(one, 1, 1, 0, 0, 1, 1, x, y, h, h, 256, 0, 1, 0);
            if (style == 2) ring(x + h / 2, y + h / 2, h * 0.47f, h * 0.05f, 0xFF7A808Cu, 256);
            const char *lab = padbind_button_name(b, style); float px = h * 0.62f / 16.0f;
            draw_text(x + (h - text_width(lab, px)) * 0.5f, y + (h - 14 * px) * 0.5f - px, px, lab, style == 1 ? pcol[b] : style == 2 ? 0xFF22252Bu : 0xFFFFFFFFu, 256);
        }
    }
    else w = menu_chip(x, y, h, keys, draw);
    float px = h * 0.62f / 16.0f;
    if (draw) draw_text(x + w + h * 0.3f, y + (h - 14 * px) * 0.5f - px, px, word, 0xFF4A3622u, 256);
    return w + h * 0.3f + text_width(word, px) + h * 0.9f;
}
MenuBox g_menu_slider[MENU_MAX_ITEMS];   /* each row's slider track as last drawn (frontend_menu.inc: the mouse) */
MenuBox g_menu_larrow[MENU_MAX_ITEMS];   /* each row's left arrow where the game's look draws one (w 0: the plain menu's rule) */
/* ---- the settings menu in the game's own look (Settings > Game > Menu look; menuart.c reads the pieces from the
 * player's ROM). One layout for both games, after Spirit Tracks' mockup of a board from its file screen's Options art
 * (2026-12-20): a patterned backdrop; the pages as buttons stacked on the left (the open one in another colour, stuck
 * out) with Back under them; a header bar with "Settings" over a board; each row a name and a value strip between
 * arrows (the chosen row's arrows stronger), a pointer at the chosen row, a scroll bar at the board's right; the help
 * on a plaque along the bottom. The pieces and colours are each game's (menuart.c); any piece missing: the plain menu. */
#include "menuart.h"
int g_menu_look;   /* 0 the game's art (when found), 1 plain */
/* a piece stretched to w x h: its borders kept (k screen pixels a piece pixel, less if the box is too small), the
 * edges and the middle filled from its plain part (MenuPic) */
static void art_nine(const MenuPic *p, float x, float y, float w, float h, float k, int a) {
    float kx = k, ky = k;
    if ((p->l + p->r) * kx > w) kx = w / (float)(p->l + p->r + 1);
    if ((p->t + p->b) * ky > h) ky = h / (float)(p->t + p->b + 1);
    float bl = p->l * kx, br = p->r * kx, bt = p->t * ky, bb = p->b * ky;
    int mw = p->mx1 - p->mx0, mh = p->my1 - p->my0;
    float xs[3] = {x, x + bl, x + w - br}, ws[3] = {bl, w - bl - br, br};
    float ys[3] = {y, y + bt, y + h - bb}, hs[3] = {bt, h - bt - bb, bb};
    int sx[3] = {0, p->mx0, p->w - p->r}, sw[3] = {p->l, mw, p->r};
    int sy[3] = {0, p->my0, p->h - p->b}, sh[3] = {p->t, mh, p->b};
    for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) {
        if (ws[i] <= 0 || hs[j] <= 0 || sw[i] <= 0 || sh[j] <= 0) continue;
        float ox = i == 1 ? 0.5f : 0, oy = j == 1 ? 0.5f : 0;   /* (the middle overlaps by half a pixel: no seams) */
        blit(p->px, p->w, p->h, sx[i], sy[j], sw[i], sh[j], xs[i] - ox, ys[j] - oy, ws[i] + 2 * ox, hs[j] + 2 * oy, a, 0, 0, 1);
    }
}
static void art_pic(const MenuPic *p, float x, float y, float h, int a) {
    blit(p->px, p->w, p->h, 0, 0, p->w, p->h, x, y, h * p->w / p->h, h, a, 0, 0, 1);
}
/* the backdrop's pattern repeated at k whole screen pixels a pixel (one bigger sheet made once, so few blits);
 * mirrored: every other copy flipped, so a pattern with a gradient meets itself without a seam */
static void art_tile(const MenuPic *p, float x, float y, float w, float h, int k, int a, int mirror) {
    static u32 *sheet; static int sw, shh; static const MenuPic *src;
    if (src != p) {
        free(sheet); src = p;
        int nx = 128 / p->w > 1 ? 128 / p->w : 1, ny = 128 / p->h > 1 ? 128 / p->h : 1;
        if (mirror) { nx += nx & 1; ny += ny & 1; }
        sw = p->w * nx; shh = p->h * ny; sheet = malloc((size_t)sw * shh * 4);
        if (!sheet) { src = NULL; return; }
        for (int yy = 0; yy < shh; yy++) for (int xx = 0; xx < sw; xx++) {
            int sx = xx % p->w, sy = yy % p->h;
            if (mirror && (xx / p->w) & 1) sx = p->w - 1 - sx;
            if (mirror && (yy / p->h) & 1) sy = p->h - 1 - sy;
            sheet[yy * sw + xx] = p->px[sy * p->w + sx];
        }
    }
    if (k < 1) k = 1;
    float tw = (float)sw * k, th = (float)shh * k;
    for (float ty = y; ty < y + h; ty += th) for (float tx = x; tx < x + w; tx += tw) {
        float cw = tx + tw > x + w ? x + w - tx : tw, ch = ty + th > y + h ? y + h - ty : th;
        int scw = (int)ceilf(cw / k), sch = (int)ceilf(ch / k);
        blit(sheet, sw, shh, 0, 0, scw, sch, tx, ty, (float)scw * k, (float)sch * k, a, 0, 0, 1);
    }
}
/* text with a dark rim, as the game's own labels */
static float text_rim(float x, float y, float px, const char *t, u32 fg, u32 rim, int a) {
    float o = px * 1.4f; if (o < 1) o = 1;
    static const signed char d[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};
    for (int k = 0; k < 8; k++) draw_text(x + d[k][0] * o, y + d[k][1] * o, px, t, rim, a);
    return draw_text(x, y, px, t, fg, a);
}
/* text centred (vertically) in a box of height h, shrunk to fit maxw */
static void text_in(float x, float y, float maxw, float h, float px, const char *t, u32 fg, u32 rim, int centre, int a) {
    float tw = text_width(t, px);
    if (tw > maxw && tw > 0) { px *= maxw / tw; tw = text_width(t, px); }
    float tx = centre ? x + (maxw - tw) * 0.5f : x, ty = y + (h - 14 * px) * 0.5f - px * 0.5f;
    if (rim >> 24) {   /* (a thinner rim than text_rim's: these are on the game's own plain pieces) */
        float o = px * 0.85f; if (o < 1) o = 1;
        static const signed char d[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};
        for (int k = 0; k < 8; k++) draw_text(tx + d[k][0] * o, ty + d[k][1] * o, px, t, rim, a);
    }
    draw_text(tx, ty, px, t, fg, a);
}
/* the help text wrapped to width maxw: up to maxl lines */
static int wrap_lines(const char *t, float px, float maxw, char ln[][200], int maxl) {
    int nl = 0; const char *q = t;
    while (*q && nl < maxl) {
        int n = (int)strlen(q), best = n; char tmp[200];
        snprintf(tmp, sizeof tmp, "%.*s", n, q);
        if (n >= (int)sizeof tmp || text_width(tmp, px) > maxw) {
            best = 0;
            for (int k = 1; k < n && k < (int)sizeof tmp - 1; k++) {
                if (q[k] != ' ') continue;
                snprintf(tmp, sizeof tmp, "%.*s", k, q);
                if (text_width(tmp, px) <= maxw) best = k; else break;
            }
            if (!best) { best = n < (int)sizeof tmp - 1 ? n : (int)sizeof tmp - 1; }
        }
        snprintf(ln[nl++], 200, "%.*s", best, q);
        q += best; while (*q == ' ') q++;
    }
    return *q ? -nl : nl;   /* (negative: it didn't all fit) */
}
/* a key hint: a round button (the device's letter) or a key chip, then its word; returns its width */
static float skin_hint(float x, float y, float h, int face, const char *keys, const char *word, int draw, int A) {
    const MenuStyle *st = menuart_style();
    float w; int sch = dialogue_scheme();
    if (face >= 0 && sch != DLG_KBM) {
        w = h;
        if (draw) {
            int b = face == 3 ? PS_B : PS_A, style = dlg_pad_style(sch);
            fill(x, y, h, h, 0xFF2A1A0Au, A, h * 0.5f);
            fill(x + h * 0.08f, y + h * 0.08f, h * 0.84f, h * 0.84f, 0xFF5C3A1Au, A, h * 0.42f);
            const char *lab = padbind_button_name(b, style); float px = h * 0.6f / 16.0f;
            draw_text(x + (h - text_width(lab, px)) * 0.5f, y + (h - 14 * px) * 0.5f - px, px, lab, 0xFFF8E6B0u, A);
        }
    } else w = menu_chip(x, y, h, keys, draw);
    float px = h * 0.62f / 16.0f;
    if (draw) text_rim(x + w + h * 0.3f, y + (h - 14 * px) * 0.5f - px, px, word, st->hint, st->hint_rim, A);
    return w + h * 0.3f + text_width(word, px);
}
#include "trainboard.inc"
#include "shipboard.inc"
static int skin_draw(int w, int h_full, const u32 *backdrop, int bw, int bh, const MenuView *v,
                     MenuBox *tab_boxes, MenuBox *row_boxes, MenuBox *close_box) {
    (void)backdrop; (void)bw; (void)bh;
    const MenuPic *pc[MA_N];
    for (int i = 0; i < MA_N; i++) if (!(pc[i] = menuart(i))) return 0;
    const MenuStyle *st = menuart_style();
    float ap = v->appear < 0 ? 0 : v->appear > 1 ? 1 : v->appear;
    int A = (int)(256 * ap);
    /* the design is 640 x 360 units (one unit = one pixel of the game's art at 1280 x 720 / 2); fitted and centred */
    float u = h_full / 360.0f; if (640 * u > w) u = w / 640.0f;
    float X0 = (w - 640 * u) * 0.5f, Y0 = (h_full - 360 * u) * 0.5f + (1 - ap) * u * 8;
#define UX(a) (X0 + (a) * u)
#define UY(a) (Y0 + (a) * u)
    int k = (int)floorf(u + 0.25f); if (k < 1) k = 1;   /* whole pixels for the pattern */
    for (int i = 0; i < w * h_full; i++) g_canvas[i] = 0xFF101014u;
    art_tile(pc[MA_BACKDROP], 0, 0, (float)w, (float)h_full, k, A, st->backdrop_mirror);
    g_menu_board = (MenuBox){0, 0, (float)w, (float)h_full};   /* (the whole window: a click on the pattern doesn't close) */
    /* the pages, stacked on the left; Back under them */
    float tx = 12, tw = 158, th = v->ntabs > 5 ? 27 : 30, tstep = v->ntabs > 5 ? 32 : 37, ty0 = 26;   /* (six with Developer) */
    for (int i = 0; i < v->ntabs; i++) {
        int sel = i == v->tab;
        float bx = UX(tx + (sel ? 7 : 0)), by = UY(ty0 + i * tstep);
        art_nine(sel ? pc[MA_TAB_SEL] : pc[MA_TAB], bx, by, tw * u, th * u, u, A);
        text_in(bx + u * 8, by - u * 1, (tw - 16) * u, th * u, u * 13.5f / 14.0f, v->tabs[i], sel ? st->tab_sel : st->tab,
                sel ? st->tab_sel_rim : st->tab_rim, 1, A);
        if (tab_boxes) tab_boxes[i] = (MenuBox){bx, by, tw * u, th * u};
    }
    {   float bx = UX(tx), by = UY(316), bww = tw * u, bh2 = 30 * u;
        art_nine(pc[MA_BACKBAR], bx, by, bww, bh2, u, A);
        /* "Back" with the key that does it */
        float hh = 16 * u, ww = skin_hint(0, 0, hh, 3, "Esc", "Back", 0, A);
        float hx = bx + (bww - ww) * 0.5f, hy = by + (bh2 - hh) * 0.5f - u;
        int sch = dialogue_scheme();
        if (sch != DLG_KBM) {
            int b = PS_B, style = dlg_pad_style(sch);
            fill(hx, hy, hh, hh, 0xFF1C1E52u, A, hh * 0.5f);
            fill(hx + hh * 0.08f, hy + hh * 0.08f, hh * 0.84f, hh * 0.84f, 0xFF3A3E9Au, A, hh * 0.42f);
            const char *lab = padbind_button_name(b, style); float px = hh * 0.6f / 16.0f;
            draw_text(hx + (hh - text_width(lab, px)) * 0.5f, hy + (hh - 14 * px) * 0.5f - px, px, lab, 0xFFFFFFFFu, A);
            hx += hh + hh * 0.3f;
        } else hx += menu_chip(hx, hy, hh, "Esc", 1) + hh * 0.3f;
        float px = u * 13.5f / 14.0f;
        text_rim(hx, by + (bh2 - 14 * px) * 0.5f - px * 1.5f, px, "Back", st->back, st->back_rim, A);
        if (close_box) *close_box = (MenuBox){bx, by, bww, bh2};
    }
    /* the left's free room: a save state's picture on the Game page, else the key hints */
    if (v->pic_caption) {
        float pw = tw - 8, ph2 = v->pic ? pw * v->ph / v->pw : pw * 9 / 16, px0 = UX(tx + 4), py0 = UY(ty0 + v->ntabs * tstep + 4);
        float room = 312 - 18 - (ty0 + v->ntabs * tstep + 4), lim = room < 72 ? room : 72;   /* (clear of Back, caption under it) */
        if (lim < 20) lim = 20;
        if (ph2 > lim) { pw *= lim / ph2; ph2 = lim; px0 = UX(tx + (tw - pw) * 0.5f); }
        fill(px0 - u * 2, py0 - u * 2, (pw + 4) * u, (ph2 + 4) * u, 0xFF3A2406u, A, u * 2);
        if (v->pic) blit(v->pic, v->pw, v->ph, 0, 0, v->pw, v->ph, px0, py0, pw * u, ph2 * u, A, 0, 0, 0);
        else {
            fill(px0, py0, pw * u, ph2 * u, 0xFFE9C97Au, A, 0);
            text_in(px0, py0, pw * u, ph2 * u, u * 11 / 14.0f, "Empty", 0xFF8A5A14u, 0, 1, A);
        }
        text_in(px0, py0 + ph2 * u + u * 2, pw * u, 14 * u, u * 10 / 14.0f, v->pic_caption, st->hint, st->hint_rim, 1, A);
    } else {
        int kbm = dialogue_scheme() == DLG_KBM, ps = dialogue_scheme() == DLG_PS;
        const char *tabs = kbm ? "Q / E" : ps ? "L1 / R1" : dialogue_scheme() == DLG_NS ? "L / R" : "LB / RB";
        float hh = 15 * u, hx = UX(tx + 6), hy = UY(ty0 + v->ntabs * tstep + 8);
        skin_hint(hx, hy, hh, -1, kbm ? "Arrows" : "D-pad", "Choose", 1, A); hy += hh + 6 * u;
        skin_hint(hx, hy, hh, -1, tabs, "Page", 1, A); hy += hh + 6 * u;
        skin_hint(hx, hy, hh, 0, "Enter", "Select", 1, A);
    }
    /* the board and its header */
    float BX = 188, BY = 24, BW = 438, BH = 260;
    art_nine(pc[MA_BOARD], UX(BX), UY(BY), BW * u, BH * u, u, A);
    {   float hw = 140, hh = 32, hx = BX + (BW - hw) * 0.5f, hy = 4;
        art_nine(pc[MA_HEADER], UX(hx), UY(hy), hw * u, hh * u, u, A);
        text_in(UX(hx + 16), UY(hy - 1), (hw - 32) * u, hh * u, u * 17 / 14.0f, "Settings", st->title, st->title_rim, 1, A);
    }
    /* the rows */
    float rx = BX + 16, nw = 186, ax = rx + nw + 6, aw = 13, vx = ax + aw + 3, vw = 150, ax2 = vx + vw + 3, sx = ax2 + aw + 10;
    float ry = BY + 22, rh = 22, rstep = 26, room = BH - 40;
    int nshow = (int)((room + (rstep - rh)) / rstep), first = 0;
    if (nshow > v->nrows) nshow = v->nrows;
    {   static int s_first, s_tab = -1;
        if (v->tab != s_tab) { s_tab = v->tab; s_first = 0; }
        if (nshow < v->nrows) {
            int c = v->cursor >= 0 && v->cursor < v->nrows ? v->cursor : s_first;
            if (c < s_first) s_first = c;
            if (c > s_first + nshow - 1) s_first = c - nshow + 1;
            if (s_first > v->nrows - nshow) s_first = v->nrows - nshow;
            if (s_first < 0) s_first = 0;
            first = s_first;
        } else s_first = 0;
    }
    float rp = u * 12.5f / 14.0f;
    memset(g_menu_slider, 0, sizeof g_menu_slider);
    if (row_boxes) for (int i = 0; i < v->nrows; i++) row_boxes[i] = (MenuBox){0, 0, 0, 0};
    for (int i = first; i < first + nshow && i < v->nrows; i++) {
        const MenuRow *row = &v->rows[i];
        float y = ry + (i - first) * rstep;
        int sel = i == v->cursor;
        u32 band = sel ? st->band_sel : st->band;
        if (band >> 24) fill(UX(rx - 4), UY(y - 2), (ax2 + aw - rx + 8) * u, (rh + 4) * u, band | 0xFF000000u, A * (int)(band >> 24) / 255, u * 3);
        u32 lf = sel ? st->label_sel : st->label, lr = sel ? st->label_sel_rim : st->label_rim;
        if (!row->value[0]) {   /* a button: one strip across */
            art_nine(pc[MA_STRIP], UX(ax), UY(y), (ax2 + aw - ax) * u, rh * u, u * 0.8f, A);
            text_in(UX(ax + 8), UY(y), (ax2 + aw - ax - 16) * u, rh * u, rp, row->label, st->value, st->value_rim, 1, A);
        } else {
            text_in(UX(rx + 6), UY(y), (nw - 8) * u, rh * u, rp, row->label, lf, lr, 0, A);
            art_nine(pc[MA_STRIP], UX(vx), UY(y), vw * u, rh * u, u * 0.8f, A);
            if (row->slider >= 0) {
                float valw = 34, tx0 = vx + 10, tw2 = vw - valw - 24, cyy = y + rh * 0.5f, f = row->slider / 100.0f;
                float th2 = 5, kr = 6;
                fill(UX(tx0), UY(cyy - th2 * 0.5f), tw2 * u, th2 * u, 0xFF4A2A06u, A, th2 * u * 0.5f);
                if (f > 0) fill(UX(tx0), UY(cyy - th2 * 0.5f), tw2 * f * u, th2 * u, 0xFF8FD03Cu, A, th2 * u * 0.5f);
                float kx = tx0 + tw2 * f;
                fill(UX(kx - kr), UY(cyy - kr), kr * 2 * u, kr * 2 * u, 0xFF3A2406u, A, kr * u);
                fill(UX(kx - kr * 0.7f), UY(cyy - kr * 0.7f), kr * 1.4f * u, kr * 1.4f * u, 0xFFFFF070u, A, kr * 0.7f * u);
                text_in(UX(vx + vw - valw - 6), UY(y), valw * u, rh * u, rp, row->value, st->value, st->value_rim, 1, A);
                g_menu_slider[i] = (MenuBox){UX(tx0), UY(y), tw2 * u, rh * u};
            } else text_in(UX(vx + 6), UY(y), (vw - 12) * u, rh * u, rp, row->value, st->value, st->value_rim, 1, A);
            if (row->arrows || row->slider >= 0) {
                const MenuPic *l = sel ? pc[MA_ARROW_LS] : pc[MA_ARROW_L], *r = sel ? pc[MA_ARROW_RS] : pc[MA_ARROW_R];
                float ah = rh * 0.86f;
                art_pic(l, UX(ax), UY(y + (rh - ah) * 0.5f), ah * u, A);
                g_menu_larrow[i] = (MenuBox){UX(ax - 2), UY(y), (aw + 4) * u, rh * u};
                art_pic(r, UX(ax2), UY(y + (rh - ah) * 0.5f), ah * u, A);
            }
        }
        if (sel) {   /* the pointer, bobbing at the row's left */
            const MenuPic *p = pc[MA_POINTER];
            float ph = rh * st->pointer_h, pw = ph * p->w / p->h, bob = sinf((float)g_frames * 0.12f) * 1.5f;
            art_pic(p, UX(rx - pw - 2 + bob), UY(y + (rh - ph) * 0.5f), ph * u, A);
        }
        if (row_boxes) row_boxes[i] = (MenuBox){UX(rx), UY(y), (ax2 + aw - rx) * u, rh * u};
    }
    /* the scroll bar */
    {   float bt = ry, bb = ry + nshow * rstep - (rstep - rh), bsz = 15;
        int can = nshow < v->nrows, Ag = can ? A : A * 2 / 5;
        const MenuPic *up = pc[MA_SCROLL_UP], *dn = pc[MA_SCROLL_DN];
        art_pic(up, UX(sx), UY(bt), bsz * u, Ag);
        art_pic(dn, UX(sx), UY(bb - bsz), bsz * u, Ag);
        float cx = sx + bsz * up->w / up->h * 0.5f, t0 = bt + bsz + 3, t1 = bb - bsz - 3;
        fill(UX(cx - 1), UY(t0), 2 * u, (t1 - t0) * u, st->track, Ag, u);
        if (t1 - t0 > 10) {
            float frac = can ? (float)nshow / v->nrows : 1, tl = (t1 - t0) * frac; if (tl < 12) tl = 12;
            float pos = can ? (float)first / (v->nrows - nshow) : 0, tyy = t0 + (t1 - t0 - tl) * pos;
            art_nine(pc[MA_THUMB], UX(cx - 6), UY(tyy), 12 * u, tl * u, u * 0.6f, Ag);
        }
    }
    /* the help plaque along the bottom */
    {   float hx = 186, hy = 292, hw = 442, hh = 62;
        art_nine(pc[MA_HELP], UX(hx), UY(hy), hw * u, hh * u, u, A);
        const MenuPic *ic = pc[MA_HELPICON];
        float ih = 18, iw = ih * ic->w / ic->h, bob = sinf((float)g_frames * 0.08f) * 1.2f;
        art_pic(ic, UX(hx + 12), UY(hy + 8 + bob), ih * u, A);
        if (v->cursor >= 0 && v->cursor < v->nrows) {
            const MenuRow *row = &v->rows[v->cursor];
            float tx2 = hx + 12 + iw + 10, maxw = (hx + hw - 12 - tx2) * u, np = u * 12 / 14.0f, hp = u * 10.5f / 14.0f;
            text_in(UX(tx2), UY(hy + 5), maxw, 16 * u, np, row->label, st->help_title, 0, 0, A);
            if (row->help) {
                char ln[4][200]; int nl = 0;
                for (int pass = 0; pass < 6; pass++) { nl = wrap_lines(row->help, hp, maxw, ln, 2); if (nl > 0) break; hp *= 0.9f; }
                if (nl < 0) nl = -nl;
                for (int q = 0; q < nl; q++) draw_text(UX(tx2), UY(hy + 22) + q * hp * 14 * 1.35f, hp, ln[q], st->help, A);
            }
        }
    }
#undef UX
#undef UY
    return 1;
}
void single_menu_draw(u32 *buf, int w, int h_full, const u32 *backdrop, int bw, int bh, const MenuView *v,
                      MenuBox *tab_boxes, MenuBox *row_boxes, MenuBox *close_box) {
    u32 *sc = g_canvas; int sw = g_cw, sh = g_ch;
    g_canvas = buf; g_cw = w; g_ch = h_full;
    memset(g_menu_larrow, 0, sizeof g_menu_larrow);
    {   static int env = -2; if (env == -2) { const char *e = getenv("PH_MENULOOK"); env = e ? atoi(e) : -1; }   /* (tests: 0 game, 1 plain) */
        if (env >= 0) g_menu_look = env;
        if (!g_menu_look && !v->peek && menuart_load() && skin_draw(w, h_full, backdrop, bw, bh, v, tab_boxes, row_boxes, close_box)) {
            g_canvas = sc; g_cw = sw; g_ch = sh; return; } }
    float ap = v->appear < 0 ? 0 : v->appear > 1 ? 1 : v->appear;
    /* PREVIEW (v->peek: the corner map's size is being chosen): the board shrinks to the left
     * and the picture behind it is shown sharp, with the corner map where and as big as it
     * will be (the frontend redraws that picture at each size) */
    static float pk;
    { float want = v->peek && backdrop ? 1.0f : 0.0f; pk += (want - pk) * 0.3f; if (fabsf(want - pk) < 0.01f) pk = want; }
    float mh = mini_h(), mw = mh * 244 / 170, mx = mini_x(mw), my = mini_top(), t = h_full * 0.004f;
    /* the board's scale while previewing: 85%, smaller (to 70%) when the map leaves less room; it goes to
     * the side away from the map (the right on Spirit Tracks' train, where the map sits on the left) */
    float room_l = mx - h_full * 0.06f, room_r = w - (mx + mw) - h_full * 0.06f;
    int board_right = room_r > room_l;
    float bs = (board_right ? room_r : room_l) / (h_full * 0.86f * 1.32f);
    if (bs > 0.85f) bs = 0.85f; if (bs < 0.70f) bs = 0.70f;
    if (backdrop && pk > 0.5f) {
        blit(backdrop, bw, bh, 0, 0, bw, bh, 0, 0, (float)w, (float)h_full, 256, 0, 0, 0);
        fill(0, 0, (float)w, (float)h_full, 0xFF000000u, 60, 0);
        if (!g_mini_drawn && g_mini_copy_ok) ROLE(R2D_HUD, framed(g_mini_copy, 244, 170, 0, 0, 244, 170, mx, my, mw, mh, 235));
        outline(mx - 3 * t, my - 3 * t, mw + 6 * t, mh + 6 * t, t, 0xFFF0C46Au, (int)(256 * pk));
    } else if (backdrop) { g_backdrop_direct = 1; backdrop_blur(backdrop, bw, bh, (int)(120 * ap) + 40); g_backdrop_direct = 0; }
    else for (int i = 0; i < w * h_full; i++) buf[i] = 0xFF101014u;
    /* the board (all its sizes follow h: smaller while previewing) */
    const float h = h_full * (1.0f - (1.0f - bs) * pk);
    float H = h * 0.86f, W = H * 1.32f;
    if (W > w * 0.94f) W = w * 0.94f;
    float X = (w - W) * 0.5f, Y = (h_full - H) * 0.5f + (1 - ap) * h * 0.04f;
    X += ((board_right ? w - W - h_full * 0.03f : h_full * 0.03f) - X) * pk;   /* (out of the corner map's way) */
    int A = (int)(256 * ap);
    float r = h * 0.03f;
    fill(X + h * 0.008f, Y + h * 0.014f, W, H, 0xFF000000u, A / 2, r);       /* shadow */
    fill(X, Y, W, H, 0xFF5A3C22u, A, r);                                     /* leather rim */
    fill(X + h * 0.012f, Y + h * 0.012f, W - h * 0.024f, H - h * 0.024f, 0xFFF1E3C0u, A, r * 0.7f);   /* parchment */
    fill(X + h * 0.012f, Y + H * 0.55f, W - h * 0.024f, H * 0.45f - h * 0.012f, 0xFFE9D7AEu, A / 2, r * 0.7f);   /* aged lower half */
    outline(X + h * 0.03f, Y + h * 0.03f, W - h * 0.06f, H - h * 0.06f, h * 0.003f, 0xFFB8925Au, A);
    /* the title */
    float tpx = h * 0.052f / 14.0f;
    const char *title = "Settings";
    draw_text(X + (W - text_width(title, tpx)) * 0.5f, Y + h * 0.045f, tpx, title, 0xFF4A3220u, A);
    /* close button (top right) */
    float cb = h * 0.05f, cx = X + W - cb - h * 0.045f, cy = Y + h * 0.045f;
    fill(cx, cy, cb, cb, 0xFFB8925Au, A, cb * 0.5f);
    { float px = cb * 0.7f / 14.0f; draw_text(cx + (cb - text_width("x", px)) * 0.5f, cy + (cb - 14 * px) * 0.5f - px * 2, px, "x", 0xFFF7F0DCu, A); }
    if (close_box) *close_box = (MenuBox){cx, cy, cb, cb};
    g_menu_board = (MenuBox){X, Y, W, H};
    /* tabs */
    float ty = Y + h * 0.13f, th = h * 0.058f, tp = th * 0.6f / 14.0f, tx = 0, gap = h * 0.012f, tpad = th * 0.9f;
    for (int i = 0; i < v->ntabs; i++) tx += text_width(v->tabs[i], tp) + tpad + (i ? gap : 0);
    if (tx > W * 0.9f) {   /* many tabs (the Developer page): smaller text and padding */
        float k = W * 0.9f / tx; tp *= k; tpad *= k; gap *= k; tx = 0;
        for (int i = 0; i < v->ntabs; i++) tx += text_width(v->tabs[i], tp) + tpad + (i ? gap : 0);
    }
    tx = X + (W - tx) * 0.5f;
    for (int i = 0; i < v->ntabs; i++) {
        float tw = text_width(v->tabs[i], tp) + tpad;
        int sel = i == v->tab;
        fill(tx, ty, tw, th, sel ? 0xFF7A5230u : 0xFFE2CFA2u, A, th * 0.5f);
        draw_text(tx + tpad * 0.5f, ty + (th - 14 * tp) * 0.5f - tp, tp, v->tabs[i], sel ? 0xFFF9EED2u : 0xFF5A3C22u, A);
        if (tab_boxes) tab_boxes[i] = (MenuBox){tx, ty, tw, th};
        tx += tw + gap;
    }
    /* the rows */
    float rx = X + W * 0.07f, rw = W * 0.86f, ry = ty + th + h * 0.035f, rh = h * 0.068f, rgap = h * 0.008f;
    if (v->pic_caption) {   /* a picture column on the right (save states): the rows make room */
        float pw = W * 0.30f, ph = v->pic ? pw * v->ph / v->pw : pw * 9 / 16, px = X + W * 0.93f - pw, py = ry;
        rw = W * 0.86f - pw - W * 0.03f;
        fill(px - h * 0.006f, py - h * 0.006f, pw + h * 0.012f, ph + h * 0.012f, 0xFF5A3C22u, A, h * 0.008f);
        if (v->pic) blit(v->pic, v->pw, v->ph, 0, 0, v->pw, v->ph, px, py, pw, ph, A, 0, 0, 0);
        else {
            fill(px, py, pw, ph, 0xFFD9C79Cu, A, 0);
            float ep = h * 0.03f / 14.0f;
            draw_text(px + (pw - text_width("Empty", ep)) * 0.5f, py + (ph - 14 * ep) * 0.5f - ep, ep, "Empty", 0xFF8A7048u, A);
        }
        float cp = h * 0.026f / 14.0f;
        draw_text(px + (pw - text_width(v->pic_caption, cp)) * 0.5f, py + ph + h * 0.018f, cp, v->pic_caption, 0xFF6E5638u, A);
    }
    /* many rows: smaller, so they end above the help line, but not below a size that reads on a TV at 720p; past that the
     * list scrolls (with the selection, the arrows or the mouse wheel), with marks above and below where more rows are.
     * (The Display page shrank to text a few pixels high: 2026-12-19) */
    int first = 0, nshow = v->nrows;
    {   static int s_first, s_tab = -1;
        float room = (Y + H - h * 0.19f) - ry, rmin = h * 0.044f;   /* (eight rows fit: the Controls page doesn't scroll) */
        if (v->nrows > 0 && v->nrows * (rh + rgap) > room) {
            rh = room / v->nrows - rgap;
            if (rh < rmin) {
                rh = rmin; nshow = (int)((room + rgap) / (rh + rgap)); if (nshow < 3) nshow = 3;
                if (v->tab != s_tab) { s_tab = v->tab; s_first = 0; }
                int c = v->cursor >= 0 && v->cursor < v->nrows ? v->cursor : s_first;
                if (c < s_first) s_first = c;                    /* (just enough to show the selection: a mouse resting on */
                if (c > s_first + nshow - 1) s_first = c - nshow + 1;   /* the last row shown mustn't keep the list moving) */
                if (s_first > v->nrows - nshow) s_first = v->nrows - nshow;
                if (s_first < 0) s_first = 0;
                first = s_first;
            }
        }
    }
    float rp = (rh < h * 0.068f ? h * 0.068f * 0.52f + (rh - h * 0.068f) * 0.4f : rh * 0.52f) / 14.0f;
    memset(g_menu_slider, 0, sizeof g_menu_slider);
    if (row_boxes) for (int i = 0; i < v->nrows; i++) row_boxes[i] = (MenuBox){0, 0, 0, 0};   /* (rows scrolled away: no box) */
    if (nshow < v->nrows) {   /* the marks: a small arrow above and below where the list goes on */
        float aw = rh * 0.22f, cx = rx + rw * 0.5f;
        for (int up = 0; up < 2; up++) {
            int more = up ? first > 0 : first + nshow < v->nrows;
            if (!more) continue;
            float yy = up ? ry - rgap - aw * 0.9f : ry + nshow * (rh + rgap) + aw * 0.15f;
            for (int k = 0; k < 4; k++) {   /* a triangle from four bars */
                float bw = aw * (up ? 0.5f + k : 4 - k) * 0.5f, by = yy + k * aw * 0.22f;
                fill(cx - bw * 0.5f, by, bw, aw * 0.22f, 0xFF7A5230u, A, 0);
            }
        }
    }
    for (int i = first; i < first + nshow && i < v->nrows; i++) {
        const MenuRow *row = &v->rows[i];
        float y = ry + (i - first) * (rh + rgap);
        int sel = i == v->cursor;
        if (sel) { fill(rx, y, rw, rh, 0xFFE6CF96u, A, rh * 0.25f); focus_ring(rx, y, rw, rh, h * 0.004f); }
        else if (i & 1) fill(rx, y, rw, rh, 0xFFEADAB2u, A / 2, rh * 0.25f);
        float ly = y + (rh - 14 * rp) * 0.5f - rp;
        if (!row->value[0]) {   /* a button row: centred */
            draw_text(rx + (rw - text_width(row->label, rp)) * 0.5f, ly, rp, row->label, 0xFF3A2814u, A);
        } else if (row->slider >= 0) {   /* a slider: < [bar with a knob] 70% > */
            draw_text(rx + rh * 0.4f, ly, rp, row->label, 0xFF3A2814u, A);
            float aw = text_width(">", rp), gap = rh * 0.3f, valw = text_width("100%", rp);
            float gx = rx + rw - rh * 0.5f - aw, valx = gx - gap - valw;
            float tw = rw * 0.30f, tx1 = valx - gap * 1.6f, tx0 = tx1 - tw, cy = y + rh * 0.5f;
            float f = row->slider / 100.0f, th = rh * 0.18f, kr = rh * 0.26f;
            u32 dim = sel ? 0xFF7A5230u : 0xFFB8A27Au;
            draw_text(tx0 - gap * 1.6f - aw, ly, rp, "<", dim, A);
            draw_text(gx, ly, rp, ">", dim, A);
            fill(tx0, cy - th * 0.5f, tw, th, 0xFFCDB78Cu, A, th * 0.5f);                    /* the track */
            if (f > 0) fill(tx0, cy - th * 0.5f, tw * f, th, 0xFFA8642Au, A, th * 0.5f);     /* the part turned up */
            float kx = tx0 + tw * f;
            fill(kx - kr, cy - kr, kr * 2, kr * 2, sel ? 0xFF7A3E12u : 0xFF8E5C34u, A, kr);    /* the knob */
            fill(kx - kr * 0.55f, cy - kr * 0.55f, kr * 1.1f, kr * 1.1f, 0xFFF3E2B8u, A, kr * 0.55f);
            draw_text(valx + valw - text_width(row->value, rp), ly, rp, row->value, 0xFF7A3E12u, A);
            g_menu_slider[i] = (MenuBox){tx0, y, tw, rh};
        } else {
            draw_text(rx + rh * 0.4f, ly, rp, row->label, 0xFF3A2814u, A);
            float vw = text_width(row->value, rp), vx = rx + rw - rh * 0.5f - vw;
            if (row->arrows) {
                float aw = text_width(">", rp);
                vx -= aw + rh * 0.3f;
                draw_text(vx - aw - rh * 0.3f, ly, rp, "<", sel ? 0xFF7A5230u : 0xFFB8A27Au, A);
                draw_text(vx + vw + rh * 0.3f, ly, rp, ">", sel ? 0xFF7A5230u : 0xFFB8A27Au, A);
            }
            draw_text(vx, ly, rp, row->value, 0xFF7A3E12u, A);
        }
        if (row_boxes) row_boxes[i] = (MenuBox){rx, y, rw, rh};
    }
    /* the help line for the selected row: two lines; a longer text gets a smaller size and
     * three lines rather than running off the board (it did: "Two-screen scenes") */
    if (v->cursor >= 0 && v->cursor < v->nrows && v->rows[v->cursor].help) {
        const char *t = v->rows[v->cursor].help;
        float maxw = W * 0.84f, hp = 0, step = 0, ly0 = 0;
        char ln[3][200]; int nl = 0;
        for (int pass = 0; pass < 3; pass++) {
            hp = h * (pass == 0 ? 0.028f : pass == 1 ? 0.023f : 0.020f) / 14.0f;
            int maxl = pass == 0 ? 2 : 3;
            const char *q = t; nl = 0;
            while (*q && nl < maxl) {   /* the longest run of words that fits */
                int n = (int)strlen(q), best = n;
                char tmp[200];
                snprintf(tmp, sizeof tmp, "%.*s", n, q);
                if (text_width(tmp, hp) > maxw) {
                    best = 0;
                    for (int k = 1; k < n && k < (int)sizeof tmp; k++) {
                        if (q[k] != ' ') continue;
                        snprintf(tmp, sizeof tmp, "%.*s", k, q);
                        if (text_width(tmp, hp) <= maxw) best = k; else break;
                    }
                    if (!best) best = n;   /* (one word longer than the line) */
                }
                snprintf(ln[nl++], sizeof ln[0], "%.*s", best, q);
                q += best; while (*q == ' ') q++;
            }
            if (!*q) break;
        }
        step = hp * 14.0f * 1.28f;
        ly0 = Y + H - h * 0.098f - step * nl;
        for (int k = 0; k < nl; k++) draw_text(X + (W - text_width(ln[k], hp)) * 0.5f, ly0 + step * k, hp, ln[k], 0xFF6E5638u, A);
    }
    /* buttons for this device */
    float hh = h * 0.042f, hy = Y + H - h * 0.08f, hx = 0;
    int kbm = dialogue_scheme() == DLG_KBM, ps = dialogue_scheme() == DLG_PS;
    const char *tabs = kbm ? "Q / E" : ps ? "L1 / R1" : dialogue_scheme() == DLG_NS ? "L / R" : "LB / RB";
    hx += menu_hint(0, 0, hh, -1, kbm ? "Arrows" : ps ? "D-pad" : "D-pad", "Choose", 0);
    hx += menu_hint(0, 0, hh, -1, tabs, "Page", 0);
    hx += menu_hint(0, 0, hh, 0, "Enter", "Select", 0);
    hx += menu_hint(0, 0, hh, 3, "Esc", "Back to the game", 0);
    hx = X + (W - hx) * 0.5f;
    hx += menu_hint(hx, hy, hh, -1, kbm ? "Arrows" : ps ? "D-pad" : "D-pad", "Choose", 1);
    hx += menu_hint(hx, hy, hh, -1, tabs, "Page", 1);
    hx += menu_hint(hx, hy, hh, 0, "Enter", "Select", 1);
    menu_hint(hx, hy, hh, 3, "Esc", "Back to the game", 1);
    g_canvas = sc; g_cw = sw; g_ch = sh;
}
