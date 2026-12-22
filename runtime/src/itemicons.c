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

/* ------------------------------------------------------------ drawing a scene of models */
/* Where a model's files are: an item-get model (Player/get/NAME.nsbmd, its textures in NAME.nsbtx) or, for
 * "train:KIND_STYLE", a train part (Train/KIND/STYLE.bin, an LZ-packed archive holding model.nsbmd; its textures in
 * Train/KIND/STYLE.nsbtx). */
const u8 *menuart_narc_member(const u8 *d, u32 n, const char *prefix, const char *ext, u32 *size);
u8 *lz10_decode(const u8 *d, u32 n, u32 *out_n);
typedef struct {
    Model *M; TexSet *T; Img tex[16]; u8 seethru[16]; float glass; int train; u8 *owned, *owned2;
    float off[3], lo[3], hi[3]; int sil; float silc[3];   /* (silc: the silhouette's colour; 0 0 0 the DS's) */
} Piece;
static void piece_free(Piece *P) {
    for (int i = 0; i < 16; i++) free(P->tex[i].px);
    if (P->M) free(P->M->tri);
    free(P->M); free(P->T); free(P->owned); free(P->owned2); memset(P, 0, sizeof *P);
}
static int mat_shown(const Piece *P, int mi);
static int piece_load(Piece *P, const char *name) {
    memset(P, 0, sizeof *P);
    int sil_after = 0; float silc_after[3] = {0, 0, 0};
    char path[96]; u32 n1 = 0, n2 = 0; const u8 *d1 = NULL, *d2 = NULL;
    if (!strncmp(name, "train:", 6)) {
        char kind[8], sty[8]; const char *u = strchr(name + 6, '_');
        int sl = 0; while (u && u[1 + sl] && u[1 + sl] != '~') sl++;   /* (the style's length; no strcspn: a new import moves the pins) */
        if (!u || u - (name + 6) >= (int)sizeof kind || sl >= (int)sizeof sty) return 0;
        memcpy(kind, name + 6, (size_t)(u - (name + 6))); kind[u - (name + 6)] = 0; snprintf(sty, sizeof sty, "%.*s", sl, u + 1);
        const char *t = strchr(u + 1, '~');   /* ("train:KIND_STYLE~RRGGBB": a car not owned, as a silhouette of that colour) */
        if (t) { unsigned c = (unsigned)strtoul(t + 1, NULL, 16); sil_after = 1; silc_after[0] = (c >> 16 & 255) / 255.0f; silc_after[1] = (c >> 8 & 255) / 255.0f; silc_after[2] = (c & 255) / 255.0f; }
        snprintf(path, sizeof path, "Train/%s/%s.bin", kind, sty);
        u32 na = 0; const u8 *a = romfs_file(path, &na);
        if (!a) return 0;
        if (na >= 4 && a[0] == 0x10) { u32 un = 0; P->owned = lz10_decode(a, na, &un); if (!P->owned) return 0; a = P->owned; na = un; }
        d1 = menuart_narc_member(a, na, "model", "nsbmd", &n1);
        snprintf(path, sizeof path, "Train/%s/%s.nsbtx", kind, sty);
        d2 = romfs_file(path, &n2);
        P->train = 1;
    } else if (!strncmp(name, "ship:", 5)) {   /* ("ship:anc01g": Phantom Hourglass's ship part Ship/sp_anc01g, LZ-packed) */
        u32 na = 0; const u8 *a = NULL;
        snprintf(path, sizeof path, "Ship/sp_%s.bin", name + 5); a = romfs_file(path, &na);   /* (the model with its _t
                                                                     * textures; the _nsbmd / _nsbtx files are left over) */
        if (!a) return 0;
        if (na >= 4 && a[0] == 0x10) { u32 un = 0; P->owned = lz10_decode(a, na, &un); if (!P->owned) return 0; a = P->owned; na = un; }
        d1 = a; n1 = na;
        snprintf(path, sizeof path, "Ship/sp_%s_t.bin", name + 5); a = romfs_file(path, &na);
        if (a && na >= 4 && a[0] == 0x10) { u32 un = 0; P->owned2 = lz10_decode(a, na, &un); a = P->owned2; na = un; }
        d2 = a; n2 = na;
    } else {
        snprintf(path, sizeof path, "Player/get/%s.nsbmd", name); d1 = romfs_file(path, &n1);
        snprintf(path, sizeof path, "Player/get/%s.nsbtx", name); d2 = romfs_file(path, &n2);
    }
    if (!d1) { piece_free(P); return 0; }
    P->M = calloc(1, sizeof *P->M);
    if (!P->M) { piece_free(P); return 0; }
    Buf bm = {d1, n1};
    if (!model_load(P->M, bm)) { piece_free(P); return 0; }
    P->T = calloc(1, sizeof *P->T);
    if (P->T && !(d2 && texset(P->T, (Buf){d2, n2})) && !texset(P->T, bm)) { free(P->T); P->T = NULL; }
    model_tris(P->M);
    Model *M = P->M;
    for (int i = 0; i < M->nmat && P->T; i++) if (M->mat[i].tex[0]) { tex_decode(P->T, M->mat[i].tex, M->mat[i].plt[0] ? M->mat[i].plt : NULL, &P->tex[i]); P->tex[i].rep = (M->mat[i].teximg >> 16) & 15; }
    /* the bottles: the game shows what is in them through the glass (its material changes as it is drawn there); here the
     * glass (material 0) is drawn see-through so the potion inside shows, as in the DS's pictures of them */
    P->glass = !strncmp(name, "gd_rev_bin", 10) || (!strncmp(name, "rev", 3) && strlen(name) == 4) ? 0.20f : 1.0f;   /* (PH gd_rev_bin*, ST revR / revP / revY) */
    /* which materials have see-through texels (or are the glass): only those are drawn in the second pass */
    for (int i = 0; i < M->nmat && i < 16; i++) {
        if (i == 0 && P->glass < 1) { P->seethru[i] = 1; continue; }
        if (P->tex[i].px) for (int k = 0; k < P->tex[i].w * P->tex[i].h; k++) { float a = P->tex[i].px[k * 4 + 3]; if (a >= 0.03f && a < 0.97f) { P->seethru[i] = 1; break; } }
    }
    for (int j = 0; j < 3; j++) { P->lo[j] = 1e30f; P->hi[j] = -1e30f; }
    for (int t = 0; t < M->ntri; t++) {
        if (!mat_shown(P, M->tri[t].mat)) continue;   /* (an engine's headlight beam would make the car small in its picture) */
        for (int k = 0; k < 3; k++) for (int j = 0; j < 3; j++) {
            float v = M->tri[t].v[k].p[j]; if (v < P->lo[j]) P->lo[j] = v; if (v > P->hi[j]) P->hi[j] = v; } }
    P->sil = sil_after; memcpy(P->silc, silc_after, sizeof P->silc);
    if (M->ntri <= 0) { piece_free(P); return 0; }   /* (a model with nothing to draw: freed here, its callers don't. Review
                                                      * 2026-12-21: a picture asked for every frame leaked it every frame) */
    return 1;
}
/* a material drawn here? A train engine's headlight beam (material "light": drawn from behind only, polygon attribute
 * bit 7 clear) is a see-through cone the game adds in the field; on a picture of the part it hides the engine */
