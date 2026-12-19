/* Item icons drawn from the game's own 3D models (Settings > Display > Item icons; an enhancement, off by default).
 *
 * The DS shows the items on the Items bar, the item button and the menus as small pixel-art pictures. The remaster
 * videos show the items themselves instead: smooth, shaded, outlined. The game carries a 3D model of every item it
 * hands to Link (the item-get models, Player/get/gd_*.nsbmd with their textures in gd_*.nsbtx), so the port draws
 * each one from the player's own ROM, posed like the DS's picture of it, into a picture of the size the screen
 * needs, and keeps it. No picture ships with the port.
 *
 * What is read (the NitroSDK's G3D resources): the model block (MDL0) with its dictionaries, the node list and the
 * structure bytecode (SBC: node matrices, materials, shapes), the materials (colours, texture parameters, which
 * texture and palette by name), the shapes (display lists: the 3D engine's own commands, packed four to a word) and
 * the texture block (TEX0: the seven texture formats and their palettes). Drawn here on the processor: triangles
 * with a depth buffer at 3x the size, lit by one light with the material's colours, textured, a dark outline round
 * the silhouette, then shrunk (each pixel the mean of 3 x 3). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#undef R   /* (arm.h's register shorthand) */
#include "romfs.h"
#include "perf.h"
#include "itemicons.h"

typedef struct { const u8 *d; u32 n; } Buf;
static u16 g16(Buf b, u32 o) { return o + 2 <= b.n ? (u16)(b.d[o] | b.d[o + 1] << 8) : 0; }
static s16 gs16(Buf b, u32 o) { return (s16)g16(b, o); }
static u32 g32(Buf b, u32 o) { return o + 4 <= b.n ? (u32)b.d[o] | (u32)b.d[o + 1] << 8 | (u32)b.d[o + 2] << 16 | (u32)b.d[o + 3] << 24 : 0; }
static u8 g8(Buf b, u32 o) { return o < b.n ? b.d[o] : 0; }
static float fx(s32 v) { return (float)v / 4096.0f; }

/* a G3D dictionary at o: n entries, each (name, data offset) */
typedef struct { char name[17]; u32 data; } DEnt;
static int dict(Buf b, u32 o, DEnt *out, int max) {
    int n = g8(b, o + 1);
    u32 e = o + g16(b, o + 6);
    u16 unit = g16(b, e), names = g16(b, e + 2);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        out[i].data = e + 4 + (u32)i * unit;
        u32 no = e + names + 16u * (u32)i;
        for (int k = 0; k < 16; k++) out[i].name[k] = (char)g8(b, no + (u32)k);
        out[i].name[16] = 0;
    }
    return n;
}
static u32 block(Buf b, const char *magic) {
    int n = g16(b, 14);
    for (int i = 0; i < n && i < 8; i++) {
        u32 o = g32(b, 16 + 4u * (u32)i);
        if (o + 4 <= b.n && !memcmp(b.d + o, magic, 4)) return o;
    }
    return 0;
}

/* ------------------------------------------------------------ textures */
typedef struct { Buf b; u32 texdata, tex4, tex4idx, pltdata; DEnt tex[64], plt[64]; int ntex, nplt; } TexSet;
static int texset(TexSet *t, Buf b) {
    u32 o = block(b, "TEX0");
    if (!o) return 0;
    t->b = b;
    t->texdata = o + g32(b, o + 0x14); t->tex4 = o + g32(b, o + 0x24); t->tex4idx = o + g32(b, o + 0x28); t->pltdata = o + g32(b, o + 0x38);
    t->ntex = dict(b, o + g16(b, o + 0x0E), t->tex, 64);
    t->nplt = dict(b, o + g16(b, o + 0x34), t->plt, 64);
    return 1;
}
typedef struct { int w, h, rep; float *px; } Img;   /* RGBA 0..1 */
static void c555(u16 v, float *c) { c[0] = (v & 31) / 31.0f; c[1] = ((v >> 5) & 31) / 31.0f; c[2] = ((v >> 10) & 31) / 31.0f; }
static int tex_decode(const TexSet *t, const char *tname, const char *pname, Img *out) {
    Buf b = t->b;
    int ti = -1, pi = -1;
    for (int i = 0; i < t->ntex; i++) if (!strcmp(t->tex[i].name, tname)) ti = i;
    if (ti < 0) return 0;
    for (int i = 0; pname && i < t->nplt; i++) if (!strcmp(t->plt[i].name, pname)) pi = i;
    u32 p = g32(b, t->tex[ti].data);
    int fmt = (p >> 26) & 7, w = 8 << ((p >> 20) & 7), h = 8 << ((p >> 23) & 7), c0 = (p >> 29) & 1;
    u32 off = (p & 0xFFFF) << 3;
    u32 pal = t->pltdata + (pi >= 0 ? (u32)g16(b, t->plt[pi].data) << 3 : 0);
    float *px = calloc((size_t)w * h * 4, sizeof(float));
    if (!px) return 0;
    out->w = w; out->h = h; out->px = px;
    if (fmt == 5) {   /* 4x4 blocks: 2 bits a texel, a palette word per block */
        u32 base = t->tex4 + off, ib = t->tex4idx + off / 2;
        for (int by = 0; by < h / 4; by++)
            for (int bx = 0; bx < w / 4; bx++) {
                int blk = by * (w / 4) + bx;
                u32 bits = g32(b, base + (u32)blk * 4); u16 pw = g16(b, ib + (u32)blk * 2);
                u32 pa = pal + ((u32)(pw & 0x3FFF) << 2); int mode = pw >> 14;
                float c[4][4] = {{0}};
                c555(g16(b, pa), c[0]); c[0][3] = 1; c555(g16(b, pa + 2), c[1]); c[1][3] = 1;
                if (mode == 0) { c555(g16(b, pa + 4), c[2]); c[2][3] = 1; }
                else if (mode == 1) { for (int k = 0; k < 3; k++) c[2][k] = (c[0][k] + c[1][k]) / 2; c[2][3] = 1; }
                else if (mode == 2) { c555(g16(b, pa + 4), c[2]); c[2][3] = 1; c555(g16(b, pa + 6), c[3]); c[3][3] = 1; }
                else { for (int k = 0; k < 3; k++) { c[2][k] = (c[0][k] * 5 + c[1][k] * 3) / 8; c[3][k] = (c[0][k] * 3 + c[1][k] * 5) / 8; } c[2][3] = c[3][3] = 1; }
                for (int yy = 0; yy < 4; yy++)
                    for (int xx = 0; xx < 4; xx++) {
                        int k = (bits >> (2 * (yy * 4 + xx))) & 3;
                        memcpy(&px[((by * 4 + yy) * w + bx * 4 + xx) * 4], c[k], 16);
                    }
            }
        return 1;
    }
    u32 base = t->texdata + off;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int i = y * w + x; float *q = &px[i * 4];
            switch (fmt) {
            case 1: { u8 v = g8(b, base + (u32)i); c555(g16(b, pal + 2u * (v & 31)), q); int a = v >> 5; q[3] = (a * 4 + a / 2) / 31.0f; break; }
            case 2: { int k = (g8(b, base + (u32)i / 4) >> (2 * (i % 4))) & 3; c555(g16(b, pal + 2u * (u32)k), q); q[3] = c0 && !k ? 0 : 1; break; }
            case 3: { int k = (g8(b, base + (u32)i / 2) >> (4 * (i % 2))) & 15; c555(g16(b, pal + 2u * (u32)k), q); q[3] = c0 && !k ? 0 : 1; break; }
            case 4: { int k = g8(b, base + (u32)i); c555(g16(b, pal + 2u * (u32)k), q); q[3] = c0 && !k ? 0 : 1; break; }
            case 6: { u8 v = g8(b, base + (u32)i); c555(g16(b, pal + 2u * (v & 7)), q); q[3] = (v >> 3) / 31.0f; break; }
            case 7: { u16 v = g16(b, base + 2u * (u32)i); c555(v, q); q[3] = v & 0x8000 ? 1 : 0; break; }
            default: q[0] = q[1] = q[2] = q[3] = 1; break;
            }
        }
    return 1;
}

