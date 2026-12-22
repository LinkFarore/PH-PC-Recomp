/* Text font (Settings > Display > Text font; an enhancement, off by default): the game's text drawn again in
 * another font (RocknRoll One, built in) at the picture's own resolution, where the DS draws its 12-pixel font.
 *
 * Every letter the game writes goes through NNS_G2dCharCanvasDrawChar (PH main 020296e0, ST 02008a0c; wrapped:
 * hle_canvas_draw_char), with its canvas, font, place in the canvas, colour and character; the port notes it and
 * lets the game draw it as usual. A canvas is a block of tiles (sprites or a background) the game shows somewhere
 * on a screen; where, the port finds out from the picture itself: the letter's own pixels from the game's font
 * (read from the game's memory) are looked for in the 2D picture that is being enlarged (single.c hd2d_get), the
 * place where every letter of the canvas lines up is the canvas's place. There the DS's letters are painted out
 * of the picture (filled from the pixels beside them) and, once the picture is enlarged, the new font's letters are
 * drawn at the same places, each centred on its DS letter, in its DS colour. Characters the new font hasn't got
 * (the game's own symbols) keep the DS's drawing. */
#include "rt.h"
#include "textfont.h"

#define STBTT_STATIC
#define STBTT_sqrt(x) sqrtf((float)(x))   /* (a function the program already imports: a new import would move the save states' memory, twin-notes item 111) */
#define STB_TRUETYPE_IMPLEMENTATION
#include "../third_party/stb_truetype.h"
#include "textfont_data.inc"

int g_text_font;   /* 0 the game's (DS) font, 1 RocknRoll One */

/* ---------------------------------------------------------------- the letters the game draws */
typedef struct { u32 canvas, font; s16 x, y; u16 ch; u8 cl; u64 frame; } TfGlyph;
#define TF_MAX 1536
static TfGlyph g_gl[TF_MAX];
static int g_ngl;
static u32 g_tf_change;   /* counts changes to the list */

/* the game's font in its memory (NNSG2dFont: +0 the FINF block's data, its offsets already pointers) */
static inline int in_main(u32 a, u32 n) { return a >= 0x02000000u && a + n <= 0x02400000u; }
static inline u8 m8(u32 a) { return g_main[a & 0x3FFFFF]; }
static inline u16 m16(u32 a) { u16 v; memcpy(&v, &g_main[a & 0x3FFFFF], 2); return v; }
static inline u32 m32(u32 a) { u32 v; memcpy(&v, &g_main[a & 0x3FFFFF], 4); return v; }
typedef struct { int cw, chh, size, base, bpp; int left, gw, adv; u32 bits; } DsGlyph;
static int ds_glyph(u32 font, u16 code, DsGlyph *g) {
    if (!in_main(font, 4)) return 0;
    u32 fi = m32(font);
    if (!in_main(fi, 0x14)) return 0;
    u32 pg = m32(fi + 8), pw = m32(fi + 12), pm = m32(fi + 16);
    if (!in_main(pg, 8)) return 0;
    int idx = -1;
    for (int guard = 0; in_main(pm, 12) && guard < 64; guard++, pm = m32(pm + 8)) {
        u16 b = m16(pm), e = m16(pm + 2), meth = m16(pm + 4);
        if (code < b || code > e) continue;
        if (meth == 0) idx = m16(pm + 12) + (code - b);
        else if (meth == 1) { idx = m16(pm + 12 + 2 * (code - b)); if (idx == 0xFFFF) idx = -1; }
        else { int n = m16(pm + 12); for (int i = 0; i < n; i++) if (m16(pm + 14 + 4 * i) == code) { idx = m16(pm + 16 + 4 * i); break; } }
        if (idx >= 0) break;
    }
    if (idx < 0) return 0;
    g->cw = m8(pg); g->chh = m8(pg + 1); g->size = m16(pg + 2); g->base = (s8)m8(pg + 4); g->bpp = m8(pg + 6);
    if (g->cw <= 0 || g->cw > 32 || g->chh <= 0 || g->chh > 32 || g->bpp < 1 || g->bpp > 4) return 0;
    g->bits = pg + 8 + (u32)idx * g->size;
    g->left = 0; g->gw = g->cw; g->adv = g->cw;
    for (int guard = 0; in_main(pw, 8) && guard < 64; guard++, pw = m32(pw + 4)) {
        u16 b = m16(pw), e = m16(pw + 2);
        if (idx < b || idx > e) continue;
        u32 w = pw + 8 + 3 * (u32)(idx - b);
        g->left = (s8)m8(w); g->gw = m8(w + 1); g->adv = (s8)m8(w + 2);
        break;
    }
    return in_main(g->bits, g->size);
}
static inline int ds_px(const DsGlyph *g, int i, int j) {   /* the cell's pixel value (0 clear) */
    int bit = (j * g->cw + i) * g->bpp;
    int v = m8(g->bits + (bit >> 3));
    return (v >> (8 - g->bpp - (bit & 7))) & ((1 << g->bpp) - 1);
}