static int mat_shown(const Piece *P, int mi) {
    if (!P->train || mi < 0 || mi >= P->M->nmat) return 1;
    return (P->M->mat[mi].polyattr & 0x80) && strcmp(P->M->mat[mi].tex, "light");
}
/* The pieces drawn together into W x H pixels (0xAARRGGBB, straight alpha), turned by yaw / pitch / roll, each moved by its
 * offset; with a depth buffer at SS times the size, then shrunk. Framed by `box` (lo / hi corners of a box in model units
 * that the picture fits, `fit` of it), or when box is NULL by the pieces' own bounds; `spin_fix`: framed on the middle and
 * farthest point of the (single) model, the same at every angle. `outline`: the dark ring's width in pixels (< 0: the
 * item icons' own, which grows with the picture). `glow` >= 0: a soft gold halo round that piece (the board's chosen car).
 * NULL if a piece can't be read. */
static u32 *draw_scene(Piece *P, int np, int W, int H, float yaw, float pitch, float roll, float fit, int spin_fix,
                       const float *box, int outline, int glow) {
    double tp1 = host_seconds();
    int size = W > H ? W : H;
    /* (drawn SS times larger and shrunk: 3x for the list's pictures, 2x for the big ones, where 3x took ~60 ms of a
     * ~100 ms picture and the difference doesn't show) */
    const int SS = size >= 160 ? 2 : 3;
    int SW = W * SS, SH = H * SS, S = SW < SH ? SW : SH;
    static int modulate = -1; if (modulate < 0) modulate = getenv("PH_ICONMODULATE") != NULL;
    float *zb = malloc((size_t)SW * SH * sizeof(float)), *im = calloc((size_t)SW * SH * 4, sizeof(float));
    u8 *idb = glow >= 0 ? calloc((size_t)SW * SH, 1) : NULL;
    u32 *out = calloc((size_t)W * H, 4);
    int ntri = 0; for (int p = 0; p < np; p++) ntri += P[p].M->ntri;
    if (!zb || !im || !out || !ntri || (glow >= 0 && !idb)) { free(zb); free(im); free(idb); free(out); return NULL; }
    for (size_t i = 0; i < (size_t)SW * SH; i++) zb[i] = -1e30f;
    float R[9]; rot3(R, yaw, pitch, roll);
    float c[3], sc;
    if (box) {   /* (a fixed box: every picture of this kind at one scale and place) */
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (int k = 0; k < 8; k++) {
            float v[3] = {box[k & 1 ? 3 : 0], box[k & 2 ? 4 : 1], box[k & 4 ? 5 : 2]}, q[3]; rv(R, v, q);
            for (int j = 0; j < 3; j++) { if (q[j] < lo[j]) lo[j] = q[j]; if (q[j] > hi[j]) hi[j] = q[j]; }
        }
        for (int j = 0; j < 3; j++) c[j] = (lo[j] + hi[j]) / 2;
        float sx = (float)SW * fit / fmaxf(hi[0] - lo[0], 1e-6f), sy = (float)SH * fit / fmaxf(hi[1] - lo[1], 1e-6f);
        sc = sx < sy ? sx : sy;
        if (getenv("PH_ICONPHASE")) fprintf(stderr, "[iconphase] box x %.3f..%.3f y %.3f..%.3f sx %.1f sy %.1f\n", lo[0], hi[0], lo[1], hi[1], sx, sy);
    } else {
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (int p = 0; p < np; p++) for (int t = 0; t < P[p].M->ntri; t++) for (int k = 0; k < 3; k++) {
            if (!mat_shown(&P[p], P[p].M->tri[t].mat)) continue;   /* (framed by what is drawn: no headlight beam) */
            float v[3], q[3]; for (int j = 0; j < 3; j++) v[j] = P[p].M->tri[t].v[k].p[j] + P[p].off[j];
            rv(R, v, q); for (int j = 0; j < 3; j++) { if (q[j] < lo[j]) lo[j] = q[j]; if (q[j] > hi[j]) hi[j] = q[j]; } }
        for (int j = 0; j < 3; j++) c[j] = (lo[j] + hi[j]) / 2;
        float ext = fmaxf(hi[0] - lo[0], hi[1] - lo[1]) / 2; if (ext < 1e-6f) ext = 1;
        if (spin_fix && np == 1) {   /* (a turning picture: framed on the model's own middle and its farthest point from it, the
                                      * same for every angle, so the item turns in place at one size instead of shifting and
                                      * pulsing as it turns) */
            const Model *M = P[0].M;
            float cm[3] = {(P[0].lo[0] + P[0].hi[0]) / 2, (P[0].lo[1] + P[0].hi[1]) / 2, (P[0].lo[2] + P[0].hi[2]) / 2}, r2 = 0;
            for (int t = 0; t < M->ntri; t++) for (int k = 0; k < 3; k++) {
                if (!mat_shown(&P[0], M->tri[t].mat)) continue;
                const float *q = M->tri[t].v[k].p; float dx = q[0] - cm[0], dy = q[1] - cm[1], dz = q[2] - cm[2];
                float d = dx * dx + dy * dy + dz * dz; if (d > r2) r2 = d; }
            rv(R, cm, c);
            ext = sqrtf(r2); if (ext < 1e-6f) ext = 1;
        }
        sc = (float)S / 2 * fit / ext;
    }
    float L[3] = {-0.4f, -0.6f, -0.7f}, ln = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]); for (int j = 0; j < 3; j++) L[j] /= ln;
    float H3[3] = {L[0], L[1], L[2] - 1}, hn = sqrtf(H3[0] * H3[0] + H3[1] * H3[1] + H3[2] * H3[2]); for (int j = 0; j < 3; j++) H3[j] /= hn;
    for (int p = 0; p < np; p++) {
        Piece *Pp = &P[p]; const Model *M = Pp->M;
        /* two passes: the solid texels (with the depth buffer), then the see-through ones (glass, a potion's bottle)
         * blended over them, the triangles farthest first */
        int *order = malloc(sizeof(int) * (size_t)M->ntri); float *tz = malloc(sizeof(float) * (size_t)M->ntri);
        if (!order || !tz) { free(order); free(tz); continue; }
        for (int t = 0; t < M->ntri; t++) {
            float q[3], v[3], zs = 0; for (int k = 0; k < 3; k++) { for (int j = 0; j < 3; j++) v[j] = M->tri[t].v[k].p[j] + Pp->off[j]; rv(R, v, q); zs += q[2]; }
            order[t] = t; tz[t] = zs;
        }
        for (int i = 1; i < M->ntri; i++) { int v = order[i]; int j = i - 1; while (j >= 0 && tz[order[j]] > tz[v]) { order[j + 1] = order[j]; j--; } order[j + 1] = v; }
        for (int pass = 0; pass < 2; pass++)
        for (int ti = 0; ti < M->ntri; ti++) {
            int t = pass ? order[ti] : ti;
            const Tri *tr = &M->tri[t];
            int mi = tr->mat < M->nmat ? tr->mat : -1;
            if (!mat_shown(Pp, mi)) continue;
            if (pass && !(mi >= 0 && mi < 16 && Pp->seethru[mi])) continue;   /* (nothing see-through in it) */
            float dif[3] = {1, 1, 1}, amb[3] = {0.5f, 0.5f, 0.5f}, emi[3] = {0, 0, 0};
            if (mi >= 0) { c555((u16)M->mat[mi].diffamb, dif); c555((u16)(M->mat[mi].diffamb >> 16), amb); c555((u16)(M->mat[mi].specemi >> 16), emi); }
            const Img *tx = mi >= 0 && Pp->tex[mi].px ? &Pp->tex[mi] : NULL;
            int toon = mi >= 0 && ((M->mat[mi].polyattr >> 4) & 3) == 2 && !modulate;
            float X[3], Y[3], Z[3], N[3][3];
            for (int k = 0; k < 3; k++) {
                float q[3], v[3]; for (int j = 0; j < 3; j++) v[j] = tr->v[k].p[j] + Pp->off[j];
                rv(R, v, q); X[k] = SW / 2.0f + (q[0] - c[0]) * sc; Y[k] = SH / 2.0f - (q[1] - c[1]) * sc; Z[k] = q[2]; rv(R, tr->v[k].n, N[k]); }
            float den = (Y[1] - Y[2]) * (X[0] - X[2]) + (X[2] - X[1]) * (Y[0] - Y[2]);
            if (fabsf(den) < 1e-9f) continue;
            const float id = 1.0f / den, a0 = (Y[1] - Y[2]) * id, b0 = (X[2] - X[1]) * id, a1 = (Y[2] - Y[0]) * id, b1 = (X[0] - X[2]) * id;
            int x0 = (int)floorf(fminf(X[0], fminf(X[1], X[2]))), x1 = (int)ceilf(fmaxf(X[0], fmaxf(X[1], X[2])));
            int y0 = (int)floorf(fminf(Y[0], fminf(Y[1], Y[2]))), y1 = (int)ceilf(fmaxf(Y[0], fmaxf(Y[1], Y[2])));
            if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > SW - 1) x1 = SW - 1; if (y1 > SH - 1) y1 = SH - 1;
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++) {
                    float px = x + 0.5f, py = y + 0.5f;
                    float w0 = a0 * (px - X[2]) + b0 * (py - Y[2]);
                    float w1 = a1 * (px - X[2]) + b1 * (py - Y[2]);
                    float w2 = 1 - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    float z = w0 * Z[0] + w1 * Z[1] + w2 * Z[2];
                    size_t at = (size_t)y * SW + x;
                    if (z <= zb[at]) continue;
                    float col[3], a = 1;
                    const float *t4 = NULL;
                    if (tx) {   /* (the texel first: its alpha decides the pass before any lighting is worked out) */
                        float u = w0 * tr->v[0].uv[0] + w1 * tr->v[1].uv[0] + w2 * tr->v[2].uv[0];
                        float v = w0 * tr->v[0].uv[1] + w1 * tr->v[1].uv[1] + w2 * tr->v[2].uv[1];
                        int ui = wrapi((int)floorf(u), tx->w, tx->rep & 1, tx->rep & 4), vi = wrapi((int)floorf(v), tx->h, tx->rep & 2, tx->rep & 8);
                        t4 = &tx->px[(vi * tx->w + ui) * 4];
                        a = t4[3];
                        if (mi == 0 && Pp->glass < 1 && a > 0.5f) a = Pp->glass;
                    }
                    if (pass == 0 ? a < 0.97f : (a >= 0.97f || a < 0.03f)) continue;
                    float nn[3]; for (int j = 0; j < 3; j++) nn[j] = w0 * N[0][j] + w1 * N[1][j] + w2 * N[2][j];
                    float nl = sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]); if (nl > 1e-6f) for (int j = 0; j < 3; j++) nn[j] /= nl;
                    float ndl = -(nn[0] * L[0] + nn[1] * L[1] + nn[2] * L[2]); if (ndl < 0) ndl = 0;
                    float sp = -(nn[0] * H3[0] + nn[1] * H3[1] + nn[2] * H3[2]);
                    if (sp > 0) { float s2 = sp * sp, s4 = s2 * s2, s8 = s4 * s4; sp = s8 * s8 * s8 * 0.35f; } else sp = 0;   /* (sp^24) */
                    if (toon) {   /* (toon / highlight shading, polygon mode 2: the DS looks the lit red level up in the game's
                                   * toon table, where the models' half-grey diffuse (0x3DEF) is full light; so shade relative to it) */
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
                    if (Pp->sil) { int own = Pp->silc[0] + Pp->silc[1] + Pp->silc[2] > 0;
                                   col[0] = own ? Pp->silc[0] : 0.09f; col[1] = own ? Pp->silc[1] : 0.05f; col[2] = own ? Pp->silc[2] : 0.03f; sp = 0; }   /* (a part not owned: the DS's silhouette) */
                    float *o = &im[at * 4];
                    if (pass == 0) {
                        zb[at] = z;
                        for (int j = 0; j < 3; j++) { float s = col[j] + sp; o[j] = s > 1 ? 1 : s; }
                        o[3] = 1;
                        if (idb) idb[at] = (u8)(p + 1);
                    } else {
                        for (int j = 0; j < 3; j++) { float s = col[j] + sp * 2; if (s > 1) s = 1; o[j] = o[3] > 0 ? o[j] * (1 - a) + s * a : s; }
                        o[3] = o[3] + a * (1 - o[3]);
                    }
                }
        }
        free(order); free(tz);
    }
    double tp2 = host_seconds();
    {   /* the outline: a dark ring round the silhouette */
        int r = outline < 0 ? (int)lroundf(SS * size / 128.0f * 1.6f) : SS * outline; if (r < 1) r = 1;
        /* (a pixel gets the ring when a covered pixel lies within r of it, dx^2 + dy^2 <= r^2; found in two passes: each
         * row's distance to its nearest covered pixel, then up and down the column. The same ring as testing the whole
         * disc round every pixel, which grew with the picture: ~1 s for an enlarged icon) */
        u8 *al = malloc((size_t)SW * SH); u16 *hd = malloc((size_t)SW * SH * sizeof(u16));
        if (al && hd) {
            u16 far = (u16)(r + 1);
            for (size_t i = 0; i < (size_t)SW * SH; i++) al[i] = im[i * 4 + 3] > 0;
            for (int y = 0; y < SH; y++) {
                u16 *h = hd + (size_t)y * SW; const u8 *a = al + (size_t)y * SW; int d = far;
                for (int x = 0; x < SW; x++) { d = a[x] ? 0 : d < far ? d + 1 : far; h[x] = (u16)d; }
                d = far;
                for (int x = SW - 1; x >= 0; x--) { d = a[x] ? 0 : d < far ? d + 1 : far; if (d < h[x]) h[x] = (u16)d; }
            }
            for (int y = 0; y < SH; y++)
                for (int x = 0; x < SW; x++) {
                    if (al[(size_t)y * SW + x]) continue;
                    int hit = 0;
                    for (int dy = -r; dy <= r && !hit; dy++) {
                        int yy = y + dy; if (yy < 0 || yy >= SH) continue;
                        int dx = hd[(size_t)yy * SW + x]; if (dx <= r && dx * dx + dy * dy <= r * r) hit = 1;
                    }
                    if (hit) { float *o = &im[((size_t)y * SW + x) * 4]; o[0] = 0.12f; o[1] = 0.09f; o[2] = 0.07f; o[3] = 1; }
                }
        }
        free(al); free(hd);
    }
    for (int y = 0; y < H; y++)   /* shrunk: each pixel the mean of SS x SS (colour weighted by coverage) */
        for (int x = 0; x < W; x++) {
            float s[4] = {0, 0, 0, 0};
            for (int j = 0; j < SS; j++) for (int i = 0; i < SS; i++) { const float *o = &im[(((size_t)y * SS + j) * SW + x * SS + i) * 4]; for (int k = 0; k < 3; k++) s[k] += o[k] * o[3]; s[3] += o[3]; }
            if (s[3] <= 0) continue;
            u32 A = (u32)lroundf(s[3] / (SS * SS) * 255);
            u32 Rr = (u32)lroundf(s[0] / s[3] * 255), G = (u32)lroundf(s[1] / s[3] * 255), B = (u32)lroundf(s[2] / s[3] * 255);
            out[(size_t)y * W + x] = A << 24 | Rr << 16 | G << 8 | B;
        }
    if (idb) {   /* the chosen piece's halo: its cover at the picture's size, spread and softened, gold under the picture */
        float *m = calloc((size_t)W * H, sizeof(float)), *t = calloc((size_t)W * H, sizeof(float));
        if (m && t) {
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                int n = 0; for (int j = 0; j < SS; j++) for (int i = 0; i < SS; i++) n += idb[((size_t)y * SS + j) * SW + x * SS + i] == glow + 1;
                m[(size_t)y * W + x] = (float)n / (SS * SS); }
            int rad = W / 160 + 3;
            for (int it = 0; it < 3; it++) {   /* (three box passes: near a gaussian) */
                for (int y = 0; y < H; y++) { float acc = 0; int cnt = 0;
                    for (int x = -rad; x < W + rad; x++) {
                        if (x + rad < W) { acc += m[(size_t)y * W + x + rad]; cnt++; }
                        if (x - rad - 1 >= 0) { acc -= m[(size_t)y * W + x - rad - 1]; cnt--; }
                        if (x >= 0 && x < W) t[(size_t)y * W + x] = acc / (2 * rad + 1); } }
                for (int x = 0; x < W; x++) { float acc = 0;
                    for (int y = -rad; y < H + rad; y++) {
                        if (y + rad < H) acc += t[(size_t)(y + rad) * W + x];
                        if (y - rad - 1 >= 0) acc -= t[(size_t)(y - rad - 1) * W + x];
                        if (y >= 0 && y < H) m[(size_t)y * W + x] = acc / (2 * rad + 1); } }
            }
            for (size_t i = 0; i < (size_t)W * H; i++) {
                float g = m[i] * 3.2f; if (g > 1) g = 1; if (g <= 0) continue;
                u32 o = out[i]; float oa = (o >> 24) / 255.0f, ga = g * (1 - oa), A = oa + ga; if (A <= 0) continue;
                float gc[3] = {1.0f, 0.84f, 0.35f}, oc[3] = {((o >> 16) & 255) / 255.0f, ((o >> 8) & 255) / 255.0f, (o & 255) / 255.0f}, rc[3];
                for (int j = 0; j < 3; j++) rc[j] = (oc[j] * oa + gc[j] * ga) / A;
                out[i] = (u32)lroundf(A * 255) << 24 | (u32)lroundf(rc[0] * 255) << 16 | (u32)lroundf(rc[1] * 255) << 8 | (u32)lroundf(rc[2] * 255);
            }
        }
        free(m); free(t);
    }
    if (getenv("PH_ICONPHASE")) fprintf(stderr, "[iconphase] %d pieces %dx%d draw %.1f rest %.1f\n", np, W, H, (tp2 - tp1) * 1e3, (host_seconds() - tp2) * 1e3);
    free(zb); free(im); free(idb);
    return out;
}
/* one model drawn into size x size pixels (0xAARRGGBB, straight alpha); NULL if it can't be read */
static u32 *draw_model_ex(const char *name, int size, float yaw, float pitch, float roll, float fit, int spin_fix) {
    Piece P;
    if (!piece_load(&P, name)) return NULL;
    u32 *out = draw_scene(&P, 1, size, size, yaw, pitch, roll, fit, spin_fix, NULL, -1, -1);
    piece_free(&P);
    return out;
}