/* ------------------------------------------------------------ the model */
typedef float M4[16];   /* row-vector convention: p' = p M (row 3 the translation), as the DS's matrices */
static void mident(M4 m) { memset(m, 0, sizeof(M4)); m[0] = m[5] = m[10] = m[15] = 1; }
static void mmul(M4 r, const M4 a, const M4 b) { M4 t; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float s = 0; for (int k = 0; k < 4; k++) s += a[i * 4 + k] * b[k * 4 + j]; t[i * 4 + j] = s; } memcpy(r, t, sizeof(M4)); }
typedef struct { float p[3], n[3], uv[2], c[3]; } V;
typedef struct { V v[3]; int mat; } Tri;
typedef struct {
    Buf b; u32 sbc, shpblk; float posscale;
    int nnode; M4 node[32];
    int nmat; struct { u32 diffamb, specemi, polyattr, teximg; char tex[17], plt[17]; } mat[16];
    int nshp; struct { u32 dl, n; } shp[32];
    Tri *tri; int ntri, cap;
} Model;

static void node_mtx(Buf b, u32 o, M4 m) {
    u16 flag = g16(b, o); float m00 = fx(gs16(b, o + 2)); u32 p = o + 4;
    float T[3] = {0, 0, 0}, R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, S[3] = {1, 1, 1};
    if (!(flag & 1)) { for (int k = 0; k < 3; k++) T[k] = fx((s32)g32(b, p + 4u * (u32)k)); p += 12; }
    if (!(flag & 2)) {
        if (flag & 8) {   /* a pivot: one element +-1, the other four from two values */
            float a = fx(gs16(b, p)), bb = fx(gs16(b, p + 2)); p += 4;
            int piv = (flag >> 4) & 15, r = piv / 3, c = piv % 3;
            /* (the signs: bit 8 the pivot's, bit 9 the third value's (+-b), bit 10 the fourth's (+-a); b itself never.
             * They were read a bit too high, which made the Ruto Crown's 25-degree tilt a shear: a flattened crown,
             * playtest 2026-12-19. Checked: the crown's node, rows (0.906 -0.423) (0.423 0.906), a rotation) */
            float n1 = flag & 0x100 ? -1.0f : 1.0f, nc = flag & 0x200 ? -1.0f : 1.0f, nd = flag & 0x400 ? -1.0f : 1.0f;
            memset(R, 0, sizeof R); R[r * 3 + c] = n1;
            int rows[2], cols[2], ri = 0, ci = 0;
            for (int i = 0; i < 3; i++) { if (i != r) rows[ri++] = i; if (i != c) cols[ci++] = i; }
            R[rows[0] * 3 + cols[0]] = a; R[rows[0] * 3 + cols[1]] = bb; R[rows[1] * 3 + cols[0]] = bb * nc; R[rows[1] * 3 + cols[1]] = a * nd;
        } else {
            R[0] = m00; for (int k = 0; k < 8; k++) R[1 + k] = fx(gs16(b, p + 2u * (u32)k)); p += 16;
        }
    }
    if (!(flag & 4)) { for (int k = 0; k < 3; k++) S[k] = fx((s32)g32(b, p + 4u * (u32)k)); }
    if (getenv("PH_NODELOG")) fprintf(stderr, "[node] flag %04x T %.3f %.3f %.3f R %.3f %.3f %.3f / %.3f %.3f %.3f / %.3f %.3f %.3f S %.3f %.3f %.3f\n", flag,
        T[0], T[1], T[2], R[0], R[1], R[2], R[3], R[4], R[5], R[6], R[7], R[8], S[0], S[1], S[2]);
    mident(m);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) m[i * 4 + j] = R[i * 3 + j] * S[i];
    m[12] = T[0]; m[13] = T[1]; m[14] = T[2];
}
static int model_load(Model *M, Buf b) {
    memset(M, 0, sizeof *M); M->b = b;
    u32 mdl = block(b, "MDL0"); if (!mdl) return 0;
    DEnt e[4]; if (dict(b, mdl + 8, e, 4) < 1) return 0;
    u32 m = mdl + g32(b, e[0].data);
    M->sbc = m + g32(b, m + 4); u32 mat = m + g32(b, m + 8); M->shpblk = m + g32(b, m + 12);
    u32 info = m + 0x14;
    M->posscale = fx((s32)g32(b, info + 8));
    DEnt ne[32]; M->nnode = dict(b, info + 0x2C, ne, 32);
    for (int i = 0; i < M->nnode; i++) node_mtx(b, info + 0x2C + g32(b, ne[i].data), M->node[i]);
    DEnt me[16]; M->nmat = dict(b, mat + 4, me, 16);
    for (int i = 0; i < M->nmat; i++) {
        u32 mo = mat + g32(b, me[i].data);
        M->mat[i].diffamb = g32(b, mo + 4); M->mat[i].specemi = g32(b, mo + 8); M->mat[i].polyattr = g32(b, mo + 12); M->mat[i].teximg = g32(b, mo + 20);
        if (getenv("PH_ICONLOG")) fprintf(stderr, "[icon] mat %d %s diffamb %08x specemi %08x polyattr %08x\n", i, me[i].name, M->mat[i].diffamb, M->mat[i].specemi, M->mat[i].polyattr);
    }
    DEnt te[16]; int nt = dict(b, mat + g16(b, mat), te, 16);
    for (int i = 0; i < nt; i++) { u32 lo = mat + g16(b, te[i].data); int n = g8(b, te[i].data + 2); for (int k = 0; k < n; k++) { int mi = g8(b, lo + (u32)k); if (mi < M->nmat) memcpy(M->mat[mi].tex, te[i].name, 17); } }
    DEnt pe[16]; int np = dict(b, mat + g16(b, mat + 2), pe, 16);
    for (int i = 0; i < np; i++) { u32 lo = mat + g16(b, pe[i].data); int n = g8(b, pe[i].data + 2); for (int k = 0; k < n; k++) { int mi = g8(b, lo + (u32)k); if (mi < M->nmat) memcpy(M->mat[mi].plt, pe[i].name, 17); } }
    DEnt se[32]; M->nshp = dict(b, M->shpblk, se, 32);
    for (int i = 0; i < M->nshp; i++) { u32 so = M->shpblk + g32(b, se[i].data); M->shp[i].dl = so + g32(b, so + 8); M->shp[i].n = g32(b, so + 12); }
    return 1;
}
static void add_tri(Model *M, const V *a, const V *b, const V *c, int mat) {
    if (M->ntri == M->cap) { int nc = M->cap ? M->cap * 2 : 256; Tri *t = realloc(M->tri, (size_t)nc * sizeof(Tri)); if (!t) return; M->tri = t; M->cap = nc; }
    Tri *t = &M->tri[M->ntri++]; t->v[0] = *a; t->v[1] = *b; t->v[2] = *c; t->mat = mat;
}
static float s10n(u32 x) { x &= 0x3FF; return (float)(x & 0x200 ? (int)x - 1024 : (int)x) / 512.0f; }
static float s16f(u32 x) { return fx((s16)(x & 0xFFFF)); }
static void run_dl(Model *M, int si, const M4 cur, M4 *stack, int mat) {
    Buf b = M->b; u32 p = M->shp[si].dl, end = p + M->shp[si].n;
    static const signed char nargs[256] = {
        [0x10] = 1, [0x11] = 0, [0x12] = 1, [0x13] = 1, [0x14] = 1, [0x15] = 0, [0x16] = 16, [0x17] = 12, [0x18] = 16, [0x19] = 12, [0x1a] = 9,
        [0x1b] = 3, [0x1c] = 3, [0x20] = 1, [0x21] = 1, [0x22] = 1, [0x23] = 2, [0x24] = 1, [0x25] = 1, [0x26] = 1, [0x27] = 1, [0x28] = 1,
        [0x29] = 1, [0x2a] = 1, [0x2b] = 1, [0x30] = 1, [0x31] = 1, [0x32] = 1, [0x33] = 1, [0x34] = 32, [0x40] = 1, [0x41] = 0, [0x50] = 1,
        [0x60] = 1, [0x70] = 3, [0x71] = 2, [0x72] = 1};
    M4 mtx; memcpy(mtx, cur, sizeof(M4));
    float col[3] = {1, 1, 1}, nrm[3] = {0, 0, 1}, uv[2] = {0, 0}, last[3] = {0, 0, 0};
    int prim = 0, ns = 0; V strip[4]; int count = 0;
    while (p + 4 <= end) {
        u8 cmd[4] = {g8(b, p), g8(b, p + 1), g8(b, p + 2), g8(b, p + 3)}; p += 4;
        for (int k = 0; k < 4; k++) {
            int c = cmd[k], na = nargs[c];
            u32 a[32]; for (int i = 0; i < na && i < 32; i++) a[i] = g32(b, p + 4u * (u32)i);
            p += 4u * (u32)(na > 0 ? na : 0);
            int vert = 0;
            switch (c) {
            case 0x14: memcpy(mtx, stack[a[0] & 31], sizeof(M4)); break;
            case 0x1b: { M4 s; mident(s); s[0] = fx((s32)a[0]); s[5] = fx((s32)a[1]); s[10] = fx((s32)a[2]); mmul(mtx, s, mtx); break; }
            case 0x20: c555((u16)a[0], col); break;
            case 0x21: nrm[0] = s10n(a[0]); nrm[1] = s10n(a[0] >> 10); nrm[2] = s10n(a[0] >> 20); break;
            case 0x22: uv[0] = (float)(s16)(a[0] & 0xFFFF) / 16.0f; uv[1] = (float)(s16)(a[0] >> 16) / 16.0f; break;
            case 0x23: last[0] = s16f(a[0]); last[1] = s16f(a[0] >> 16); last[2] = s16f(a[1]); vert = 1; break;
            case 0x24: for (int i = 0; i < 3; i++) { u32 x = (a[0] >> (10 * i)) & 0x3FF; last[i] = (float)(x & 0x200 ? (int)x - 1024 : (int)x) / 64.0f; } vert = 1; break;
            case 0x25: last[0] = s16f(a[0]); last[1] = s16f(a[0] >> 16); vert = 1; break;
            case 0x26: last[0] = s16f(a[0]); last[2] = s16f(a[0] >> 16); vert = 1; break;
            case 0x27: last[1] = s16f(a[0]); last[2] = s16f(a[0] >> 16); vert = 1; break;
            case 0x28: for (int i = 0; i < 3; i++) { u32 x = (a[0] >> (10 * i)) & 0x3FF; last[i] += (float)(x & 0x200 ? (int)x - 1024 : (int)x) / 4096.0f; } vert = 1; break;
            case 0x40: prim = a[0] & 3; ns = 0; count = 0; break;
            case 0x41: ns = 0; count = 0; break;
            default: break;
            }
            if (!vert) continue;
            V v;
            float ps = M->posscale, q[3] = {last[0] * ps, last[1] * ps, last[2] * ps};
            for (int j = 0; j < 3; j++) v.p[j] = q[0] * mtx[0 * 4 + j] + q[1] * mtx[1 * 4 + j] + q[2] * mtx[2 * 4 + j] + mtx[12 + j];
            for (int j = 0; j < 3; j++) v.n[j] = nrm[0] * mtx[0 * 4 + j] + nrm[1] * mtx[1 * 4 + j] + nrm[2] * mtx[2 * 4 + j];
            v.uv[0] = uv[0]; v.uv[1] = uv[1]; memcpy(v.c, col, sizeof col);
            if (prim == 0) { strip[ns++] = v; if (ns == 3) { add_tri(M, &strip[0], &strip[1], &strip[2], mat); ns = 0; } }
            else if (prim == 1) { strip[ns++] = v; if (ns == 4) { add_tri(M, &strip[0], &strip[1], &strip[2], mat); add_tri(M, &strip[0], &strip[2], &strip[3], mat); ns = 0; } }
            else if (prim == 2) {
                if (ns < 3) strip[ns++] = v; else { strip[0] = strip[1]; strip[1] = strip[2]; strip[2] = v; }
                if (ns == 3) { if (count & 1) add_tri(M, &strip[1], &strip[0], &strip[2], mat); else add_tri(M, &strip[0], &strip[1], &strip[2], mat); count++; }
            } else {
                strip[ns++] = v;
                if (ns == 4) { add_tri(M, &strip[0], &strip[1], &strip[3], mat); add_tri(M, &strip[0], &strip[3], &strip[2], mat); strip[0] = strip[2]; strip[1] = strip[3]; ns = 2; }
            }
        }
    }
}
static void model_tris(Model *M) {
    Buf b = M->b; u32 pc = M->sbc;
    M4 stack[32], nodem[32], cur; int curmat = 0;   /* (per call: pictures are also drawn on the turning pictures' thread) */
    for (int i = 0; i < 32; i++) { mident(stack[i]); mident(nodem[i]); }
    mident(cur);
    for (int guard = 0; guard < 4096; guard++) {
        u8 op = g8(b, pc); int cmd = op & 0x1F, fl = op >> 5;
        if (cmd == 1) break;
        switch (cmd) {
        case 0: pc += 1; break;
        case 2: pc += 3; break;
        case 3: memcpy(cur, stack[g8(b, pc + 1) & 31], sizeof(M4)); pc += 2; break;
        case 4: curmat = g8(b, pc + 1); pc += 2; break;
        case 5: { int s = g8(b, pc + 1); if (s < M->nshp) run_dl(M, s, cur, stack, curmat); pc += 2; break; }
        case 6: {
            int idx = g8(b, pc + 1), parent = g8(b, pc + 2); pc += 4;
            int dst = -1, src = -1;
            if (fl & 1) dst = g8(b, pc++);
            if (fl & 2) src = g8(b, pc++);
            M4 base; if (src >= 0) memcpy(base, stack[src & 31], sizeof(M4)); else if (parent != idx) memcpy(base, nodem[parent & 31], sizeof(M4)); else mident(base);
            if (idx < M->nnode) mmul(cur, M->node[idx], base); else memcpy(cur, base, sizeof(M4));
            memcpy(nodem[idx & 31], cur, sizeof(M4));
            memcpy(stack[(dst >= 0 ? dst : idx) & 31], cur, sizeof(M4));
            break;
        }
        case 7: case 8: pc += 2 + (fl & 1 ? 1 : 0) + (fl & 2 ? 1 : 0); break;
        case 9: pc += 3 + 3u * g8(b, pc + 2); break;
        case 0xB: pc += 1; break;
        case 0xC: case 0xD: pc += 3; break;
        default: return;   /* (unknown: stop) */
        }
    }
}

