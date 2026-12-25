/* SOLID MODELS FOR THE GAME'S FLAT PICTURES (Settings > Display > Flat objects: Pictures / Solid models; off unless
 * chosen). Asked for 2026-12-23 after the reDS trailer: "go ahead and create models that you can't find in game for
 * the sprite based objects".
 *
 * Some of the game's objects are one square picture that always turns to face the camera (an NNS billboard: the
 * model's script has a BB command, and the shape under it is a single 4-corner quad): pots, barrels, small rocks,
 * grass, bushes, bombs at sea... Found by scanning every model in the ROM (twin notes item 149). Here, on the graphics card's
 * path only, each such quad is drawn as a solid made from its own picture:
 *   - drawn shapes (as the trailer's "replacement models"): a profile turned round an upright axis, sized by the
 *     picture and painted from it (turn_profile): the pot (a round belly, a neck, a rolled lip, a hollow dark mouth),
 *     barrels (eight-sided stacked bands, a sunk lid; as many bands as the picture's outline has bulges), the drum
 *     (the same, round), the rock (a rounded box). The picture's top rows show a mouth or lid as an ellipse seen from
 *     above: it goes on the top; the rows below it wrap evenly round the body (each row's span across the front half,
 *     mirrored on the back), so bands run right round;
 *   - PILLOW: the outline puffed out front and back, as deep at each point as a sphere fitting the outline there
 *     (bushes, the sea bomb, the octorok's shell, the spirit, bees, the round tree); both sides take the texel in line;
 *   - CROSS: the picture on three upright planes 60 degrees apart (grass, tall grass, the spiky bush).
 * Every solid stands on the world's up (assist.c's assist_ph_up: a billboard faces the camera, so the picture's own
 * up leans back with the camera's pitch), sits on the picture's bottom, and is as tall as fits the picture from the
 * game's camera. PH's camera looks steeply down, so in play a drawn shape shows its top the way the game's own 3D
 * objects do (chosen over leaning them toward the camera); from other angles (a clip's free camera) it is
 * round and has depth.
 *
 * How a quad is recognised: billboards keep one depth (w) at all four corners; the texture's key (its texels and
 * block words, without the palette: vram_key) is compared with keys made here, at the first use, from the same
 * texture's bytes in the ROM's files (the islands' bushes and grass: the map's texture set, by key). Placing: the
 * quad's corners give the picture's plane in view space (x = clip x / the lens's sx, y likewise, z = -w); a mesh
 * point (U, V, D: across, down the picture, toward the camera, in U's units) goes to the base point plus U along the
 * right, the height along the world's up, D along level-toward-the-camera, and back to clip space (w = -z; clip z on
 * this frame's z-against-w line). */
#include "rt.h"
#include "gpu3d_poly.h"
#include "romfs.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_solid_objects;   /* setting (solid_objects): 0 the game's pictures, 1 solid models */

enum { K_PILLOW, K_CROSS, K_POT, K_BARREL, K_DRUM, K_ROCK };   /* (the last four: drawn shapes, turn_profile) */
typedef struct { const char *file, *tex; int kind; float depth; u64 key; } Def;   /* key: a map texture (file NULL) */
static const Def k_ph_defs[] = {
    {"MapObj/tsubo.nsbtx", "tsubo", K_POT, 1}, {"MapObj/tsubo.nsbtx", "tsuboB", K_POT, 1}, {"MapObj/tsubo.nsbtx", "tsuboC", K_POT, 1},
    {"MapObj/taru.nsbtx", "mokutaru", K_BARREL, 1}, {"MapObj/seataru.nsbtx", "mokutaru", K_BARREL, 1}, {"MapObj/drum.nsbtx", "drum", K_DRUM, 1},
    {"MapObj/grass.nsbtx", "grass1", K_CROSS, 1}, {"MapObj/grass.nsbtx", "grass2", K_CROSS, 1}, {"MapObj/grass.nsbtx", "grass3", K_CROSS, 1},
    {"MapObj/stone.nsbtx", "stone", K_ROCK, 0.85f}, {"Npc/OctaShell.nsbtx", "okt_a_iwa", K_PILLOW, 0.9f},
    {"Ship/sea_bomb_nsbtx.bin", "sea_bomb", K_PILLOW, 1}, {"Npc/Spirit.nsbtx", "spirit", K_PILLOW, 0.45f},
    {"Npc/Bee.nsbtx", "bee", K_PILLOW, 0.6f},
    {"MapObj/tree_0.nsbtx", "tree0", K_PILLOW, 0.5f},
    /* the islands' tall grass and bushes (Map/maptex.narc, 32 x 32), by key */
    {NULL, "tallgrass1", K_CROSS, 1, 0x9621f37c1cdc0943ull}, {NULL, "tallgrass2", K_CROSS, 1, 0x76ed8b78512d1371ull},
    {NULL, "tallgrass3", K_CROSS, 1, 0xe8d58efb13c4c9b4ull}, {NULL, "flowers", K_CROSS, 1, 0xf2fc8aaefbf32a6full},
    {NULL, "bush1", K_PILLOW, 0.7f, 0x4c2ee0ef3bdb71edull}, {NULL, "bush2", K_CROSS, 1, 0xd5c30b317d45685dull},
    {NULL, "bush3", K_PILLOW, 0.7f, 0x06dcc392cd1352b2ull}, {NULL, "bush4", K_PILLOW, 0.7f, 0x7e978d783af2c813ull},
    {NULL, "sprout", K_CROSS, 1, 0x3f6b3bff2811b23dull},
};
#define NDEF ((int)(sizeof k_ph_defs / sizeof k_ph_defs[0]))

typedef struct { float u, v, d, tu, tv, shade; } MV;   /* U, V: 0..1 across the texture; D: toward the camera, U's units;
                                                        TU, TV: the texel shown (cross planes: 0..1 across the quad's own) */