/* ------------------------------------------------------------ the icons kept */
#include <pthread.h>
typedef struct { char name[24]; int size; u32 *px; int failed; u64 used; } Kept;
static Kept g_kept[192]; static int g_nkept; static u64 g_kept_clock;
static u32 *draw_model(const char *name, int size, float yaw, float pitch, float roll, float fit) { return draw_model_ex(name, size, yaw, pitch, roll, fit, 0); }
static void icon_size_norm(int *size) {
    if (*size < 16) *size = 16; if (*size > 256) *size = 256;
    *size = (*size + 15) & ~15;   /* (sizes in steps: a window resized a little keeps its pictures) */
}
static Kept *kept_find(const char *model, int size) {
    for (int i = 0; i < g_nkept; i++) if (g_kept[i].size == size && !strcmp(g_kept[i].name, model)) { g_kept[i].used = ++g_kept_clock; return &g_kept[i]; }
    return NULL;
}
static Kept *kept_add(const char *model, int size, u32 *px) {   /* (the least recently used goes when full) */
    Kept *k;
    if (g_nkept < (int)(sizeof g_kept / sizeof g_kept[0])) k = &g_kept[g_nkept++];
    else { k = &g_kept[0]; for (int i = 1; i < g_nkept; i++) if (g_kept[i].used < k->used) k = &g_kept[i]; free(k->px); }
    memset(k, 0, sizeof *k);
    snprintf(k->name, sizeof k->name, "%s", model); k->size = size; k->px = px; k->failed = !px; k->used = ++g_kept_clock;
    return k;
}