/* ------------------------------------------------------------ drawing */
static int wrapi(int i, int n, int rep, int mir) {
    if (!rep) return i < 0 ? 0 : i >= n ? n - 1 : i;
    if (mir) { int p = 2 * n; i %= p; if (i < 0) i += p; return i < n ? i : p - 1 - i; }
    i %= n; return i < 0 ? i + n : i;
}
static void rot3(float *R, float yaw, float pitch, float roll) {   /* R = Rz Rx Ry */
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch), cr = cosf(roll), sr = sinf(roll);
    float Ry[9] = {cy, 0, sy, 0, 1, 0, -sy, 0, cy}, Rx[9] = {1, 0, 0, 0, cp, -sp, 0, sp, cp}, Rz[9] = {cr, -sr, 0, sr, cr, 0, 0, 0, 1}, T[9];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { float s = 0; for (int k = 0; k < 3; k++) s += Rx[i * 3 + k] * Ry[k * 3 + j]; T[i * 3 + j] = s; }
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { float s = 0; for (int k = 0; k < 3; k++) s += Rz[i * 3 + k] * T[k * 3 + j]; R[i * 3 + j] = s; }
}
static void rv(const float *R, const float *v, float *o) { for (int i = 0; i < 3; i++) o[i] = R[i * 3] * v[0] + R[i * 3 + 1] * v[1] + R[i * 3 + 2] * v[2]; }