typedef struct { MV v[3]; } MT;
typedef struct { MT *t; int nt; int w, h; u64 key; int own_tex; float ax, vt, vb, vart, dtop, dbot; } Mesh;   /* vart: the top of what the picture draws (V; above vt when the picture shows the top surface as an ellipse) */   /* ax: the upright axis (U); vt..vb: its rows (V); dtop / dbot: how far it reaches back at the top and forward at the bottom (U) */   /* upright (turned ones): axis ax, rows vt..vb, end radii rt, rb (U, V units) */   /* own_tex: TU, TV span the quad's texels */
static Mesh g_mesh[NDEF];
static int g_ready;   /* 0 not yet, 1 made, -1 nothing usable */

/* ---- the ROM's texture files */
static u32 g32(const u8 *d, u32 o) { u32 v; memcpy(&v, d + o, 4); return v; }
static u16 g16(const u8 *d, u32 o) { u16 v; memcpy(&v, d + o, 2); return v; }
static int dict(const u8 *b, u32 n, u32 off, u32 *data, char (*names)[17], int max) {   /* NNS dictionary */
    if (off + 8 > n) return 0;
    int cnt = b[off + 1]; u32 p = off + g16(b, off + 6);
    if (p + 4 > n) return 0;
    u32 unit = g16(b, p), d0 = p + 4, nm = d0 + unit * (u32)cnt;
    if (nm + 16u * (u32)cnt > n) return 0;
    if (cnt > max) cnt = max;
    for (int i = 0; i < cnt; i++) { data[i] = d0 + unit * (u32)i; memcpy(names[i], b + nm + 16u * (u32)i, 16); names[i][16] = 0; }
    return cnt;
}
static u64 fnv(u64 h, const u8 *q, u32 n) { for (u32 i = 0; i < n; i++) { h ^= q[i]; h *= 0x100000001B3ull; } return h; }
static void c555(u16 v, u8 *c) { c[0] = (u8)((v & 31) * 255 / 31); c[1] = (u8)(((v >> 5) & 31) * 255 / 31); c[2] = (u8)(((v >> 10) & 31) * 255 / 31); }

/* A texture's key: its texels (and for 4x4-compressed ones the block words) with its format and size, but not its
 * palette. (The texture packs' hash, gpu3d.c tex_hash, also takes the palette as far as the texture can reach, and
 * for some of the map's textures that runs past their own palette into whatever the game loaded next.) */
static const int k_bits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
static u64 key_seed(int fmt, int w, int h) { return 0xCBF29CE484222325ull ^ ((u64)fmt << 32) ^ ((u64)w << 40) ^ ((u64)h << 48); }
static u64 key_bytes(int fmt, int w, int h, const u8 *tex, const u8 *idx) {
    u64 k = fnv(key_seed(fmt, w, h), tex, (u32)(w * h * k_bits[fmt] / 8));
    if (fmt == 5) k = fnv(k, idx, (u32)(w / 4) * (u32)(h / 4) * 2);
    return k;
}
/* its alpha, 0 / 1 per texel (4x4: index 3 is clear in modes 0 and 1) */
static u8 *alpha_of(int fmt, int w, int h, int c0, const u8 *t, const u8 *idx) {
    u8 *a = calloc((size_t)w * h, 1);
    if (!a) return NULL;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int i = y * w + x, on = 1;
            switch (fmt) {
            case 1: on = (t[i] >> 5) >= 4; break;
            case 2: on = !(c0 && !((t[i / 4] >> (2 * (i % 4))) & 3)); break;
            case 3: on = !(c0 && !((t[i / 2] >> (4 * (i % 2))) & 15)); break;
            case 4: on = !(c0 && !t[i]); break;
            case 6: on = (t[i] >> 3) >= 16; break;
            case 7: on = (g16(t, 2u * (u32)i) & 0x8000) != 0; break;
            case 5: {
                int blk = (y / 4) * (w / 4) + x / 4;
                int k = (g32(t, (u32)blk * 4) >> (2 * ((y % 4) * 4 + x % 4))) & 3, mode = g16(idx, (u32)blk * 2) >> 14;
                on = !(k == 3 && (mode == 0 || mode == 1)); break;
            }
            }
            a[i] = (u8)on;
        }
    return a;
}
/* the texture `name` of a texture file (BTX0, or a model file's TEX0) */
static int load_tex(const char *file, const char *name, u8 **alpha, int *w_out, int *h_out, u64 *key) {
    u32 n = 0; const u8 *d = romfs_file(file, &n); u8 *own = NULL;
    if (!d || n < 32) return 0;
    if (memcmp(d, "BTX0", 4) && d[0] == 0x10) { u32 un = 0; own = lz10_decode(d, n, &un); if (!own) return 0; d = own; n = un; }
    int ok = 0;
    if (memcmp(d, "BTX0", 4) && memcmp(d, "BMD0", 4)) goto done;
    u32 o = 0;
    for (int k = 0; k < g16(d, 14) && k < 8; k++) { u32 bo = g32(d, 16 + 4u * (u32)k); if (bo + 0x3C <= n && !memcmp(d + bo, "TEX0", 4)) o = bo; }
    if (!o) goto done;
    u32 texdata = o + g32(d, o + 0x14), tex4 = o + g32(d, o + 0x24), tex4i = o + g32(d, o + 0x28);
    u32 tdat[64]; char tn[64][17];
    int nt = dict(d, n, o + g16(d, o + 0x0E), tdat, tn, 64);
    int ti = -1; for (int i = 0; i < nt; i++) if (!strcmp(tn[i], name)) ti = i;
    if (ti < 0) goto done;
    u32 p = g32(d, tdat[ti]);
    int fmt = (p >> 26) & 7, w = 8 << ((p >> 20) & 7), h = 8 << ((p >> 23) & 7), c0 = (p >> 29) & 1;
    u32 off = (p & 0xFFFF) << 3;
    if (!fmt) goto done;
    u32 tsz = (u32)(w * h * k_bits[fmt] / 8), tbase = fmt == 5 ? tex4 + off : texdata + off, ib = tex4i + off / 2;
    if (tbase + tsz > n || (fmt == 5 && ib + (u32)(w / 4) * (u32)(h / 4) * 2 > n)) goto done;
    *key = key_bytes(fmt, w, h, d + tbase, d + ib);
    if (!(*alpha = alpha_of(fmt, w, h, c0, d + tbase, d + ib))) goto done;
    *w_out = w; *h_out = h; ok = 1;
done:
    free(own);
    return ok;
}
/* a texture of the map's own set (Map/maptex.narc: each 4x4 texture is three members, block words, palette,
 * texels), found by its key: the bushes and tall grass of the islands */