/* Still pictures drawn in the background (2026-12-21, playtest: the train boards stuttered). A board that will want
 * pictures it hasn't shown yet (another kind's cars on Alfonzo's tray, Linebeck's other parts) asks for them ahead with
 * itemicon_prefetch; two worker threads draw them, and the finished ones join the kept pictures the next time the
 * main thread asks for any (only the main thread changes the kept list, so a picture it is drawing is never freed
 * under it). Drawn on the main thread, each was 5-20 ms, so a new kind of car (8 pictures) froze the board for
 * 60-140 ms. itemicon_get still draws what it needs now (taking it out of the queue, or waiting for the worker that
 * has it); itemicon_get_ready never waits: NULL until the picture is there. */
typedef struct { char name[24]; int size, state; float yaw, pitch, roll, fit; u32 *px; u64 seq; } StillJob;   /* state: 0 free, 1 waiting, 2 drawing, 3 done */
static StillJob g_sj[128]; static u64 g_sj_seq; static int g_sj_started;
static u32 g_icon_gen;   /* (counts pictures finished in the background: a board kept while waiting for one is drawn again;
                           * raised by two workers under different locks: atomic) */
u32 itemicon_generation(void) { return __atomic_load_n(&g_icon_gen, __ATOMIC_ACQUIRE); }
static pthread_mutex_t g_sjmx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_sjcv = PTHREAD_COND_INITIALIZER, g_sjdone = PTHREAD_COND_INITIALIZER;
static void *still_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_sjmx);
        StillJob *J = NULL;
        for (;;) {
            for (int i = 0; i < 128; i++) if (g_sj[i].state == 1 && (!J || g_sj[i].seq < J->seq)) J = &g_sj[i];
            if (J) break;
            pthread_cond_wait(&g_sjcv, &g_sjmx);
        }
        J->state = 2;
        StillJob c = *J;
        pthread_mutex_unlock(&g_sjmx);
        double t0 = host_seconds();
        u32 *px = draw_model(c.name, c.size, c.yaw, c.pitch, c.roll, c.fit);
        if (getenv("PH_ICONLOG")) fprintf(stderr, "[icon] %s at %d: %s in %.1f ms (background)\n", c.name, c.size, px ? "drawn" : "not drawn", (host_seconds() - t0) * 1e3);
        pthread_mutex_lock(&g_sjmx);
        J->px = px; J->state = 3; __atomic_add_fetch(&g_icon_gen, 1, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&g_sjdone);
        pthread_mutex_unlock(&g_sjmx);
    }
    return NULL;
}
static void still_adopt(void) {   /* (main thread) the finished pictures into the kept list */
    pthread_mutex_lock(&g_sjmx);
    for (int i = 0; i < 128; i++) {
        StillJob *J = &g_sj[i];
        if (J->state != 3) continue;
        if (!kept_find(J->name, J->size)) kept_add(J->name, J->size, J->px); else free(J->px);
        J->px = NULL; J->state = 0;
    }
    pthread_mutex_unlock(&g_sjmx);
}
static StillJob *still_job(const char *model, int size) {   /* (under the lock) */
    for (int i = 0; i < 128; i++) if (g_sj[i].state && g_sj[i].size == size && !strcmp(g_sj[i].name, model)) return &g_sj[i];
    return NULL;
}
void itemicon_prefetch(const char *model, int size, float yaw, float pitch, float roll, float fit) {
    icon_size_norm(&size);
    if (kept_find(model, size)) return;
    pthread_mutex_lock(&g_sjmx);
    if (!still_job(model, size))
        for (int i = 0; i < 128; i++)
            if (!g_sj[i].state) {
                StillJob *J = &g_sj[i];
                memset(J, 0, sizeof *J); snprintf(J->name, sizeof J->name, "%s", model);
                J->size = size; J->yaw = yaw; J->pitch = pitch; J->roll = roll; J->fit = fit; J->seq = ++g_sj_seq; J->state = 1;
                pthread_cond_broadcast(&g_sjcv);
                break;
            }
    if (!g_sj_started) {   /* (two threads, as the turning pictures' workers) */
        pthread_t th;
        g_sj_started = pthread_create(&th, NULL, still_worker, NULL) == 0 ? 1 : -1;
        if (g_sj_started == 1) pthread_create(&th, NULL, still_worker, NULL);
    }
    pthread_mutex_unlock(&g_sjmx);
}
const u32 *itemicon_get_ready(const char *model, int size, float yaw, float pitch, float roll, float fit) {
    icon_size_norm(&size);
    still_adopt();
    Kept *k = kept_find(model, size);
    if (k) return k->failed ? NULL : k->px;
    itemicon_prefetch(model, size, yaw, pitch, roll, fit);
    return NULL;
}
/* (a picture already tried that couldn't be drawn: the boards don't wait for it) */
int itemicon_failed(const char *model, int size) { icon_size_norm(&size); Kept *k = kept_find(model, size); return k && k->failed; }
const u32 *itemicon_get(const char *model, int size, float yaw, float pitch, float roll, float fit) {
    icon_size_norm(&size);
    still_adopt();
    Kept *k = kept_find(model, size);
    if (k) return k->failed ? NULL : k->px;
    {   /* (asked for ahead: still waiting, drawn here instead; being drawn, waited for) */
        pthread_mutex_lock(&g_sjmx);
        StillJob *J = still_job(model, size);
        if (J && J->state == 1) J->state = 0;
        else if (J) {
            while (J->state == 2) pthread_cond_wait(&g_sjdone, &g_sjmx);
            if (J->state == 3) { k = kept_add(model, size, J->px); J->px = NULL; J->state = 0; }
        }
        pthread_mutex_unlock(&g_sjmx);
        if (k) return k->failed ? NULL : k->px;
    }
    double t0 = host_seconds();
    u32 *px = draw_model(model, size, yaw, pitch, roll, fit);
    k = kept_add(model, size, px);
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
/* ------------------------------------------------------------ whole trains (Spirit Tracks' train boards) */
/* A train's four cars (engine, cannon, passenger car, freight car) drawn together from their part models, in a row along
 * the track as the game couples them (each part sits at its own origin, front +z, wheels at y 0), into a w x h picture at
 * one fixed scale and place for every combination, so a car swapped on the board stays where it was. `sty`: each car's
 * style (0-7, -1 none), `sil`: a bit per car drawn as a silhouette, `glow`: a car with a gold halo (-1 none). Drawn by a
 * worker thread (~0.2 s): until the picture asked for is done, the last one drawn for that size is returned and *ready
 * is 0. Four are kept. NULL before any is drawn. */
static const char *const k_tkind[4] = {"loco", "cann", "pass", "flat"};
static const char *const k_tsty[8] = {"lord", "wood", "iron", "bone", "euro", "fest", "cute", "gold"};
typedef struct { u32 key; int w, h; float yaw, pitch; u32 *px; int failed; u64 used; } TrainPic;
static TrainPic g_tpic[4]; static u64 g_tclock;
static u32 g_twant_key; static int g_twant_w, g_twant_h, g_twant = 0, g_tstarted; static float g_twant_yaw, g_twant_pitch;
static pthread_mutex_t g_tmx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_tcv = PTHREAD_COND_INITIALIZER;
static u32 *draw_train(u32 key, int w, int h, float yaw, float pitch) {
    Piece P[4]; int np = 0, glow = -1; float tail = 0, front = 0;
    for (int k = 0; k < 4; k++) {
        int s = (int)((key >> (4 * k)) & 15);
        if (s > 7) continue;
        char nm[24]; snprintf(nm, sizeof nm, "train:%s_%s", k_tkind[k], k_tsty[s]);
        if (!piece_load(&P[np], nm)) { for (int i = 0; i < np; i++) piece_free(&P[i]); return NULL; }
        Piece *p = &P[np];
        if (!np) { p->off[2] = 0; front = p->hi[2]; tail = p->lo[2]; }
        else { p->off[2] = tail - 0.03f - p->hi[2]; tail = p->off[2] + p->lo[2]; }
        p->sil = (int)((key >> (16 + k)) & 1);
        if ((int)((key >> 20) & 7) == k + 1) glow = np;
        np++;
    }
    (void)front;
    /* (the box every train is framed by: from the longest engine's nose back past the longest set of cars) */
    static const float box[6] = {-0.12f, 0.02f, -1.08f, 0.12f, 0.42f, 0.63f};
    u32 *px = np ? draw_scene(P, np, w, h, yaw, pitch, 0, 0.94f, 0, box, 2, glow) : NULL;
    for (int i = 0; i < np; i++) piece_free(&P[i]);
    return px;
}
static const u32 *g_tlent;   /* the picture itemicon_train last handed out (under g_tmx) */
static u32 *g_tfree[4]; static int g_ntfree;   /* pictures the worker replaced while lent: freed by the main thread */
static void *train_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_tmx);
        while (!g_twant) pthread_cond_wait(&g_tcv, &g_tmx);
        u32 key = g_twant_key; int w = g_twant_w, h = g_twant_h; float yaw = g_twant_yaw, pitch = g_twant_pitch; g_twant = 0;
        pthread_mutex_unlock(&g_tmx);
        double t0 = host_seconds();
        u32 *px = draw_train(key, w, h, yaw, pitch);
        if (getenv("PH_ICONLOG")) fprintf(stderr, "[icon] train %05x %dx%d in %.1f ms\n", key, w, h, (host_seconds() - t0) * 1e3);
        pthread_mutex_lock(&g_tmx);
        TrainPic *T = &g_tpic[0];
        for (int i = 1; i < 4; i++) if (g_tpic[i].used < T->used) T = &g_tpic[i];
        /* (the picture last handed to the board may be being drawn on the main thread right now (a train of the same
         * size shown while this one was drawn): it is freed there, at the next ask, not here. Review 2026-12-21) */
        if (T->px && T->px == g_tlent && g_ntfree < 4) g_tfree[g_ntfree++] = T->px;
        else free(T->px);
        T->key = key; T->w = w; T->h = h; T->yaw = yaw; T->pitch = pitch; T->px = px; T->failed = !px; T->used = ++g_tclock;
        __atomic_add_fetch(&g_icon_gen, 1, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g_tmx);
    }
    return NULL;
}
const u32 *itemicon_train(const int sty[4], int sil, int glow, int w, int h, float yaw, float pitch, int *ready) {
    if (w < 32) w = 32; if (h < 16) h = 16; if (w > 1600) w = 1600; if (h > 900) h = 900;
    w = (w + 7) & ~7; h = (h + 7) & ~7;   /* (sizes in steps: a window resized a little keeps its pictures) */
    u32 key = 0;
    for (int k = 0; k < 4; k++) key |= (u32)(sty[k] >= 0 && sty[k] < 8 ? sty[k] : 15) << (4 * k);
    key |= (u32)(sil & 15) << 16 | (u32)(glow >= 0 && glow < 4 ? glow + 1 : 0) << 20;
    const u32 *best = NULL; u64 bu = 0; int hit = 0;
    pthread_mutex_lock(&g_tmx);
    for (int i = 0; i < g_ntfree; i++) free(g_tfree[i]);   /* (the last one lent has been drawn by now) */
    g_ntfree = 0;
    for (int i = 0; i < 4; i++) {
        TrainPic *T = &g_tpic[i];
        if (!T->px || T->w != w || T->h != h || T->yaw != yaw || T->pitch != pitch) continue;
        if (T->key == key) { best = T->px; hit = 1; T->used = ++g_tclock; break; }
        if (T->used > bu) { bu = T->used; best = T->px; }
    }
    int failed = 0;
    for (int i = 0; i < 4; i++) if (g_tpic[i].key == key && g_tpic[i].w == w && g_tpic[i].h == h && g_tpic[i].failed) failed = 1;
    if (!hit && !failed && !(g_twant && g_twant_key == key && g_twant_w == w && g_twant_h == h)) {
        g_twant_key = key; g_twant_w = w; g_twant_h = h; g_twant_yaw = yaw; g_twant_pitch = pitch; g_twant = 1;
        pthread_cond_broadcast(&g_tcv);
    }
    if (!g_tstarted) { pthread_t th; g_tstarted = pthread_create(&th, NULL, train_worker, NULL) == 0 ? 1 : -1; }
    /* (a train that couldn't be drawn (no memory for a very large one): nothing, and done; showing another train and
     * waiting for this one kept the board redrawing every 30 frames for good. Review 2026-12-21) */
    if (!hit && failed) { best = NULL; hit = 1; }
    g_tlent = best;
    pthread_mutex_unlock(&g_tmx);
    if (ready) *ready = hit;
    return best;
}
/* the picture's real size for a requested one (the steps above) */
void itemicon_train_size(int *w, int *h) {
    if (*w < 32) *w = 32; if (*h < 16) *h = 16; if (*w > 1600) *w = 1600; if (*h > 900) *h = 900;
    *w = (*w + 7) & ~7; *h = (*h + 7) & ~7;
}
int itemicon_size_of(const u32 *px) { for (int i = 0; i < g_nkept; i++) if (g_kept[i].px == px) return g_kept[i].size; return 0; }
int g_item_icons;