/* the model drawn into size x size pixels (0xAARRGGBB, straight alpha); NULL if it can't be read */
static u32 *draw_model_ex(const char *name, int size, float yaw, float pitch, float roll, float fit, int spin_fix) {
    char path[96];
    snprintf(path, sizeof path, "Player/get/%s.nsbmd", name);
    u32 n1 = 0, n2 = 0; const u8 *d1 = romfs_file(path, &n1);
    snprintf(path, sizeof path, "Player/get/%s.nsbtx", name);
    const u8 *d2 = romfs_file(path, &n2);
    if (!d1) return NULL;
    double tp0 = host_seconds();
    Model *M = calloc(1, sizeof *M); if (!M) return NULL;
    Buf bm = {d1, n1};
    if (!model_load(M, bm)) { free(M); return NULL; }
    TexSet *T = calloc(1, sizeof *T);
    if (T && !(d2 && texset(T, (Buf){d2, n2})) && !texset(T, bm)) { free(T); T = NULL; }
    model_tris(M);
    Img tex[16]; memset(tex, 0, sizeof tex);
    for (int i = 0; i < M->nmat && T; i++) if (M->mat[i].tex[0]) { tex_decode(T, M->mat[i].tex, M->mat[i].plt[0] ? M->mat[i].plt : NULL, &tex[i]); tex[i].rep = (M->mat[i].teximg >> 16) & 15; }
    /* the bottles: the game shows what is in them through the glass (its material changes as it is drawn there); here the
     * glass (material 0) is drawn see-through so the potion inside shows, as in the DS's pictures of them */
    float glass = !strncmp(name, "gd_rev_bin", 10) || (!strncmp(name, "rev", 3) && strlen(name) == 4) ? 0.20f : 1.0f;   /* (PH gd_rev_bin*, ST revR / revP / revY) */
    double tp1 = host_seconds();
    /* (drawn SS times larger and shrunk: 3x for the list's pictures, 2x for the big ones, where 3x took ~60 ms of a
     * ~100 ms picture and the difference doesn't show) */
    const int SS = size >= 160 ? 2 : 3;
    int S = size * SS;
    /* which materials have see-through texels (or are the glass): only those are drawn in the second pass */
    u8 seethru[16] = {0};
    for (int i = 0; i < M->nmat && i < 16; i++) {
        if (i == 0 && glass < 1) { seethru[i] = 1; continue; }
        if (tex[i].px) for (int k = 0; k < tex[i].w * tex[i].h; k++) { float a = tex[i].px[k * 4 + 3]; if (a >= 0.03f && a < 0.97f) { seethru[i] = 1; break; } }
    }
    static int modulate = -1; if (modulate < 0) modulate = getenv("PH_ICONMODULATE") != NULL;
    float *zb = malloc((size_t)S * S * sizeof(float)), *im = calloc((size_t)S * S * 4, sizeof(float));
    u32 *out = calloc((size_t)size * size, 4);
    if (!zb || !im || !out || !M->ntri) { free(zb); free(im); free(out); out = NULL; goto done; }
    for (int i = 0; i < S * S; i++) zb[i] = -1e30f;
    float R[9]; rot3(R, yaw, pitch, roll);
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (int t = 0; t < M->ntri; t++) for (int k = 0; k < 3; k++) { float q[3]; rv(R, M->tri[t].v[k].p, q); for (int j = 0; j < 3; j++) { if (q[j] < lo[j]) lo[j] = q[j]; if (q[j] > hi[j]) hi[j] = q[j]; } }
    float c[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
    float ext = fmaxf(hi[0] - lo[0], hi[1] - lo[1]) / 2; if (ext < 1e-6f) ext = 1;
    if (spin_fix) {   /* (a turning picture: framed on the model's own middle and its farthest point from it, the same for
                         * every angle, so the item turns in place at one size instead of shifting and pulsing as it turns) */
        float ml[3] = {1e30f, 1e30f, 1e30f}, mh[3] = {-1e30f, -1e30f, -1e30f};
        for (int t = 0; t < M->ntri; t++) for (int k = 0; k < 3; k++) for (int j = 0; j < 3; j++) {
            float v = M->tri[t].v[k].p[j]; if (v < ml[j]) ml[j] = v; if (v > mh[j]) mh[j] = v; }
        float cm[3] = {(ml[0] + mh[0]) / 2, (ml[1] + mh[1]) / 2, (ml[2] + mh[2]) / 2}, r2 = 0;
        for (int t = 0; t < M->ntri; t++) for (int k = 0; k < 3; k++) {
            const float *q = M->tri[t].v[k].p; float dx = q[0] - cm[0], dy = q[1] - cm[1], dz = q[2] - cm[2];
            float d = dx * dx + dy * dy + dz * dz; if (d > r2) r2 = d; }
        rv(R, cm, c);
        ext = sqrtf(r2); if (ext < 1e-6f) ext = 1;
    }
    float sc = (float)S / 2 * fit / ext;
    float L[3] = {-0.4f, -0.6f, -0.7f}, ln = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]); for (int j = 0; j < 3; j++) L[j] /= ln;
    float H[3] = {L[0], L[1], L[2] - 1}, hn = sqrtf(H[0] * H[0] + H[1] * H[1] + H[2] * H[2]); for (int j = 0; j < 3; j++) H[j] /= hn;
    /* two passes: the solid texels (with the depth buffer), then the see-through ones (glass, a potion's bottle)
     * blended over them, the triangles farthest first */
    int *order = malloc(sizeof(int) * (size_t)M->ntri); float *tz = malloc(sizeof(float) * (size_t)M->ntri);
    if (!order || !tz) { free(order); free(tz); free(zb); free(im); free(out); out = NULL; goto done; }
    for (int t = 0; t < M->ntri; t++) {
        float q[3], zs = 0; for (int k = 0; k < 3; k++) { rv(R, M->tri[t].v[k].p, q); zs += q[2]; }
        order[t] = t; tz[t] = zs;
    }
    for (int i = 1; i < M->ntri; i++) { int v = order[i]; int j = i - 1; while (j >= 0 && tz[order[j]] > tz[v]) { order[j + 1] = order[j]; j--; } order[j + 1] = v; }
    for (int pass = 0; pass < 2; pass++)
    for (int ti = 0; ti < M->ntri; ti++) {
        int t = pass ? order[ti] : ti;
        const Tri *tr = &M->tri[t];
        int mi = tr->mat < M->nmat ? tr->mat : -1;
        if (pass && !(mi >= 0 && mi < 16 && seethru[mi])) continue;   /* (nothing see-through in it) */
        float dif[3] = {1, 1, 1}, amb[3] = {0.5f, 0.5f, 0.5f}, emi[3] = {0, 0, 0};
        if (mi >= 0) { c555((u16)M->mat[mi].diffamb, dif); c555((u16)(M->mat[mi].diffamb >> 16), amb); c555((u16)(M->mat[mi].specemi >> 16), emi); }
        const Img *tx = mi >= 0 && tex[mi].px ? &tex[mi] : NULL;
        int toon = mi >= 0 && ((M->mat[mi].polyattr >> 4) & 3) == 2 && !modulate;
        float X[3], Y[3], Z[3], N[3][3];
        for (int k = 0; k < 3; k++) { float q[3]; rv(R, tr->v[k].p, q); X[k] = S / 2.0f + (q[0] - c[0]) * sc; Y[k] = S / 2.0f - (q[1] - c[1]) * sc; Z[k] = q[2]; rv(R, tr->v[k].n, N[k]); }
        float den = (Y[1] - Y[2]) * (X[0] - X[2]) + (X[2] - X[1]) * (Y[0] - Y[2]);
        if (fabsf(den) < 1e-9f) continue;
        const float id = 1.0f / den, a0 = (Y[1] - Y[2]) * id, b0 = (X[2] - X[1]) * id, a1 = (Y[2] - Y[0]) * id, b1 = (X[0] - X[2]) * id;
        int x0 = (int)floorf(fminf(X[0], fminf(X[1], X[2]))), x1 = (int)ceilf(fmaxf(X[0], fmaxf(X[1], X[2])));
        int y0 = (int)floorf(fminf(Y[0], fminf(Y[1], Y[2]))), y1 = (int)ceilf(fmaxf(Y[0], fmaxf(Y[1], Y[2])));
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > S - 1) x1 = S - 1; if (y1 > S - 1) y1 = S - 1;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                float px = x + 0.5f, py = y + 0.5f;
                float w0 = a0 * (px - X[2]) + b0 * (py - Y[2]);
                float w1 = a1 * (px - X[2]) + b1 * (py - Y[2]);
                float w2 = 1 - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                float z = w0 * Z[0] + w1 * Z[1] + w2 * Z[2];
                if (z <= zb[y * S + x]) continue;
                float col[3], a = 1;
                const float *t4 = NULL;
                if (tx) {   /* (the texel first: its alpha decides the pass before any lighting is worked out) */
                    float u = w0 * tr->v[0].uv[0] + w1 * tr->v[1].uv[0] + w2 * tr->v[2].uv[0];
                    float v = w0 * tr->v[0].uv[1] + w1 * tr->v[1].uv[1] + w2 * tr->v[2].uv[1];
                    int ui = wrapi((int)floorf(u), tx->w, tx->rep & 1, tx->rep & 4), vi = wrapi((int)floorf(v), tx->h, tx->rep & 2, tx->rep & 8);
                    t4 = &tx->px[(vi * tx->w + ui) * 4];
                    a = t4[3];
                    if (mi == 0 && glass < 1 && a > 0.5f) a = glass;
                }
                if (pass == 0 ? a < 0.97f : (a >= 0.97f || a < 0.03f)) continue;
                float nn[3]; for (int j = 0; j < 3; j++) nn[j] = w0 * N[0][j] + w1 * N[1][j] + w2 * N[2][j];
                float nl = sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]); if (nl > 1e-6f) for (int j = 0; j < 3; j++) nn[j] /= nl;
                float ndl = -(nn[0] * L[0] + nn[1] * L[1] + nn[2] * L[2]); if (ndl < 0) ndl = 0;
                float sp = -(nn[0] * H[0] + nn[1] * H[1] + nn[2] * H[2]);
                if (sp > 0) { float s2 = sp * sp, s4 = s2 * s2, s8 = s4 * s4; sp = s8 * s8 * s8 * 0.35f; } else sp = 0;   /* (sp^24) */
                if (toon) {   /* (toon / highlight shading, polygon mode 2: the DS looks the lit red level up in the game's toon
                               * table, where the models' half-grey diffuse (0x3DEF) is full light; so shade relative to it) */
                    float lit = (emi[0] + amb[0] * 0.55f + dif[0] * (0.30f + 0.70f * ndl)) / (dif[0] > 0.2f ? dif[0] : 0.2f);
                    if (lit > 1) lit = 1;
                    for (int j = 0; j < 3; j++) col[j] = lit;
                } else
                    for (int j = 0; j < 3; j++) { float s = emi[j] + amb[j] * 0.55f + dif[j] * (0.25f + 0.75f * ndl); col[j] = s > 1.2f ? 1.2f : s; }
                if (t4) {
                    for (int j = 0; j < 3; j++) col[j] *= t4[j];
                } else {
                    for (int j = 0; j < 3; j++) col[j] *= w0 * tr->v[0].c[j] + w1 * tr->v[1].c[j] + w2 * tr->v[2].c[j];
                }
                float *o = &im[(y * S + x) * 4];
                if (pass == 0) {
                    zb[y * S + x] = z;
                    for (int j = 0; j < 3; j++) { float s = col[j] + sp; o[j] = s > 1 ? 1 : s; }
                    o[3] = 1;
                } else {
                    for (int j = 0; j < 3; j++) { float s = col[j] + sp * 2; if (s > 1) s = 1; o[j] = o[3] > 0 ? o[j] * (1 - a) + s * a : s; }
                    o[3] = o[3] + a * (1 - o[3]);
                }
            }
    }
    free(order); free(tz);
    double tp2 = host_seconds();
    {   /* the outline: a dark ring round the silhouette */
        int r = (int)lroundf(SS * size / 128.0f * 1.6f); if (r < 1) r = 1;
        /* (a pixel gets the ring when a covered pixel lies within r of it, dx^2 + dy^2 <= r^2; found in two passes: each
         * row's distance to its nearest covered pixel, then up and down the column. The same ring as testing the whole
         * disc round every pixel, which grew with the picture: ~1 s for an enlarged icon) */
        u8 *al = malloc((size_t)S * S); u16 *hd = malloc((size_t)S * S * sizeof(u16));
        if (al && hd) {
            u16 far = (u16)(r + 1);
            for (int i = 0; i < S * S; i++) al[i] = im[i * 4 + 3] > 0;
            for (int y = 0; y < S; y++) {
                u16 *h = hd + (size_t)y * S; const u8 *a = al + (size_t)y * S; int d = far;
                for (int x = 0; x < S; x++) { d = a[x] ? 0 : d < far ? d + 1 : far; h[x] = (u16)d; }
                d = far;
                for (int x = S - 1; x >= 0; x--) { d = a[x] ? 0 : d < far ? d + 1 : far; if (d < h[x]) h[x] = (u16)d; }
            }
            for (int y = 0; y < S; y++)
                for (int x = 0; x < S; x++) {
                    if (al[y * S + x]) continue;
                    int hit = 0;
                    for (int dy = -r; dy <= r && !hit; dy++) {
                        int yy = y + dy; if (yy < 0 || yy >= S) continue;
                        int dx = hd[(size_t)yy * S + x]; if (dx <= r && dx * dx + dy * dy <= r * r) hit = 1;
                    }
                    if (hit) { float *o = &im[(y * S + x) * 4]; o[0] = 0.12f; o[1] = 0.09f; o[2] = 0.07f; o[3] = 1; }
                }
        }
        free(al); free(hd);
    }
    for (int y = 0; y < size; y++)   /* shrunk: each pixel the mean of SS x SS (colour weighted by coverage) */
        for (int x = 0; x < size; x++) {
            float s[4] = {0, 0, 0, 0};
            for (int j = 0; j < SS; j++) for (int i = 0; i < SS; i++) { const float *o = &im[((y * SS + j) * S + x * SS + i) * 4]; for (int k = 0; k < 3; k++) s[k] += o[k] * o[3]; s[3] += o[3]; }
            if (s[3] <= 0) continue;
            u32 A = (u32)lroundf(s[3] / (SS * SS) * 255);
            u32 Rr = (u32)lroundf(s[0] / s[3] * 255), G = (u32)lroundf(s[1] / s[3] * 255), B = (u32)lroundf(s[2] / s[3] * 255);
            out[y * size + x] = A << 24 | Rr << 16 | G << 8 | B;
        }
    if (getenv("PH_ICONPHASE")) fprintf(stderr, "[iconphase] %s %d load %.1f draw %.1f rest %.1f\n", name, size, (tp1 - tp0) * 1e3, (tp2 - tp1) * 1e3, (host_seconds() - tp2) * 1e3);