/* (Spirit Tracks: work that must run in the game's own context, called after a letter is drawn; assist_st.c sets it:
 * the shop's prices, from the game's own price function while the shopkeeper speaks) */
void (*g_tf_ctx_cb)(Cpu *c);
void hle_canvas_draw_char_orig(Cpu *c);   /* (the wrapped original by the hook's name: PH main 020296e0, ST 02008a0c) */
void hle_canvas_draw_char(Cpu *c) {
    u32 cv = c->r[0], font = c->r[1], sp = c->r[13];
    int x = (int)c->r[2], y = (int)c->r[3];
    u32 cl = rd32(sp), ch = rd32(sp + 4) & 0xFFFF;
    static int dbg = -1; if (dbg < 0) dbg = getenv("PH_TFLOG") != NULL;
    if (dbg) fprintf(stderr, "[tf] f%llu cv %08x font %08x x %d y %d cl %d ch %04x lr %08x\n", (unsigned long long)g_frames, cv, font, x, y, (int)cl, (unsigned)ch, c->r[14]);
    DsGlyph g;
    if (ch > 0x20 && ds_glyph(font, (u16)ch, &g)) {
        /* a letter drawn over others of its canvas replaces them (a new page, a menu redrawn) */
        int x0 = x + g.left, x1 = x0 + g.gw;
        int n = 0;
        for (int i = 0; i < g_ngl; i++) {
            TfGlyph *o = &g_gl[i];
            int keep = 1;
            if (o->canvas == cv && o->y < y + g.chh && y < o->y + g.chh) {
                DsGlyph og; int ox0 = o->x, ox1 = o->x + 8;
                if (ds_glyph(o->font, o->ch, &og)) { ox0 = o->x + og.left; ox1 = ox0 + og.gw; }
                if (ox0 < x1 && x0 < ox1) keep = 0;
            }
            if (keep) g_gl[n++] = *o;
        }
        g_ngl = n;
        if (g_ngl == TF_MAX) { memmove(g_gl, g_gl + TF_MAX / 4, sizeof g_gl[0] * (TF_MAX - TF_MAX / 4)); g_ngl -= TF_MAX / 4; }
        g_gl[g_ngl++] = (TfGlyph){cv, font, (s16)x, (s16)y, (u16)ch, (u8)cl, g_frames};
        g_tf_change++;
    }
    hle_canvas_draw_char_orig(c);
    if (g_tf_ctx_cb) g_tf_ctx_cb(c);
}