static int load_maptex(u64 want, int w, int h, u8 **alpha) {
    u32 n = 0; const u8 *d = romfs_file("Map/maptex.narc", &n);
    if (!d) return 0;
    u32 tsz = (u32)(w * h / 4), isz = tsz / 2;
    int cnt = narc_count(d, n);
    for (int i = 2; i < cnt; i++) {
        u32 s0 = 0, s2 = 0; const u8 *ix = narc_member(d, n, i - 2, &s0), *tx = narc_member(d, n, i, &s2);
        if (!ix || !tx || s0 != isz || s2 != tsz || key_bytes(5, w, h, tx, ix) != want) continue;
        return (*alpha = alpha_of(5, w, h, 0, tx, ix)) != NULL;
    }
    return 0;
}

/* ---- the meshes (in the picture's own coordinates) */
static int add_tri(Mesh *m, int *cap, MV a, MV b, MV c) {
    if (m->nt >= *cap) { int nc = *cap ? *cap * 2 : 256; MT *t = realloc(m->t, sizeof(MT) * (size_t)nc); if (!t) return 0; m->t = t; *cap = nc; }
    m->t[m->nt].v[0] = a; m->t[m->nt].v[1] = b; m->t[m->nt].v[2] = c; m->nt++;
    return 1;
}
static int row_span(const u8 *a, int w, int y, int *l, int *r) {
    *l = w; *r = -1;
    for (int x = 0; x < w; x++) if (a[y * w + x]) { if (x < *l) *l = x; *r = x; }
    return *r >= *l;
}
/* cross-sections for the drawn shapes below (round, eight-sided, a rounded square) and their light */
enum { XS_ROUND, XS_OCT, XS_SQUARE };
static float ring_x(int xs, float th) { float c = cosf(th), s = sinf(th); if (xs != XS_SQUARE) return c; float n = sqrtf(sqrtf(c * c * c * c + s * s * s * s)); return c / n; }
static float ring_z(int xs, float th) { float c = cosf(th), s = sinf(th); if (xs != XS_SQUARE) return s; float n = sqrtf(sqrtf(c * c * c * c + s * s * s * s)); return s / n; }
static float light(float nx, float ny, float nz) {   /* (object frame: x right, y up, z toward the camera; light from up, front, left) */
    float n = sqrtf(nx * nx + ny * ny + nz * nz); if (n <= 0) return 0.85f;
    float d = (-0.40f * nx + 0.80f * ny + 0.45f * nz) / n;
    float s = 0.78f + 0.37f * (d > 0 ? d : 0);
    return s > 1 ? 1 : s;
}
/* Drawn shapes (as the trailer's replacement models): a profile turned round an upright axis, sized by the picture
 * (its widest row is the widest ring) and painted from it. The picture's top rows show the mouth or lid as an
 * ellipse seen from above: the outside takes the rows below it (its texels spread evenly round: each row's span across
 * the front half, mirrored on the back, so bands run right round), a lip or lid takes the drawn ellipse, an inside
 * takes the mouth's dark. */