done:
    free(zb); free(im);
    for (int i = 0; i < 16; i++) free(tex[i].px);
    free(T); free(M->tri); free(M);
    return out;
}

/* ------------------------------------------------------------ the icons kept */
typedef struct { char name[24]; int size; u32 *px; int failed; } Kept;
static Kept g_kept[48]; static int g_nkept;
static u32 *draw_model(const char *name, int size, float yaw, float pitch, float roll, float fit) { return draw_model_ex(name, size, yaw, pitch, roll, fit, 0); }
const u32 *itemicon_get(const char *model, int size, float yaw, float pitch, float roll, float fit) {
    if (size < 16) size = 16; if (size > 256) size = 256;
    size = (size + 15) & ~15;   /* (sizes in steps: a window resized a little keeps its pictures) */
    for (int i = 0; i < g_nkept; i++)
        if (g_kept[i].size == size && !strcmp(g_kept[i].name, model)) return g_kept[i].failed ? NULL : g_kept[i].px;
    Kept *k;
    if (g_nkept < (int)(sizeof g_kept / sizeof g_kept[0])) k = &g_kept[g_nkept++];
    else { k = &g_kept[0]; free(k->px); memmove(&g_kept[0], &g_kept[1], sizeof(Kept) * (size_t)(g_nkept - 1)); k = &g_kept[g_nkept - 1]; }
    memset(k, 0, sizeof *k);
    snprintf(k->name, sizeof k->name, "%s", model); k->size = size;
    double t0 = host_seconds();
    k->px = draw_model(model, size, yaw, pitch, roll, fit);
    k->failed = !k->px;
    if (getenv("PH_ICONLOG")) fprintf(stderr, "[icon] %s at %d: %s in %.1f ms\n", model, size, k->failed ? "not drawn" : "drawn", (host_seconds() - t0) * 1e3);
    return k->px;
}
/* A model turning about its upright axis (the shop board's highlighted ware, Spirit Tracks): `steps` pictures round one
 * turn, each drawn the first time it is asked for (one per call at most, so a turn's first pass spreads its cost) and kept
 * with the others of that model and size. Returns NULL for a picture not drawn yet: the caller shows the nearest one
 * drawn, or the still icon. Three turning models are kept. */