/* ---------------------------------------------------------------- the new font */
static stbtt_fontinfo g_tt;
static int g_tt_ok = -1;
static float g_tt_scale1;   /* stbtt scale for 1 pixel per em */
static int tt_init(void) {
    if (g_tt_ok >= 0) return g_tt_ok;
    g_tt_ok = stbtt_InitFont(&g_tt, k_tf_rocknroll, stbtt_GetFontOffsetForIndex(k_tf_rocknroll, 0)) != 0;
    if (g_tt_ok) g_tt_scale1 = stbtt_ScaleForMappingEmToPixels(&g_tt, 1.0f);
    return g_tt_ok;
}
int tf_has_char(u32 code) { return tt_init() && stbtt_FindGlyphIndex(&g_tt, (int)code) != 0; }
/* a letter's coverage at an em size, with a quarter-pixel shift (cached) */
typedef struct { u32 code; int em4, sub; int w, h, x0, y0; float ix0, ix1; u8 *cov; u64 used; } TtGlyph;
#define TT_CACHE 384
static TtGlyph g_ttc[TT_CACHE];
static const TtGlyph *tt_glyph(u32 code, float em, int sub) {
    int em4 = (int)lroundf(em * 4);
    TtGlyph *old = &g_ttc[0];
    for (int i = 0; i < TT_CACHE; i++) {
        TtGlyph *t = &g_ttc[i];
        if (t->cov && t->code == code && t->em4 == em4 && t->sub == sub) { t->used = g_frames; return t; }
        if (!t->cov || (old->cov && t->used < old->used)) old = t;
    }
    free(old->cov); memset(old, 0, sizeof *old);
    float s = g_tt_scale1 * em4 * 0.25f;
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBoxSubpixel(&g_tt, (int)code, s, s, sub * 0.25f, 0, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) { w = h = 0; }
    old->cov = malloc(w * h > 0 ? (size_t)w * h : 1);
    if (w * h > 0) stbtt_MakeCodepointBitmapSubpixel(&g_tt, old->cov, w, h, w, s, s, sub * 0.25f, 0, (int)code);
    int ix0, iy0, ix1, iy1;   /* the letter's outline box, unshifted (centring) */
    stbtt_GetCodepointBox(&g_tt, (int)code, &ix0, &iy0, &ix1, &iy1);
    old->code = code; old->em4 = em4; old->sub = sub; old->w = w; old->h = h; old->x0 = x0; old->y0 = y0;
    old->ix0 = ix0 * s; old->ix1 = ix1 * s; old->used = g_frames;
    return old;
}

/* ---------------------------------------------------------------- finding the letters in a picture */
/* Where each canvas's letters were found in each picture, or that they weren't (2026-12-21, playtest: the Collection and
 * its letters ran at 5-15 fps with the text font on). Those screens have 16 canvases with letters over 4 pictures a
 * frame: with room for 32 places, and the places not found taken first when room was needed, a canvas not in a picture
 * was searched for there again almost every frame (a whole-picture search each time, ~200 ms a frame). Now there is
 * room for every pair, the least recently used goes, and a canvas not found isn't searched for again while neither its
 * letters (key) nor the picture (hash) changed; while only the picture changes (something moving on it), the searches
 * thin out to one every 20, 40 .. 320 frames. */