enum { SRC_BODY, SRC_RIM, SRC_DARK, SRC_CAP };   /* (CAP: a top or base seen straight on: the row at its height, across by x) */
typedef struct { float r, y; int src; } PP;   /* radius (of the widest), height (0 the top .. 1 the base), texel source */
static void turn_profile(Mesh *m, const u8 *a, int w, int h, float depth, const PP *pr, int np, int xs, int faceted, int closed_top) {
    int y0 = -1, y1 = -1;
    for (int y = 0; y < h; y++) { int l, r; if (row_span(a, w, y, &l, &r)) { if (y0 < 0) y0 = y; y1 = y; } }
    if (y0 < 0 || y1 - y0 < 6 || h > 256) return;
    float L[256], Rr[256], rb = 0, axis = 0; int nax = 0;
    for (int y = y0; y <= y1; y++) { int l, r; if (!row_span(a, w, y, &l, &r)) { l = w / 2; r = w / 2; } L[y] = (float)l; Rr[y] = (float)r; float hw = (r - l + 1) * 0.5f; if (hw > rb) rb = hw; axis += (l + r + 1) * 0.5f; nax++; }
    axis /= (float)nax;
    float topw = 0; for (int y = y0; y <= y0 + 2; y++) if (Rr[y] - L[y] + 1 > topw) topw = Rr[y] - L[y] + 1;
    int eh = closed_top ? 0 : (int)(0.32f * topw + 0.5f); if (!closed_top && eh < 2) eh = 2;
    float ecy = y0 + eh * 0.5f, erx = topw * 0.5f, ery = eh * 0.5f, rtop = 0;   /* the drawn ellipse (texels) */
    for (int k = 0; k < np; k++) if (pr[k].src == SRC_RIM && pr[k].r > rtop) rtop = pr[k].r;
    if (rtop <= 0) rtop = 1;
    float by0 = y0 + eh * 0.75f;   /* (the outside's first row: below the drawn ellipse's front) */
    const float off = xs == XS_OCT ? 0.3926991f : 0;
    const int SEG = xs == XS_OCT ? 8 : 24;
    int cap = 0;
    for (int i = 0; i + 1 < np; i++)
        for (int j = 0; j < SEG; j++) {
            MV q[4];
            const int ii[4] = {i, i, i + 1, i + 1}, jj[4] = {j, j + 1, j + 1, j};
            float fnx = 0, fny = 0, fnz = 0;   /* (eight-sided: one light per face) */
            if (faceted) {
                float tm = 6.2831853f * (j + 0.5f) / SEG + off, dr = pr[i + 1].r - pr[i].r, dy = pr[i + 1].y - pr[i].y;
                fnx = dy * cosf(tm); fny = dr; fnz = dy * sinf(tm) * depth;
            }
            for (int c = 0; c < 4; c++) {
                const PP *P = &pr[ii[c]];
                float th = 6.2831853f * (float)jj[c] / SEG + off, cx = ring_x(xs, th), cz = ring_z(xs, th);
                float rad = P->r * rb;
                int ia = ii[c] > 0 ? ii[c] - 1 : ii[c], ib = ii[c] + 1 < np ? ii[c] + 1 : ii[c];
                float nr = pr[ib].y - pr[ia].y, ny = pr[ib].r - pr[ia].r;   /* (the turned line's outward normal; y goes down) */
                if (P->src == SRC_DARK) { nr = -nr; ny = -ny; }
                q[c].u = (axis + rad * cx) / w; q[c].v = P->y; q[c].d = rad * cz * depth / w;
                q[c].shade = P->src == SRC_DARK ? 0.45f + 0.15f * (1 - P->y) : faceted && P->src == SRC_BODY ? light(fnx, fny, fnz) : light(nr * cx, ny, nr * cz * depth);
                if (P->src == SRC_DARK) { q[c].tu = axis / w; q[c].tv = ecy / h; }
                else if (P->src == SRC_RIM) { q[c].tu = (axis + P->r / rtop * erx * 0.9f * cx) / w; q[c].tv = (ecy + P->r / rtop * ery * 0.85f * cz) / h; }
                else if (P->src == SRC_CAP) {
                    float ty = by0 + P->y * (y1 + 0.5f - by0); ty = ty < by0 ? by0 : ty > y1 + 0.5f ? y1 + 0.5f : ty;
                    int ti = (int)ty; if (ti > y1) ti = y1;
                    float hw = (Rr[ti] - L[ti]) * 0.5f, cxp = (L[ti] + Rr[ti] + 1) * 0.5f;
                    q[c].tu = (cxp + (rb > 0 ? rad / rb : 0) * hw * cx * 0.9f) / w; q[c].tv = (ty + (rb > 0 ? rad / rb : 0) * cz * 1.5f) / h;
                }
                else {
                    float ph = th - 1.5707963f; while (ph > 3.1415927f) ph -= 6.2831853f; while (ph < -3.1415927f) ph += 6.2831853f;
                    if (ph > 1.5707963f) ph = 3.1415927f - ph; else if (ph < -1.5707963f) ph = -3.1415927f - ph;
                    float f = 0.5f - ph / 3.1415927f;
                    float ty = by0 + P->y * (y1 + 0.5f - by0);
                    ty = ty < by0 ? by0 : ty > y1 + 0.5f ? y1 + 0.5f : ty;
                    int ti = (int)ty; if (ti > y1) ti = y1;
                    q[c].tu = (L[ti] + 0.5f + f * (Rr[ti] - L[ti])) / w; q[c].tv = ty / h;
                }
            }
            add_tri(m, &cap, q[0], q[1], q[2]); add_tri(m, &cap, q[0], q[2], q[3]);
        }
    /* heights: the profile's 0..1 over the picture's rows from the ellipse's middle (or the top) to the bottom */
    float vt = (y0 + eh * 0.5f) / h, vb = (y1 + 1.0f) / h;
    for (int t = 0; t < m->nt; t++) for (int k = 0; k < 3; k++) m->t[t].v[k].v = vt + m->t[t].v[k].v * (vb - vt);
    m->ax = axis / w; m->vt = vt; m->vb = vb; m->vart = (float)y0 / h;
}
/* the pot: a round belly, a neck, a rolled lip, a hollow dark mouth */
static void make_pot(Mesh *m, const u8 *a, int w, int h, float depth) {
    PP pr[40]; int np = 0;
    pr[np++] = (PP){0.00f, 0.42f, SRC_DARK}; pr[np++] = (PP){0.40f, 0.42f, SRC_DARK}; pr[np++] = (PP){0.40f, 0.06f, SRC_DARK};
    for (int k = 0; k <= 6; k++) { float an = 3.1415927f * (1.0f - k / 6.0f); pr[np++] = (PP){0.52f + 0.11f * cosf(an), 0.07f - 0.07f * sinf(an), k < 4 ? SRC_RIM : SRC_BODY}; }
    pr[np++] = (PP){0.60f, 0.12f, SRC_BODY}; pr[np++] = (PP){0.53f, 0.17f, SRC_BODY}; pr[np++] = (PP){0.55f, 0.23f, SRC_BODY};
    for (int k = 1; k <= 9; k++) { float an = -1.25f + 2.45f * k / 9.0f; pr[np++] = (PP){cosf(an), 0.60f + 0.40f * sinf(an), SRC_BODY}; }
    if (pr[np - 1].r < 0.5f) pr[np - 1].r = 0.5f;
    { float yl = pr[np - 1].y; pr[np] = (PP){0.0f, yl, SRC_CAP}; np++; }
    turn_profile(m, a, w, h, depth, pr, np, XS_ROUND, 0, 0);
}
/* a barrel or the drum: stacked bands (as many as the picture's outline has bulges), a rim and a lid sunk inside it */
static void make_barrel(Mesh *m, const u8 *a, int w, int h, float depth, int xs) {
    int y0 = -1, y1 = -1, nb = 0;
    for (int y = 0; y < h; y++) { int l, r; if (row_span(a, w, y, &l, &r)) { if (y0 < 0) y0 = y; y1 = y; } }
    if (y0 < 0) return;
    {   /* the bulges: rows wider than both neighbours two rows away, apart */
        int last = -99;
        for (int y = y0 + 3; y <= y1 - 2; y++) {
            int l, r, l1, r1, l2, r2; row_span(a, w, y, &l, &r); row_span(a, w, y - 2, &l1, &r1); row_span(a, w, y + 2, &l2, &r2);
            int wd = r - l, w1 = r1 - l1, w2 = r2 - l2;
            if (wd > w1 && wd >= w2 && y - last > 3) { nb++; last = y; }
        }
    }
    nb = nb < 2 ? 2 : nb > 5 ? 5 : nb;
    PP pr[48]; int np = 0;
    pr[np++] = (PP){0.00f, 0.03f, SRC_RIM}; pr[np++] = (PP){0.80f, 0.03f, SRC_RIM}; pr[np++] = (PP){0.80f, 0.00f, SRC_RIM}; pr[np++] = (PP){0.90f, 0.00f, SRC_RIM};
    for (int b = 0; b < nb; b++) {   /* each band: in at its edges, out in its middle */
        float ya = (float)b / nb, ym = (b + 0.5f) / nb, yz = (float)(b + 1) / nb;
        pr[np++] = (PP){0.90f, ya + 0.01f, SRC_BODY}; pr[np++] = (PP){1.00f, ya + (ym - ya) * 0.45f, SRC_BODY};
        pr[np++] = (PP){1.00f, ym + (yz - ym) * 0.55f, SRC_BODY}; pr[np++] = (PP){0.90f, yz - 0.01f, SRC_BODY};
    }
    pr[np++] = (PP){0.86f, 1.0f, SRC_CAP}; pr[np++] = (PP){0.0f, 1.0f, SRC_CAP};
    turn_profile(m, a, w, h, depth, pr, np, xs, xs == XS_OCT, 0);
}
/* the rock: a rounded box, a little wider than deep */
static void make_rock(Mesh *m, const u8 *a, int w, int h, float depth) {
    PP pr[24]; int np = 0;
    pr[np++] = (PP){0.0f, 0.0f, SRC_CAP};
    for (int k = 0; k <= 16; k++) {   /* a rounded square in height: flat sides, rounded corners */
        float t = -1 + 2.0f * k / 16, at = t < 0 ? -t : t, rr = sqrtf(sqrtf(fmaxf(0, 1 - at * at * at * at)));
        pr[np++] = (PP){rr * 0.98f + 0.02f, (t + 1) * 0.5f, k < 3 ? SRC_CAP : SRC_BODY};
    }
    pr[np++] = (PP){0.0f, 1.0f, SRC_CAP};
    turn_profile(m, a, w, h, depth, pr, np, XS_SQUARE, 0, 1);
}
static void make_pillow(Mesh *m, const u8 *a, int w, int h, float depth) {
    /* distance (texels) from each texel to the outline, by a two-pass chamfer; depth like a sphere touching the
     * outline: sqrt(Rmax^2 - (Rmax - dist)^2), Rmax the largest distance */
    float *dist = malloc(sizeof(float) * (size_t)w * h); if (!dist) return;
    for (int i = 0; i < w * h; i++) dist[i] = a[i] ? 1e9f : 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { float *q = &dist[y * w + x]; if (!*q) continue;
        float best = *q;
        if (x == 0 || y == 0) best = fminf(best, 1); else { best = fminf(best, dist[y * w + x - 1] + 1); best = fminf(best, dist[(y - 1) * w + x] + 1); best = fminf(best, dist[(y - 1) * w + x - 1] + 1.414f); }
        if (y > 0 && x + 1 < w) best = fminf(best, dist[(y - 1) * w + x + 1] + 1.414f);
        *q = best; }
    for (int y = h - 1; y >= 0; y--) for (int x = w - 1; x >= 0; x--) { float *q = &dist[y * w + x]; if (!*q) continue;
        float best = *q;
        if (x == w - 1 || y == h - 1) best = fminf(best, 1); else { best = fminf(best, dist[y * w + x + 1] + 1); best = fminf(best, dist[(y + 1) * w + x] + 1); best = fminf(best, dist[(y + 1) * w + x + 1] + 1.414f); }
        if (y + 1 < h && x > 0) best = fminf(best, dist[(y + 1) * w + x - 1] + 1.414f);
        *q = best; }
    float Rmax = 0; for (int i = 0; i < w * h; i++) if (dist[i] > Rmax) Rmax = dist[i];
    if (Rmax <= 0) { free(dist); return; }
    int G = w >= 64 ? 16 : w >= 16 ? 8 : w, GH = h * G / w, cap = 0;   /* (8 cells across, 16 on the biggest: a screenful of bushes stays a few thousand triangles) */
    if (GH < 2) GH = 2;
    float *ht = calloc((size_t)(G + 1) * (GH + 1), sizeof(float)); u8 *in = calloc((size_t)(G + 1) * (GH + 1), 1);
    if (!ht || !in) { free(ht); free(in); free(dist); return; }
    float hmax = 0;
    for (int gy = 0; gy <= GH; gy++) for (int gx = 0; gx <= G; gx++) {
        float tx = (float)gx * w / G, ty = (float)gy * h / GH;   /* (a grid point: the corner of texels) */
        float best = 0; int any = 0;
        for (int dy = -1; dy <= 0; dy++) for (int dx = -1; dx <= 0; dx++) {   /* (the texels round the corner) */
            int xx = (int)tx + dx, yy = (int)ty + dy;
            if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
            if (a[yy * w + xx]) { any = 1; best = fmaxf(best, dist[yy * w + xx] - 0.5f); }
        }
        float rd = Rmax - best; float z = best > 0 ? sqrtf(fmaxf(0, Rmax * Rmax - rd * rd)) : 0;
        ht[gy * (G + 1) + gx] = z / (float)w * depth; in[gy * (G + 1) + gx] = (u8)any;
        if (ht[gy * (G + 1) + gx] > hmax) hmax = ht[gy * (G + 1) + gx];
    }
    if (hmax <= 0) hmax = 1;
    for (int gy = 0; gy < GH; gy++) for (int gx = 0; gx < G; gx++) {
        int i00 = gy * (G + 1) + gx, i10 = i00 + 1, i01 = i00 + G + 1, i11 = i01 + 1;
        if (!(in[i00] || in[i10] || in[i01] || in[i11])) continue;
        for (int side = 0; side < 2; side++) {
            float sg = side ? -1.0f : 1.0f;
            float x0 = (float)gx / G, x1 = (float)(gx + 1) / G, y0 = (float)gy / GH, y1 = (float)(gy + 1) / GH;
            const int id[4] = {i00, i10, i01, i11}; const float xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
            MV p[4];
            for (int k = 0; k < 4; k++) {   /* (the shade runs on smoothly round the edge: no line where front meets back) */
                float f = ht[id[k]] / hmax;
                p[k].u = xs[k]; p[k].v = ys[k]; p[k].d = sg * ht[id[k]]; p[k].tu = xs[k]; p[k].tv = ys[k];
                p[k].shade = side ? 0.86f - 0.14f * f : 0.86f + 0.14f * f;
            }
            add_tri(m, &cap, p[0], p[1], p[3]); add_tri(m, &cap, p[0], p[3], p[2]);
        }
    }
    /* the upright axis: the middle of what is drawn; its rows */
    int l = w, r = -1, t = h, b = -1;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (a[y * w + x]) { if (x < l) l = x; if (x > r) r = x; if (y < t) t = y; if (y > b) b = y; }
    m->ax = (l + r + 1) * 0.5f / (float)w; m->vt = (float)t / (float)h; m->vb = (float)(b + 1) / (float)h;
    free(ht); free(in); free(dist);
}
static void make_cross(Mesh *m) {
    /* three upright planes 60 degrees apart round the middle (U, V here span the quad's own texels: own_tex) */
    int cap = 0;
    for (int k = 0; k < 3; k++) {
        float al = 1.0471976f * k, c = cosf(al), s = sinf(al);
        MV p[4]; const float uu[4] = {0, 1, 1, 0}, vv[4] = {0, 0, 1, 1};
        for (int i = 0; i < 4; i++) { p[i].u = 0.5f + (uu[i] - 0.5f) * c; p[i].v = vv[i]; p[i].d = (uu[i] - 0.5f) * s; p[i].tu = uu[i]; p[i].tv = vv[i]; p[i].shade = k ? 0.9f : 1; }
        add_tri(m, &cap, p[0], p[1], p[2]); add_tri(m, &cap, p[0], p[2], p[3]);
    }
    m->ax = 0.5f; m->vt = 0; m->vb = 1;
}
/* how far a solid reaches back at its top and forward at its bottom (for its height: see solids_order) */
static void reach(Mesh *m) {
    float hm = m->vb - m->vt; m->dtop = m->dbot = 0;
    if (hm <= 0) return;
    for (int t = 0; t < m->nt; t++) for (int k = 0; k < 3; k++) {
        const MV *v = &m->t[t].v[k]; float hh = (m->vb - v->v) / hm;
        if (hh >= 0.85f && -v->d > m->dtop) m->dtop = -v->d;
        if (hh <= 0.15f && v->d > m->dbot) m->dbot = v->d;
    }
}
static void prepare(void) {
    if (g_ready) return;
    g_ready = -1;
    if (!g_game_ph) return;   /* (Spirit Tracks: its own list, from its own survey) */
    int any = 0;
    for (int i = 0; i < NDEF; i++) {
        const Def *df = &k_ph_defs[i]; Mesh *m = &g_mesh[i];
        u8 *a = NULL; int w = 0, h = 0;
        int got = df->file ? load_tex(df->file, df->tex, &a, &w, &h, &m->key) : (w = h = 32, m->key = df->key, load_maptex(df->key, w, h, &a));
        if (!got) { fprintf(stderr, "[solids] %s %s: not found\n", df->file ? df->file : "Map/maptex.narc", df->tex); continue; }
        m->w = w; m->h = h;
        m->vart = -1;
        if (df->kind == K_POT) make_pot(m, a, w, h, df->depth);
        else if (df->kind == K_BARREL) make_barrel(m, a, w, h, df->depth, XS_OCT);
        else if (df->kind == K_DRUM) make_barrel(m, a, w, h, df->depth, XS_ROUND);
        else if (df->kind == K_ROCK) make_rock(m, a, w, h, df->depth);
        else if (df->kind == K_PILLOW) make_pillow(m, a, w, h, df->depth);
        else { make_cross(m); m->own_tex = 1; }
        if (m->vart < 0) m->vart = m->vt;
        reach(m);
        free(a);
        if (m->nt) any = 1;
        if (getenv("PH_SOLIDLOG")) fprintf(stderr, "[solids] %s: %dx%d, %d triangles, key %016llx\n", df->tex, w, h, m->nt, (unsigned long long)m->key);
    }
    g_ready = any ? 1 : -1;
}