typedef struct { char name[24]; int size, steps, failed; float pitch, fit; u32 *px[96]; u64 used; } Spin;
static Spin g_spin[3]; static u64 g_spin_clock;
const u32 *itemicon_spin(const char *model, int size, int step, int steps, float pitch, float fit, int *got) {
    if (size < 16) size = 16; if (size > 512) size = 512;
    size = (size + 15) & ~15;
    if (steps < 4) steps = 4; if (steps > 96) steps = 96;
    step = ((step % steps) + steps) % steps;
    Spin *S = NULL;
    for (int i = 0; i < 3; i++)
        if (g_spin[i].size == size && g_spin[i].steps == steps && g_spin[i].pitch == pitch && g_spin[i].fit == fit && !strcmp(g_spin[i].name, model)) S = &g_spin[i];
    if (!S) {
        S = &g_spin[0]; for (int i = 1; i < 3; i++) if (g_spin[i].used < S->used) S = &g_spin[i];
        for (int i = 0; i < 96; i++) free(S->px[i]);
        memset(S, 0, sizeof *S);
        snprintf(S->name, sizeof S->name, "%s", model); S->size = size; S->steps = steps; S->pitch = pitch; S->fit = fit;
    }
    S->used = ++g_spin_clock;
    if (S->failed) return NULL;
    if (!S->px[step]) {
        double t0 = host_seconds();
        S->px[step] = draw_model_ex(model, size, 6.2831853f * (float)step / (float)steps, pitch, 0, fit, 1);
        if (!S->px[step]) { S->failed = 1; return NULL; }
        if (getenv("PH_ICONLOG")) fprintf(stderr, "[icon] %s turning %d/%d at %d in %.1f ms\n", model, step, steps, size, (host_seconds() - t0) * 1e3);
    }
    if (got) *got = size;
    return S->px[step];
}
/* Big turning pictures (the shop board's enlarged ware) take ~100 ms each to draw, too slow to draw as they come up; a
 * worker thread draws them ahead, while the ware is only highlighted, and itemicon_spin_ready hands over what is done.
 * Two sets are kept (the one asked for and the one before). Only the thread functions the program already imports are
 * used (texfilter.c's worker): a new import would move the save states' pinned memory (twin-notes 111). */