typedef struct { const u32 *pic; u32 canvas; int ox, oy, found, tries, fresh; u64 frame, retry, used; u32 key, hash; } Where;
#define WHERE_N 256
static Where g_where[WHERE_N];
static int match_glyph(const u32 *s, int sw, int cx, int cy, int cw, int ch, const TfGlyph *t, const DsGlyph *g, int ox, int oy, u32 *col) {
    /* 1: every full pixel of the letter in one colour, unlike most clear pixels of its cell; 0 not; -1 outside */
    int x0 = ox + t->x + g->left, y0 = oy + t->y;
    if (x0 < cx || y0 < cy || x0 + g->cw > cx + cw || y0 + g->chh > cy + ch) return -1;
    u32 c3 = 0; int n3 = 0, nclear = 0, ndiff = 0, full = (1 << g->bpp) - 1;
    for (int j = 0; j < g->chh; j++)
        for (int i = 0; i < g->cw; i++) {
            if (ds_px(g, i, j) != full) continue;
            u32 p = s[(y0 + j) * sw + x0 + i];
            if (!(p >> 24)) return 0;
            if (!n3) c3 = p; else if (p != c3) return 0;
            n3++;
        }
    if (!n3) return 0;
    for (int j = 0; j < g->chh; j++)
        for (int i = 0; i < g->gw && i < g->cw; i++)
            if (!ds_px(g, i, j)) { nclear++; ndiff += s[(y0 + j) * sw + x0 + i] != c3; }
    if (nclear && ndiff * 4 < nclear * 3) return 0;
    *col = c3;
    return 1;
}
/* where the canvas's letters are in this picture (crop): its offset, or 0 */
static int locate(const u32 *s, int sw, int cx, int cy, int cw, int ch, u32 canvas, u32 hash, int *ox, int *oy) {
    /* the letters of this canvas, newest first, at most 24 */
    int idx[24], n = 0;
    for (int i = g_ngl - 1; i >= 0 && n < 24; i--) if (g_gl[i].canvas == canvas) idx[n++] = i;
    if (!n) return 0;
    /* (only this run of letters: a message box's earlier page stays in the list until a letter of the new page lands on
     * each of its letters, but the page itself was cleared, so those letters are in no picture; a pause of more than 40
     * frames before a letter (the player reading the page) starts a new run. Their misses made a box that was still
     * typing fail the test below, and the DS font showed until the page was done: playtest) */
    for (int k = 1; k < n; k++) if (g_gl[idx[k - 1]].frame - g_gl[idx[k]].frame > 40) { n = k; break; }
    /* (and the letters drawn in the last two frames aren't in this picture yet: the picture is a frame behind the
     * letters noted; they are neither looked for nor held against a place) */
    u8 fresh[24];
    for (int k = 0; k < n; k++) fresh[k] = g_frames - g_gl[idx[k]].frame <= 2;
    u32 key = (u32)g_gl[idx[0]].frame * 977u + (u32)n * 31u + (u32)g_gl[idx[0]].ch;   /* (this canvas's letters, as they are now) */
    Where *w = NULL, *old = &g_where[0];
    for (int i = 0; i < WHERE_N; i++) {
        if (g_where[i].pic == s && g_where[i].canvas == canvas) { w = &g_where[i]; break; }
        if (g_where[i].used < old->used) old = &g_where[i];
    }
    if (w) w->used = g_frames;
    if (w && !w->found && !w->fresh && w->key == key && (w->hash == hash || g_frames < w->retry)) return 0;   /* (searched: nothing new since) */
    /* the place found before, if the letters still match there */
    DsGlyph g[24];
    int ng = 0;
    for (int k = 0; k < n; k++) if (ds_glyph(g_gl[idx[k]].font, g_gl[idx[k]].ch, &g[k])) ng++; else g[k].cw = 0;
    if (!ng) return 0;
    if (w && !w->found && g_frames < w->frame + 3) return 0;   /* (and not more than once every 3 frames while letters keep
                                                                * coming: the file screen's letters change every frame, and
                                                                * a full search of each picture each frame was a tenth of
                                                                * its time) */
    if (w && w->found) {
        int good = 0, bad = 0; u32 col;
        for (int k = 0; k < n && good + bad < 6; k++) {
            if (!g[k].cw || fresh[k]) continue;
            int r = match_glyph(s, sw, cx, cy, cw, ch, &g_gl[idx[k]], &g[k], w->ox, w->oy, &col);
            if (r > 0) good++; else if (r == 0) bad++;
        }
        if ((good && good >= bad * 2) || (!good && !bad)) { w->frame = g_frames; *ox = w->ox; *oy = w->oy; return 1; }   /* (no letter to judge by yet: as before) */
    }
    /* searched for: the newest letter with ink, its first full pixel against every pixel of the picture */
    int r0 = -1, i0 = 0, j0 = 0;
    for (int k = 0; k < n && r0 < 0; k++) {
        if (!g[k].cw || fresh[k]) continue;
        int full = (1 << g[k].bpp) - 1;
        for (int j = 0; j < g[k].chh && r0 < 0; j++)
            for (int i = 0; i < g[k].cw; i++) if (ds_px(&g[k], i, j) == full) { r0 = k; i0 = i; j0 = j; break; }
    }
    /* (a line's first frames: every letter of it is that new, so none could anchor and the DS's letters showed for a
     * moment before the new font (playtest 2026-12-19). A letter drawn a frame or two ago is in the picture already
     * (the picture lags the letters by about one), so it may anchor the place when nothing older can, if it has enough
     * ink not to be found by chance (12+ full pixels); the frames after check the place against older letters) */
    if (r0 < 0)
        for (int k = 0; k < n && r0 < 0; k++) {
            if (!g[k].cw || g_frames - g_gl[idx[k]].frame < 1) continue;
            int full = (1 << g[k].bpp) - 1, ink = 0, fi = -1, fj = 0;
            for (int j = 0; j < g[k].chh; j++)
                for (int i = 0; i < g[k].cw; i++) if (ds_px(&g[k], i, j) == full) { ink++; if (fi < 0) { fi = i; fj = j; } }
            if (ink >= 12) { r0 = k; i0 = fi; j0 = fj; }
        }
    if (r0 < 0) return 0;
    const TfGlyph *t0 = &g_gl[idx[r0]];
    for (int y = cy; y < cy + ch; y++)
        for (int x = cx; x < cx + cw; x++) {
            if (!(s[y * sw + x] >> 24)) continue;
            int tx = x - (t0->x + g[r0].left + i0), ty = y - (t0->y + j0);
            u32 col;
            if (match_glyph(s, sw, cx, cy, cw, ch, t0, &g[r0], tx, ty, &col) <= 0) continue;
            int good = 1, bad = 0;
            for (int k = 0; k < n && good + bad < 8; k++) {
                if (k == r0 || !g[k].cw || fresh[k]) continue;
                int r = match_glyph(s, sw, cx, cy, cw, ch, &g_gl[idx[k]], &g[k], tx, ty, &col);
                if (r > 0) good++; else if (r == 0) bad++;
            }
            int nold = 0; for (int k = 0; k < n; k++) nold += g[k].cw && !fresh[k];
            if (bad * 3 > good || good < (nold < 3 ? nold : 3)) continue;
            if (!w) { w = old; }
            *w = (Where){s, canvas, tx, ty, 1, 0, 0, g_frames, 0, g_frames, key, hash};
            *ox = tx; *oy = ty;
            return 1;
        }
    int anyfresh = 0; for (int k = 0; k < n; k++) anyfresh |= fresh[k];   /* (letters too new to judge: looked at again in 3 frames) */
    int tries = w && !w->found && w->key == key && !anyfresh ? w->tries + 1 : 0;
    if (!w) w = old;
    *w = (Where){s, canvas, 0, 0, 0, tries, anyfresh, g_frames, g_frames + (anyfresh ? 3u : 20u << (tries < 4 ? tries : 4)), g_frames, key, hash};   /* (again on new letters, a
                                                                                                    * changed picture, at most every 20 .. 320 frames) */
    return 0;
}

