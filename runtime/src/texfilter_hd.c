/* "HD" enlargement for the game's pictures: textures of the 3D (texfilter.c) and, through
 * single.c, the 2D layers (text boxes, menus, the HUD). Written for this port (GPL-2.0-or-later
 * like the rest of it); no other scaler's code is used.
 *
 * The DS's art is drawn with few colours: areas of one colour, outlines, and dither patterns
 * between two shades. Enlarged, those should become smooth shapes with clean edges, not blurs
 * and not bigger squares. So each new pixel is chosen by a vote of the 4 x 4 texels around it:
 *
 *   1. Each texel's vote is a smooth bell (the cubic B-spline) of its distance from the new
 *      pixel.
 *   2. A colour's support is its own votes plus those of colours alike it (how alike falls
 *      from 1 for equal to 0 at a set colour difference; see-through and visible are never
 *      alike). The colour with the most support wins: where two areas meet, the border runs
 *      where their support is equal, which rounds the DS's staircase into a curve.
 *   3. The pixel takes the winner blended with the colours alike it, by their votes, so
 *      gradients stay gradients and a flat area stays exactly its colour.
 *   4. Near a border each pixel is the mean of 2 x 2 such samples, which smooths the new
 *      edges' steps (inside an area two samples show there is no border to smooth).
 *
 * Fine details one texel wide lose their votes and fade into the area around them (a dot of
 * an eye, a thin line); that is the same as in the remasters this follows, and the price of
 * the rounder shapes.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "texfilter.h"

/* the vote of a texel at distance t (in texels): the cubic B-spline (sums to 1 over the 4) */
static inline float bell(float t) {
    t = fabsf(t);
    if (t < 1.0f) return (4.0f - 6.0f * t * t + 3.0f * t * t * t) * (1.0f / 6.0f);
    if (t < 2.0f) { float u = 2.0f - t; return u * u * u * (1.0f / 6.0f); }
    return 0.0f;
}

/* how alike two colours are (ARGB 8 bits each), 1 (equal) .. 0 (as different as the tolerance
 * or more); a see-through and a visible texel are never alike */
static float g_hd_tol = 26.0f;
void texhd_set_tolerance(int t) { g_hd_tol = (float)t; }
static inline float alike(uint32_t a, uint32_t b) {
    int aa = (int)(a >> 24), ba = (int)(b >> 24);
    if ((aa < 128) != (ba < 128)) return 0.0f;
    if (aa < 128) return 1.0f;   /* (see-through texels are alike, whatever their hidden colour) */
    int dr = abs((int)((a >> 16) & 255) - (int)((b >> 16) & 255));
    int dg = abs((int)((a >> 8) & 255) - (int)((b >> 8) & 255));
    int db = abs((int)(a & 255) - (int)(b & 255));
    float d = (float)(2 * dr + 3 * dg + db) / 6.0f + (float)abs(aa - ba) / 2.0f;
    return d >= g_hd_tol ? 0.0f : 1.0f - d / g_hd_tol;
}

static inline int wrapi(int v, int n, int wrap, int mirror) {
    if (v >= 0 && v < n) return v;
    if (!wrap) return v < 0 ? 0 : n - 1;
    if (mirror) { int p = 2 * n; v %= p; if (v < 0) v += p; return v < n ? v : p - 1 - v; }
    v %= n; return v < 0 ? v + n : v;
}

/* src: w x h ARGB; dst: (w*k) x (h*k) ARGB. flags: TEXHD_WRAP_X / _Y (the texture repeats, so
 * the votes at an edge come from the other side), TEXHD_MIRROR_X / _Y (it repeats flipped). */
void texhd_scale(const uint32_t *src, int w, int h, int k, int flags, uint32_t *dst) {
    texhd_scale_rect(src, w, h, k, flags, 0, 0, w, h, dst, w * k);
}

/* Only the texels rx, ry, rw, rh of src (the votes still come from around them): written to
 * dst at (rx * k, ry * k), dst being stride pixels wide. Safe on several threads at once. */