/* ---- each frame (gl3d.c, before the replay camera): the list with the solids in place of the quads */
enum { POOL = 16000, OMAX = 8192 };
static Poly *g_pool;            /* (on the heap: a big array here would move the states' memory, layout_pins) */
static const Poly **g_out;
static struct { u32 tex, pltt; u64 frame; int def; } g_memo[256];
int solids_found, solids_cands, solids_calls;   /* (harness: quads replaced in the last picture, billboard-shaped quads seen, calls) */
u64 solids_lasthash;
int solids_ready(void) { return g_ready; }
static struct { u32 tex, pltt; u64 h; } g_dbg[32]; static int g_ndbg;
static struct { int def; float x, y; int s0, s1, t0, t1; float qw, kv, sx; } g_hit[16]; static int g_nhit;
static double g_up[3];
int solids_debug(char *out, int n) {   /* (harness: the models' hashes and this picture's candidate quads) */
    int u = snprintf(out, (size_t)n, "up %.3f %.3f %.3f ", g_up[0], g_up[1], g_up[2]);
    for (int i = 0; i < NDEF && u < n - 64; i++) u += snprintf(out + u, (size_t)(n - u), "%s:%016llx ", k_ph_defs[i].tex, (unsigned long long)g_mesh[i].key);
    for (int i = 0; i < g_ndbg && u < n - 64; i++) u += snprintf(out + u, (size_t)(n - u), "| tex %08x pl %x h %016llx ", g_dbg[i].tex, g_dbg[i].pltt, (unsigned long long)g_dbg[i].h);
    for (int i = 0; i < g_nhit && u < n - 64; i++) u += snprintf(out + u, (size_t)(n - u), "| HIT %s at %.0f,%.0f s %d-%d t %d-%d qw %.1f kv %.1f sx %.3f ", k_ph_defs[g_hit[i].def].tex, g_hit[i].x, g_hit[i].y, g_hit[i].s0, g_hit[i].s1, g_hit[i].t0, g_hit[i].t1, g_hit[i].qw, g_hit[i].kv, g_hit[i].sx);
    return u;
}
/* the key of a quad's texture, from video memory (the pages as this frame's render sees them) */
void vram_tex_pages(int pal, u8 **tab, int n);
static u8 *g_pg[32];
static u64 fnv_v(u64 h, u32 off, u32 n) { for (u32 i = 0; i < n; i++, off++) { off &= 0x7FFFF; h ^= g_pg[off >> 14][off & 0x3FFF]; h *= 0x100000001B3ull; } return h; }
static u64 vram_key(const Poly *p) {
    u32 tp = p->tex, base = (tp & 0xFFFF) << 3;
    int fmt = (tp >> 26) & 7, w = 8 << ((tp >> 20) & 7), h = 8 << ((tp >> 23) & 7);
    u64 k = fnv_v(key_seed(fmt, w, h), base, (u32)(w * h * k_bits[fmt] / 8));
    if (fmt == 5) k = fnv_v(k, 0x20000 + ((base & 0x1FFFF) >> 1) + ((base >= 0x40000) ? 0x10000 : 0), (u32)(w / 4) * (u32)(h / 4) * 2);
    return k;
}
static int find_def(const Poly *p, const GlFrame *f) {
    u32 k = ((p->tex * 2654435761u) ^ (p->pltt * 40503u)) & 255;
    if (g_memo[k].frame == g_frames && g_memo[k].tex == p->tex && g_memo[k].pltt == p->pltt) return g_memo[k].def;
    u64 h = vram_key(p); int def = -1;
    (void)f;
    for (int i = 0; i < NDEF && def < 0; i++) if (g_mesh[i].nt && g_mesh[i].key == h) def = i;
    g_memo[k].tex = p->tex; g_memo[k].pltt = p->pltt; g_memo[k].frame = g_frames; g_memo[k].def = def;
    return def;
}
static double sqrt2d(double x) { return x > 0 ? sqrtf((float)x) : 0; }
static s32 rnd(double x) { return x >= 0 ? (s32)(x + 0.5) : -(s32)(-x + 0.5); }   /* (no lround: a new import would move the pins) */
static int lerp_i(double a, double b, double t) { return (int)rnd(a + (b - a) * t); }
const Poly *const *solids_order(const Poly *const *order, int *n, const GlFrame *f) {
    solids_found = 0; solids_cands = 0; solids_calls++; g_ndbg = 0; g_nhit = 0;
    { static int e = -1; if (e < 0) { const char *s = getenv("PH_SOLIDS"); e = s ? atoi(s) : 0; if (s) g_solid_objects = e; } }
    if (!g_solid_objects || *n <= 0 || *n > OMAX) return order;
    prepare();
    if (g_ready != 1) return order;
    vram_tex_pages(0, g_pg, 32);
    if (!g_pool) { g_pool = malloc(sizeof(Poly) * POOL); g_out = malloc(sizeof(Poly *) * (OMAX + POOL)); if (!g_pool || !g_out) { free(g_pool); free(g_out); g_pool = NULL; g_out = NULL; g_ready = -1; return order; } }
    int assist_ph_lens(double *sx, double *sy), assist_ph_up(double *u);
    double sx, sy, up[3];
    if (!assist_ph_lens(&sx, &sy) || sx <= 0) return order;
    int have_up = assist_ph_up(up);
    int clips_cam_on(void); int cam_on = clips_cam_on();
    g_up[0] = have_up ? up[0] : 9; g_up[1] = up[1]; g_up[2] = up[2];
    /* this frame's z against w (clip z = slope w + c), from every polygon's corners */
    double A = 0, B = 0, C = 0, D = 0, E = 0;
    for (int i = 0; i < *n && E < 6000; i++) { const Poly *p = order[i]; for (int k = 0; k < p->nin; k++) { double w = p->in[k].w, z = p->in[k].z; if (w <= 0) continue; A += w; B += w * w; C += z; D += w * z; E++; } }
    double slope = (E >= 8 && E * B - A * A > 1e-9) ? (E * D - A * C) / (E * B - A * A) : 0;
    int no = 0, used = 0;
    for (int i = 0; i < *n; i++) {
        const Poly *p = order[i];
        int def = -1;
        if (p->nin == 4 && ((p->tex >> 26) & 7)) {
            s32 w0 = p->in[0].w, tol = 2 + abs(w0) / 256;
            if (w0 > 0 && abs(p->in[1].w - w0) <= tol && abs(p->in[2].w - w0) <= tol && abs(p->in[3].w - w0) <= tol) { def = find_def(p, f); solids_cands++; if (g_ndbg < 32) { solids_lasthash = vram_key(p); g_dbg[g_ndbg].tex = p->tex; g_dbg[g_ndbg].pltt = p->pltt; g_dbg[g_ndbg].h = solids_lasthash; g_ndbg++; } }
        }
        const Mesh *m = def >= 0 ? &g_mesh[def] : NULL;
        if (!m || used + m->nt > POOL) { g_out[no++] = p; continue; }
        /* the quad's corners by their texel coordinates: (a, b) 0 / 1 across the texture region it shows */
        s32 smin = p->in[0].s, smax = smin, tmin = p->in[0].t, tmax = tmin;
        for (int k = 1; k < 4; k++) { if (p->in[k].s < smin) smin = p->in[k].s; if (p->in[k].s > smax) smax = p->in[k].s; if (p->in[k].t < tmin) tmin = p->in[k].t; if (p->in[k].t > tmax) tmax = p->in[k].t; }
        if (smax == smin || tmax == tmin) { g_out[no++] = p; continue; }
        int ci[4] = {-1, -1, -1, -1};   /* (a, b) = (0,0) (1,0) (0,1) (1,1) */
        for (int k = 0; k < 4; k++) { int ka = p->in[k].s == smax, kb = p->in[k].t == tmax; ci[ka + 2 * kb] = k; }
        if (ci[0] < 0 || ci[1] < 0 || ci[2] < 0 || ci[3] < 0) { g_out[no++] = p; continue; }
        const Vtx *c00 = &p->in[ci[0]], *c10 = &p->in[ci[1]], *c01 = &p->in[ci[2]], *c11 = &p->in[ci[3]];
        double tw = m->w * 16.0, th = m->h * 16.0;
        /* view units per U: the quad's width in view space over the part of U it spans */
        double qdx = (double)c10->x - c00->x, qdy = (double)c10->y - c00->y, qw_clip = sqrtf((float)(qdx * qdx + qdy * qdy)), qw_view = qw_clip / sx;
        double kview = qw_view / ((smax - smin) / tw);
        /* Every solid stands upright in the world. (A billboard faces the camera, so the picture's own up leans back
         * with the camera's pitch.) Its frame in view space: R right, U3 the world's up (assist_ph_up), T3 level and
         * toward the camera. Its height is chosen so that from the game's camera it spans the picture (H cos plus
         * how far it reaches back at the top and forward at the bottom), and its bottom sits on the picture's
         * bottom. Without the up (or looking almost straight down) it stands on the picture's own up. */
        double U3[3] = {0, 1, 0}, T3[3] = {0, 0, 1}, R3[3] = {1, 0, 0};
        if (have_up && up[1] > 0.3) {
            for (int j = 0; j < 3; j++) U3[j] = up[j];
            T3[0] = -U3[2] * U3[0]; T3[1] = -U3[2] * U3[1]; T3[2] = 1 - U3[2] * U3[2];
            double tn = sqrt2d(T3[0] * T3[0] + T3[1] * T3[1] + T3[2] * T3[2]);
            if (tn < 1e-3) { U3[0] = 0; U3[1] = 1; U3[2] = 0; T3[0] = 0; T3[1] = 0; T3[2] = 1; }
            else for (int j = 0; j < 3; j++) T3[j] /= tn;
            R3[0] = U3[1] * T3[2] - U3[2] * T3[1]; R3[1] = U3[2] * T3[0] - U3[0] * T3[2]; R3[2] = U3[0] * T3[1] - U3[1] * T3[0];
            if (R3[0] < 0) for (int j = 0; j < 3; j++) R3[j] = -R3[j];
        }
        /* the picture's plane in view space: corner 00, edges to 10 (across) and 01 (down) */
        double pw = (c00->w + c10->w + c01->w + c11->w) * 0.25;
        double o2[3] = {c00->x / sx, c00->y / sy, -pw};
        double e1[2] = {(c10->x - c00->x) / sx, (c10->y - c00->y) / sy}, e2[2] = {(c01->x - c00->x) / sx, (c01->y - c00->y) / sy};
        double e2n = sqrt2d(e2[0] * e2[0] + e2[1] * e2[1]);
        if (e2n < 1e-6) { g_out[no++] = p; continue; }
        /* U, V of the mesh -> the quad's own 0..1 (a, b); view units per U and per V */
        double kU = m->own_tex ? qw_view : kview, kV = m->own_tex ? e2n : e2n / ((tmax - tmin) / th);
        double a_ax = m->own_tex ? m->ax : (m->ax * tw - smin) / (smax - smin), b_vb = m->own_tex ? m->vb : (m->vb * th - tmin) / (tmax - tmin);
        double hm = m->vb - m->vt, ty = T3[1] < 0 ? -T3[1] : T3[1];
        double S = (m->vb - m->vart) * kV, Hs = hm > 0 ? (S - (m->dtop + m->dbot) * kU * ty) / (hm * U3[1]) : 0;   /* view units per V of height */
        if (Hs < 0.3 * kV) Hs = 0.3 * kV;
        double raise = m->dbot * kU * ty;   /* (the bottom's front edge on the picture's bottom) */
        double Bv[3] = {o2[0] + e1[0] * a_ax + e2[0] * b_vb - e2[0] / e2n * raise, o2[1] + e1[1] * a_ax + e2[1] * b_vb - e2[1] / e2n * raise, -pw};
        double cz = (c00->z + c10->z + c01->z + c11->z) * 0.25 - slope * pw;
        double cr = (c00->r + c10->r + c01->r + c11->r) * 0.25, cg = (c00->g + c10->g + c01->g + c11->g) * 0.25, cb = (c00->b + c10->b + c01->b + c11->b) * 0.25;
        int base_used = used, ok = 1;
        for (int t = 0; t < m->nt && ok; t++) {
            Poly *q = &g_pool[used];
            *q = *p; q->attr |= 0xC0;   /* (both faces drawn) */
            Vtx v3[3];
            for (int k = 0; k < 3; k++) {
                const MV *mv = &m->t[t].v[k];
                Vtx *o = &v3[k];
                double xl = (mv->u - m->ax) * kU, hl = (m->vb - mv->v) * Hs, dl = mv->d * kU, P[3];
                for (int j = 0; j < 3; j++) P[j] = Bv[j] + xl * R3[j] + hl * U3[j] + dl * T3[j];
                double ww = -P[2]; if (ww < 1) ww = 1;
                o->x = rnd(P[0] * sx); o->y = rnd(P[1] * sy); o->w = rnd(ww); o->z = rnd(cz + slope * ww);
                o->r = lerp_i(0, cr, mv->shade); o->g = lerp_i(0, cg, mv->shade); o->b = lerp_i(0, cb, mv->shade);
                double ts = m->own_tex ? smin + mv->tu * (smax - smin) : mv->tu * tw, tt = m->own_tex ? tmin + mv->tv * (tmax - tmin) : mv->tv * th;
                o->s = rnd(ts); o->t = rnd(tt);
                o->sx = o->sy = o->sz = 0;
            }
            q->nin = 3; memcpy(q->in, v3, sizeof v3);
            q->key = p->key ^ (0x9E3779B97F4A7C15ull * (u64)(t + 1));
            /* (a piece out of the game camera's view is kept for the replay camera, which projects it again) */
            if (gpu3d_project(q, v3, 3) || cam_on) { g_out[no++] = q; used++; }
        }
        if (used == base_used) { g_out[no++] = p; continue; }   /* (nothing of it in view: the quad as it was) */
        solids_found++;
        if (g_nhit < 16) { float ax = 0, ay = 0; for (int k = 0; k < p->nv; k++) { ax += p->v[k].sx; ay += p->v[k].sy; } g_hit[g_nhit].def = def; g_hit[g_nhit].x = p->nv ? ax / p->nv : -1; g_hit[g_nhit].y = p->nv ? ay / p->nv : -1; g_hit[g_nhit].s0 = smin; g_hit[g_nhit].s1 = smax; g_hit[g_nhit].t0 = tmin; g_hit[g_nhit].t1 = tmax; g_hit[g_nhit].qw = (float)qw_view; g_hit[g_nhit].kv = (float)kview; g_hit[g_nhit].sx = (float)sx; g_nhit++; }
    }
    *n = no;
    return g_out;
}