/* ---------------------------------------------------------------- for single.c */
int tf_active(void) { return g_text_font && g_ngl > 0 && tt_init(); }
u32 tf_change(void) { return g_tf_change; }

/* The letters shown in a picture's crop: a copy of the crop with the DS letters painted out (pitch cw, in
 * *clean, which this keeps per picture), and the letters to draw (crop coordinates). The count, 0 if none. */
static TfPlaced g_pl[TF_MAX];
typedef struct { const u32 *pic; int cx, cy, cw, ch; u32 *buf; u8 *mask; u64 used; } Clean;
static Clean g_clean[8];
int tf_prepare(const u32 *s, int sw, int cx, int cy, int cw, int ch, const u32 **clean, const TfPlaced **out) {
    *clean = NULL; *out = NULL;
    if (!tf_active() || cw <= 0 || ch <= 0) return 0;
    /* the canvases with letters */
    u32 cvs[16]; int ncv = 0;
    for (int i = g_ngl - 1; i >= 0 && ncv < 16; i--) {
        int k = 0; while (k < ncv && cvs[k] != g_gl[i].canvas) k++;
        if (k == ncv) cvs[ncv++] = g_gl[i].canvas;
    }
    int np = 0;
    Clean *cl = NULL;
    u32 hash = 2166136261u;   /* (the crop's pixels, for locate: a picture unchanged since a search that failed isn't searched again) */
    for (int y = cy; y < cy + ch; y++) { const u32 *r = &s[y * sw + cx]; u32 h = 0; for (int x = 0; x < cw; x++) h = (h ^ r[x]) * 16777619u + (u32)x; hash = (hash ^ h) * 16777619u; }
    for (int c = 0; c < ncv; c++) {
        int ox, oy;
        int lok = locate(s, sw, cx, cy, cw, ch, cvs[c], hash, &ox, &oy);
        if (!lok) {   /* a canvas not seen anywhere for half a minute since its last letter: forgotten */
            u64 newest = 0; for (int i = 0; i < g_ngl; i++) if (g_gl[i].canvas == cvs[c] && g_gl[i].frame > newest) newest = g_gl[i].frame;
            int seen = 0; for (int i = 0; i < WHERE_N; i++) if (g_where[i].canvas == cvs[c] && g_where[i].found && g_frames - g_where[i].frame < 1800) seen = 1;
            if (!seen && g_frames - newest > 1800) { int n = 0; for (int i = 0; i < g_ngl; i++) if (g_gl[i].canvas != cvs[c]) g_gl[n++] = g_gl[i]; g_ngl = n; g_tf_change++; }
        }
        { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_TFLOG") != NULL;
          if (dbg && g_frames % 30 == 0) fprintf(stderr, "[tf]   canvas %08x located %d at %d,%d\n", cvs[c], lok, lok ? ox : 0, lok ? oy : 0); }
        if (!lok) continue;
        for (int i = 0; i < g_ngl && np < TF_MAX; i++) {
            const TfGlyph *t = &g_gl[i];
            if (t->canvas != cvs[c] || !tf_has_char(t->ch)) continue;
            DsGlyph g; u32 col;
            if (!ds_glyph(t->font, t->ch, &g) || match_glyph(s, sw, cx, cy, cw, ch, t, &g, ox, oy, &col) <= 0) continue;
            if (!cl) {   /* this picture's copy */
                Clean *old = &g_clean[0];
                for (int k = 0; k < 8; k++) {
                    if (g_clean[k].pic == s && g_clean[k].cx == cx && g_clean[k].cy == cy && g_clean[k].cw == cw && g_clean[k].ch == ch) { cl = &g_clean[k]; break; }   /* (by the crop's place too:
                                                                         * two crops of one picture of the same size shared a copy,
                                                                         * and the 2D filter's cache, keyed by it, mixed them) */
                    if (g_clean[k].used < old->used) old = &g_clean[k];
                }
                if (!cl) {
                    cl = old; free(cl->buf); free(cl->mask);
                    *cl = (Clean){s, cx, cy, cw, ch, malloc((size_t)cw * ch * 4), malloc((size_t)cw * ch), 0};
                    if (!cl->buf || !cl->mask) { free(cl->buf); free(cl->mask); memset(cl, 0, sizeof *cl); return 0; }
                }
                cl->used = g_frames;
                for (int y = 0; y < ch; y++) memcpy(&cl->buf[y * cw], &s[(cy + y) * sw + cx], (size_t)cw * 4);
                memset(cl->mask, 0, (size_t)cw * ch);
            }
            int x0 = ox + t->x + g.left - cx, y0 = oy + t->y - cy;
            for (int j = 0; j < g.chh; j++) for (int ii = 0; ii < g.cw; ii++) if (ds_px(&g, ii, j)) cl->mask[(y0 + j) * cw + x0 + ii] = 1;
            g_pl[np++] = (TfPlaced){(float)(ox + t->x - cx), (float)(y0), (float)g.left, (float)g.gw, (float)g.adv, (float)g.chh, (float)g.base, col, t->ch};
        }
    }
    { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_TFLOG") != NULL;
      if (dbg && g_frames % 30 == 0) fprintf(stderr, "[tf] prepare f%llu pic %p %dx%d+%d+%d sw %d: %d letters noted, %d canvases, %d placed\n", (unsigned long long)g_frames, (const void *)s, cw, ch, cx, cy, sw, g_ngl, ncv, np); }
    if (!np || !cl) return 0;
    /* the DS letters painted out: each of their pixels from the nearest clear pixels beside it in its row */
    for (int y = 0; y < ch; y++) {
        u32 *row = &cl->buf[y * cw]; const u8 *m = &cl->mask[y * cw];
        for (int x = 0; x < cw; x++) {
            if (!m[x]) continue;
            int a = x - 1; while (a >= 0 && m[a]) a--;
            int b = x + 1; while (b < cw && m[b]) b++;
            int run = b - a;
            if (a < 0 && b >= cw) continue;
            if (a < 0) { for (int k = x; k < b; k++) row[k] = row[b]; x = b; continue; }
            if (b >= cw || run > 24) { for (int k = x; k < b && k < cw; k++) row[k] = row[a]; x = b; continue; }
            u32 pa = row[a], pb = row[b];
            for (int k = x; k < b; k++) {
                int f = (k - a) * 256 / run;
                u32 o = 0;
                for (int sh = 0; sh < 32; sh += 8) { int va = (pa >> sh) & 255, vb = (pb >> sh) & 255; o |= (u32)((va * (256 - f) + vb * f) >> 8) << sh; }
                row[k] = o;
            }
            x = b;
        }
    }
    *clean = cl->buf; *out = g_pl;
    return np;
}