void texhd_scale_rect(const uint32_t *src, int w, int h, int k, int flags, int rx, int ry, int rw, int rh, uint32_t *dst, int stride) {
    if (k < 1 || w <= 0 || h <= 0 || rw <= 0 || rh <= 0) return;
    enum { S = 2 };   /* samples per pixel, each way */
    int W = rw * k, H = rh * k, NS = W * S, MS = H * S;
    /* per sample column / row: the 4 texels' cell and their votes */
    int *cx = malloc(sizeof(int) * (size_t)NS), *cy = malloc(sizeof(int) * (size_t)MS);
    float *wv = malloc(sizeof(float) * 4 * (size_t)NS), *hv = malloc(sizeof(float) * 4 * (size_t)MS);
    if (!cx || !wv || !cy || !hv) { free(cx); free(wv); free(cy); free(hv); return; }
    for (int pass = 0; pass < 2; pass++) {
        int n = pass ? MS : NS, o = pass ? ry : rx; int *ci = pass ? cy : cx; float *wt = pass ? hv : wv;
        for (int s = 0; s < n; s++) {
            /* the pixel's cell is fixed by its centre, so its 2 x 2 samples share one set of colours */
            float uc = ((float)(s / S) + 0.5f) / (float)k - 0.5f, u = ((float)s + 0.5f) / (float)(k * S) - 0.5f;
            int i = (int)floorf(uc); float f = u - (float)i, sum = 0;
            ci[s] = i + o;
            for (int j = 0; j < 4; j++) sum += wt[s * 4 + j] = bell(f - (float)(j - 1));
            for (int j = 0; j < 4; j++) wt[s * 4 + j] /= sum;
        }
    }
    int m = 0;
    int idx[16]; float col[16][4], sim[16][16]; uint32_t dc[16];
    /* cell by cell (the runs of pixels whose 4 x 4 texels are the same), so each cell's colours
     * are sorted out once */
    for (int oy0 = 0; oy0 < H; ) {
        int iy = cy[oy0 * S], oy1 = oy0 + 1;
        while (oy1 < H && cy[oy1 * S] == iy) oy1++;
        for (int ox0 = 0; ox0 < W; ) {
            int ix = cx[ox0 * S], ox1 = ox0 + 1;
            while (ox1 < W && cx[ox1 * S] == ix) ox1++;
            m = 0;
            for (int t = 0; t < 16; t++) {
                int xx = wrapi(ix - 1 + (t & 3), w, flags & TEXHD_WRAP_X, flags & TEXHD_MIRROR_X);
                int yy = wrapi(iy - 1 + (t >> 2), h, flags & TEXHD_WRAP_Y, flags & TEXHD_MIRROR_Y);
                uint32_t c = src[yy * w + xx];
                int g = 0;
                while (g < m && dc[g] != c) g++;
                if (g == m) {
                    dc[m] = c;
                    col[m][0] = (float)((c >> 16) & 255); col[m][1] = (float)((c >> 8) & 255);
                    col[m][2] = (float)(c & 255); col[m][3] = (float)(c >> 24);
                    m++;
                }
                idx[t] = g;
            }
            if (m == 1) {   /* (all one colour around: nothing to decide) */
                for (int oy = oy0; oy < oy1; oy++) { uint32_t *orow = &dst[(size_t)(ry * k + oy) * stride + (size_t)rx * k]; for (int ox = ox0; ox < ox1; ox++) orow[ox] = dc[0]; }
                ox0 = ox1; continue;
            }
            for (int i = 0; i < m; i++)
                for (int j = i; j < m; j++) sim[i][j] = sim[j][i] = i == j ? 1.0f : alike(dc[i], dc[j]);
            for (int oy = oy0; oy < oy1; oy++) {
            uint32_t *orow = &dst[(size_t)(ry * k + oy) * stride + (size_t)rx * k];
            for (int ox = ox0; ox < ox1; ox++) {
            /* two samples on a diagonal first; where both pick the same colour clearly, the
             * pixel is inside an area and the other two would add nothing */
            float acc[4] = { 0, 0, 0, 0 }, plain[3] = { 0, 0, 0 }; int ns = 0, b0 = -1, clear = 1;
            static const int order[4][2] = { { 0, 0 }, { 1, 1 }, { 1, 0 }, { 0, 1 } };
            for (int q = 0; q < S * S; q++) {
                if (q == 2 && clear) break;
                int sx = order[q][0], sy = order[q][1];
                const float *a = &wv[(ox * S + sx) * 4], *b = &hv[(oy * S + sy) * 4];
                float cw[16] = { 0 };
                for (int t = 0; t < 16; t++) cw[idx[t]] += a[t & 3] * b[t >> 2];
                /* each colour's support: its own votes and those of colours alike it */
                int best = 0; float bs = -1, second = 0;
                for (int i = 0; i < m; i++) {
                    float sc = 0;
                    for (int j = 0; j < m; j++) sc += cw[j] * sim[i][j];
                    if (sc > bs) { second = bs; bs = sc; best = i; } else if (sc > second) second = sc;
                }
                if (q == 0) b0 = best;
                if (best != b0 || bs - second < 0.3f) clear = 0;
                /* the winner, blended with the colours alike it (gradients stay smooth) */
                float c[4] = { 0, 0, 0, 0 }, n = 0;
                for (int j = 0; j < m; j++) {
                    float wq = cw[j] * sim[best][j];
                    if (wq <= 0) continue;
                    c[0] += wq * col[j][0]; c[1] += wq * col[j][1]; c[2] += wq * col[j][2]; c[3] += wq * col[j][3]; n += wq;
                }
                if (n <= 0) { for (int i = 0; i < 4; i++) c[i] = col[best][i]; n = 1; }
                /* samples are mixed by their opacity: a see-through one's hidden colour (often
                 * black) doesn't darken an outline it shares a pixel with */
                float al = c[3] / n;
                acc[0] += c[0] / n * al; acc[1] += c[1] / n * al; acc[2] += c[2] / n * al; acc[3] += al;
                plain[0] += c[0] / n; plain[1] += c[1] / n; plain[2] += c[2] / n;
                ns++;
            }
            uint32_t r, g, bb, al;
            if (acc[3] > 0.5f) {
                r = (uint32_t)(acc[0] / acc[3] + 0.5f); g = (uint32_t)(acc[1] / acc[3] + 0.5f); bb = (uint32_t)(acc[2] / acc[3] + 0.5f);
            } else {
                r = (uint32_t)(plain[0] / ns + 0.5f); g = (uint32_t)(plain[1] / ns + 0.5f); bb = (uint32_t)(plain[2] / ns + 0.5f);
            }
            al = (uint32_t)(acc[3] / ns + 0.5f);
            if (r > 255) r = 255; if (g > 255) g = 255; if (bb > 255) bb = 255; if (al > 255) al = 255;
            orow[ox] = (al << 24) | (r << 16) | (g << 8) | bb;
            }
            }
            ox0 = ox1;
        }
        oy0 = oy1;
    }
    free(cx); free(wv); free(cy); free(hv);
}