#include <pthread.h>
typedef struct { char name[24]; int size, steps, failed, done, base; float pitch, fit; u32 *px[96]; u8 busy[96]; u64 used, gen; } BigSpin;
static BigSpin g_big[2]; static u64 g_big_gen, g_big_clock;
static int g_big_want = -1, g_big_started;   /* (the set the worker fills) */
static pthread_mutex_t g_bigmx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_bigcv = PTHREAD_COND_INITIALIZER;
static void *big_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_bigmx);
        int w = -1, step = 0; char name[24]; int size = 0, steps = 0; float pitch = 0, fit = 0; u64 gen = 0;
        while (w < 0) {
            if (g_big_want >= 0) {
                BigSpin *B = &g_big[g_big_want];
                /* every 8th angle first, then every 4th, 2nd, all: the turn is whole (coarse) early on, so the board
                 * never has to show a smaller picture while the set fills (PH); an angle another worker is drawing is
                 * skipped (two workers, ST) */
                int left = 0;
                for (int k = 0; k < B->steps; k++) if (!B->px[k]) left++;
                for (int st = 8; st >= 1 && w < 0; st /= 2)
                    for (int k = 0; k < B->steps && w < 0; k += st) { int s2 = (B->base + k) % B->steps; if (!B->px[s2] && !B->busy[s2]) { w = g_big_want; step = s2; } }
                if (w < 0 && !left) { B->done = 1; g_big_want = -1; }
                if (w >= 0) { B->busy[step] = 1; memcpy(name, B->name, sizeof name); size = B->size; steps = B->steps; pitch = B->pitch; fit = B->fit; gen = B->gen; }
            }
            if (w < 0) pthread_cond_wait(&g_bigcv, &g_bigmx);
        }
        pthread_mutex_unlock(&g_bigmx);
        double t0 = host_seconds();
        u32 *px = draw_model_ex(name, size, 6.2831853f * (float)step / (float)steps, pitch, 0, fit, 1);
        if (getenv("PH_ICONLOG")) fprintf(stderr, "[icon] %s big %d/%d at %d in %.1f ms (background)\n", name, step, steps, size, (host_seconds() - t0) * 1e3);
        pthread_mutex_lock(&g_bigmx);
        BigSpin *B = &g_big[w];
        if (B->gen == gen) { B->busy[step] = 0; if (px && !B->px[step]) { B->px[step] = px; px = NULL; } else if (!px) B->failed = 1; }
        if (B->failed && g_big_want == w) g_big_want = -1;
        pthread_mutex_unlock(&g_bigmx);
        free(px);
    }
    return NULL;
}
static int big_set(const char *model, int size, int steps, float pitch, float fit) {   /* (under the lock) */
    for (int i = 0; i < 2; i++)
        if (g_big[i].size == size && g_big[i].steps == steps && g_big[i].pitch == pitch && g_big[i].fit == fit && !strcmp(g_big[i].name, model)) return i;
    return -1;
}
static void big_norm(int *size, int *steps) {
    if (*size < 16) *size = 16; if (*size > 512) *size = 512;
    *size = (*size + 15) & ~15;
    if (*steps < 4) *steps = 4; if (*steps > 96) *steps = 96;
}
/* start drawing a big turning picture's angles in the background (from the angle `from` on); cheap to call every frame */
void itemicon_spin_prefetch(const char *model, int size, int steps, float pitch, float fit, int from) {
    big_norm(&size, &steps);
    pthread_mutex_lock(&g_bigmx);
    int i = big_set(model, size, steps, pitch, fit);
    if (i < 0) {
        i = g_big[0].used <= g_big[1].used ? 0 : 1;
        if (g_big_want == i) g_big_want = -1;
        BigSpin *B = &g_big[i];
        for (int k = 0; k < 96; k++) free(B->px[k]);
        memset(B, 0, sizeof *B);
        snprintf(B->name, sizeof B->name, "%s", model); B->size = size; B->steps = steps; B->pitch = pitch; B->fit = fit; B->gen = ++g_big_gen;
        B->base = ((from % steps) + steps) % steps;
    }
    BigSpin *B = &g_big[i];
    B->used = ++g_big_clock;
    if (!B->done && !B->failed && g_big_want != i) { g_big_want = i; pthread_cond_broadcast(&g_bigcv); }
    if (!g_big_started) {   /* (two threads: a turn's pictures come twice as fast) */
        pthread_t th;
        g_big_started = pthread_create(&th, NULL, big_worker, NULL) == 0 ? 1 : -1;
        if (g_big_started == 1) pthread_create(&th, NULL, big_worker, NULL);
    }
    pthread_mutex_unlock(&g_bigmx);
}
/* a big turning picture's angle if it is drawn (NULL if not yet: the caller shows something else meanwhile) */
const u32 *itemicon_spin_ready(const char *model, int size, int step, int steps, float pitch, float fit, int *got) {
    big_norm(&size, &steps);
    step = ((step % steps) + steps) % steps;
    const u32 *px = NULL;
    pthread_mutex_lock(&g_bigmx);
    int i = big_set(model, size, steps, pitch, fit);
    if (i >= 0) { px = g_big[i].px[step]; g_big[i].used = ++g_big_clock; }
    pthread_mutex_unlock(&g_bigmx);
    if (px && got) *got = size;
    return px;
}
/* one angle of a big turning picture drawn now (on the caller's thread) and kept with the others: for the moment a ware
 * is picked before the background has drawn any */