/* the new font's letters drawn into an enlarged picture (k times the crop; pitch in pixels) */
float g_tf_em = 12.6f, g_tf_base = 0.0f;
void tf_draw(u32 *dst, int dw, int dh, int pitch, float k, const TfPlaced *p, int n) {
    if (!tt_init()) return;
    { static int env = -1; if (env < 0) { const char *e = getenv("PH_TFEM"); if (e) g_tf_em = (float)atof(e); e = getenv("PH_TFBASE"); if (e) g_tf_base = (float)atof(e); env = 1; } }
    float em = g_tf_em * k;
    int asc, desc, gap; stbtt_GetFontVMetrics(&g_tt, &asc, &desc, &gap);
    for (int i = 0; i < n; i++) {
        const TfPlaced *q = &p[i];
        /* the DS letter's middle and baseline */
        float mx = (q->pen + q->left + q->gw * 0.5f) * k;
        float by = (q->y + q->base + g_tf_base) * k;
        float s = g_tt_scale1 * em;
        int ix0, iy0, ix1, iy1; stbtt_GetCodepointBox(&g_tt, (int)q->ch, &ix0, &iy0, &ix1, &iy1);
        float gx = mx - (ix0 + ix1) * 0.5f * s;   /* the pen position that centres the letter */
        int px = (int)floorf(gx); int sub = (int)((gx - px) * 4) & 3;
        const TtGlyph *t = tt_glyph(q->ch, em, sub);
        if (!t->w) continue;
        int x0 = px + t->x0, y0 = (int)lroundf(by) + t->y0;
        u32 c = q->col; int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
        for (int j = 0; j < t->h; j++) {
            int y = y0 + j; if (y < 0 || y >= dh) continue;
            for (int ii = 0; ii < t->w; ii++) {
                int x = x0 + ii; if (x < 0 || x >= dw) continue;
                int a = t->cov[j * t->w + ii]; if (!a) continue;
                u32 *d = &dst[y * pitch + x]; u32 o = *d;
                int da = o >> 24;
                int oa = da + ((255 - da) * a + 127) / 255;
                if (!oa) continue;
                int wd = da * (255 - a) / 255;   /* the old colour's share of the new alpha, times 255 */
                int r = ((((o >> 16) & 255) * wd) + cr * a + oa / 2) / oa;
                int g = ((((o >> 8) & 255) * wd) + cg * a + oa / 2) / oa;
                int b = (((o & 255) * wd) + cb * a + oa / 2) / oa;
                *d = (u32)oa << 24 | (u32)(r > 255 ? 255 : r) << 16 | (u32)(g > 255 ? 255 : g) << 8 | (u32)(b > 255 ? 255 : b);
            }
        }
    }
}
/* one letter of the new font (the port's own text): its coverage, placed with its middle at mx and its baseline at
 * by (canvas pixels), at an em size; 0 if the font hasn't got it */
int tf_letter(u32 code, float em, float mx, float by, int *x0, int *y0, int *w, int *h, const u8 **cov) {
    if (!tf_has_char(code)) return 0;
    float s = g_tt_scale1 * em;
    int ix0, iy0, ix1, iy1; stbtt_GetCodepointBox(&g_tt, (int)code, &ix0, &iy0, &ix1, &iy1);
    float gx = mx - (ix0 + ix1) * 0.5f * s;
    int px = (int)floorf(gx); int sub = (int)((gx - px) * 4) & 3;
    const TtGlyph *t = tt_glyph(code, em, sub);
    *x0 = px + t->x0; *y0 = (int)lroundf(by) + t->y0; *w = t->w; *h = t->h; *cov = t->cov;
    return 1;
}
/* after a save state's load the letters noted belong to another moment */
void tf_reset(void) { g_ngl = 0; memset(g_where, 0, sizeof g_where); g_tf_change++; }
/* (after a state load: the place cache's frames are from a later time than the clock now, so "not found, don't look again
 * until frame N" held for minutes and old entries were never evicted; review 2026-12-21. The letters noted stay) */
void tf_state_loaded(void) { memset(g_where, 0, sizeof g_where); g_tf_change++; }