/* ---- "Crisp": an enlargement for text and line art (the 2D filter's style 3, the port's own font). Written for the
 * port. Each new pixel is worked out from the 4 x 4 texels around it: a smooth estimate (half Catmull-Rom, half cubic
 * B-spline, so a glyph's stairs don't wobble) of how far it lies between the darkest and the lightest of the 3 x 3
 * texels nearest it; where those two differ enough (an edge), that position goes through a steep curve and the pixel
 * takes the dark or the light colour, with a soft step about a new pixel wide: the edge falls where the DS's anti-
 * aliased edge put it, now as a clean curve. Flat areas and gentle gradients keep the smooth estimate. See-through texels
 * take the colour of the visible ones beside them first, and the alpha is sharpened the same way, so a sprite's outline
 * is clean too. Compared against the "remastered" video's text: the same letters, as crisp. */
static inline float cr_cubic(float t) { const float a = -0.5f; t = fabsf(t); return t < 1 ? (a + 2) * t * t * t - (a + 3) * t * t + 1 : t < 2 ? a * t * t * t - 5 * a * t * t + 8 * a * t - 4 * a : 0; }
static inline float cr_bspl(float t) { t = fabsf(t); return t < 1 ? (4 - 6 * t * t + 3 * t * t * t) / 6 : t < 2 ? (2 - t) * (2 - t) * (2 - t) / 6 : 0; }
static inline float cr_lum(const float *c) { return c[0] * 0.30f + c[1] * 0.59f + c[2] * 0.11f; }
void texcrisp_scale_rect(const uint32_t *src, int w, int h, int k, int rx, int ry, int rw, int rh, uint32_t *dst, int stride) {
    /* the texels of the rectangle and 3 around it, as floats, see-through ones coloured from their visible neighbours */
    int bx0 = rx - 3, by0 = ry - 3, bw = rw + 6, bh = rh + 6;
    float *t = malloc((size_t)bw * bh * 4 * sizeof(float));
    if (!t) return;
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
            int sx = bx0 + x, sy = by0 + y;
            sx = sx < 0 ? 0 : sx >= w ? w - 1 : sx; sy = sy < 0 ? 0 : sy >= h ? h - 1 : sy;
            uint32_t c = src[sy * w + sx]; float *q = &t[(y * bw + x) * 4];
            q[0] = ((c >> 16) & 255) / 255.0f; q[1] = ((c >> 8) & 255) / 255.0f; q[2] = (c & 255) / 255.0f; q[3] = (c >> 24) / 255.0f;
        }
    for (int y = 0; y < bh; y++)   /* (bleed: a see-through texel takes the mean colour of its visible neighbours) */
        for (int x = 0; x < bw; x++) {
            float *q = &t[(y * bw + x) * 4];
            if (q[3] >= 0.5f) continue;
            float s[3] = {0, 0, 0}; int n = 0;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                int xx = x + dx, yy = y + dy; if (xx < 0 || yy < 0 || xx >= bw || yy >= bh) continue;
                const float *p = &t[(yy * bw + xx) * 4]; if (p[3] < 0.5f) continue;
                s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; n++;
            }
            if (n) { q[0] = s[0] / n; q[1] = s[1] / n; q[2] = s[2] / n; }
        }
    for (int Y = ry * k; Y < (ry + rh) * k; Y++)
        for (int X = rx * k; X < (rx + rw) * k; X++) {
            float sx = (X + 0.5f) / k - 0.5f, sy = (Y + 0.5f) / k - 0.5f;
            int ix = (int)floorf(sx), iy = (int)floorf(sy); float fx = sx - ix, fy = sy - iy;
            float ac[4] = {0, 0, 0, 0}, ab[4] = {0, 0, 0, 0};
            for (int j = -1; j <= 2; j++) {
                float wcy = cr_cubic(fy - j), wby = cr_bspl(fy - j);
                for (int i = -1; i <= 2; i++) {
                    const float *p = &t[((iy + j - by0) * bw + (ix + i - bx0)) * 4];
                    float wc = wcy * cr_cubic(fx - i), wb = wby * cr_bspl(fx - i);
                    for (int c = 0; c < 4; c++) { ac[c] += p[c] * wc; ab[c] += p[c] * wb; }
                }
            }
            float est[4]; for (int c = 0; c < 4; c++) est[c] = (ac[c] + ab[c]) * 0.5f;
            int nx = (int)floorf(sx + 0.5f), ny = (int)floorf(sy + 0.5f);
            const float *dk = NULL, *lt = NULL; float lmin = 1e9f, lmax = -1e9f, amin = 1e9f, amax = -1e9f;
            for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
                const float *p = &t[((ny + j - by0) * bw + (nx + i - bx0)) * 4];
                float l = cr_lum(p);
                if (l < lmin) { lmin = l; dk = p; } if (l > lmax) { lmax = l; lt = p; }
                if (p[3] < amin) amin = p[3]; if (p[3] > amax) amax = p[3];
            }
            float o[4];
            for (int c = 0; c < 4; c++) { float v = ac[c]; o[c] = v < 0 ? 0 : v > 1 ? 1 : v; }
            float con = lmax - lmin, m = (con - 0.08f) / 0.12f; m = m < 0 ? 0 : m > 1 ? 1 : m;
            if (m > 0) {
                float tt = (cr_lum(est) - lmin) / con; tt = tt < 0 ? 0 : tt > 1 ? 1 : tt;
                float s = (tt - 0.3f) / 0.4f; s = s < 0 ? 0 : s > 1 ? 1 : s; s = s * s * (3 - 2 * s);
                for (int c = 0; c < 3; c++) o[c] = o[c] * (1 - m) + (dk[c] + (lt[c] - dk[c]) * s) * m;
            }
            if (amax - amin > 0.3f) {   /* an outline against what's see-through: the alpha sharpened the same way */
                float tt = (est[3] - amin) / (amax - amin); tt = tt < 0 ? 0 : tt > 1 ? 1 : tt;
                float s = (tt - 0.3f) / 0.4f; s = s < 0 ? 0 : s > 1 ? 1 : s; s = s * s * (3 - 2 * s);
                o[3] = amin + (amax - amin) * s;
            }
            uint32_t A = (uint32_t)(o[3] * 255 + 0.5f), Rr = (uint32_t)(o[0] * 255 + 0.5f), G = (uint32_t)(o[1] * 255 + 0.5f), B = (uint32_t)(o[2] * 255 + 0.5f);
            dst[(size_t)Y * stride + X] = A << 24 | Rr << 16 | G << 8 | B;
        }
    free(t);
}