const u32 *itemicon_spin_now(const char *model, int size, int step, int steps, float pitch, float fit, int *got) {
    big_norm(&size, &steps);
    step = ((step % steps) + steps) % steps;
    itemicon_spin_prefetch(model, size, steps, pitch, fit, step + 1);
    const u32 *have = itemicon_spin_ready(model, size, step, steps, pitch, fit, got);
    if (have) return have;
    u32 *px = draw_model_ex(model, size, 6.2831853f * (float)step / (float)steps, pitch, 0, fit, 1);
    if (!px) return NULL;
    pthread_mutex_lock(&g_bigmx);
    int i = big_set(model, size, steps, pitch, fit);
    if (i >= 0 && !g_big[i].px[step]) { g_big[i].px[step] = px; px = NULL; }
    const u32 *r = i >= 0 ? g_big[i].px[step] : NULL;
    pthread_mutex_unlock(&g_bigmx);
    free(px);
    if (r && got) *got = size;
    return r;
}
/* the drawn angle nearest before `step` (the same angle if drawn): while the set fills, the enlarged ware turns on the
 * angles there are, at full size, instead of changing to a smaller picture between them; NULL if none is drawn yet */
const u32 *itemicon_spin_near(const char *model, int size, int step, int steps, float pitch, float fit, int *got) {
    big_norm(&size, &steps);
    step = ((step % steps) + steps) % steps;
    const u32 *px = NULL;
    pthread_mutex_lock(&g_bigmx);
    int i = big_set(model, size, steps, pitch, fit);
    if (i >= 0) {
        for (int k = 0; k < steps && !px; k++) px = g_big[i].px[(step - k + steps) % steps];
        g_big[i].used = ++g_big_clock;
    }
    pthread_mutex_unlock(&g_bigmx);
    if (px && got) *got = size;
    return px;
}
int itemicon_size_of(const u32 *px) { for (int i = 0; i < g_nkept; i++) if (g_kept[i].px == px) return g_kept[i].size; return 0; }
int g_item_icons;
