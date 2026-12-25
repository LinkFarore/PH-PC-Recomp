/* Frame interpolation for the 3D world (Settings > Display > Frame rate).
 *
 * Phantom Hourglass (and Spirit Tracks) draw their 3D world about 30 times a second: the DS
 * builds a new polygon list every other frame, and the same picture is shown twice. With a
 * higher frame rate chosen, the pictures in between are made here from the two newest lists:
 * each polygon of the newer list is found in the older one (match(): the same model's same
 * polygon by gpu3d.c's identity key, which ignores where the view puts it, following the order
 * the game sent them, then looser keys) and drawn where it was in between. The 2D on top
 * (hearts, map, text) is not changed.
 *
 * The pictures in between come from pictures the game had made already: the 3D is shown a
 * little behind (interp3d_show: about 1.5 of the game's pictures, 1/20 of a second more than the
 * DS), on an even clock fitted to when the game's pictures arrive (it holds some for 3 frames
 * instead of 2; each still moves the world one step), and each picture is the 3D at the moment it
 * reaches the monitor (frontend_present_frac), so the movement keeps an even pace whatever the
 * monitor's rate.
 *
 * Not interpolated: polygons new in the newer list or that moved far (a camera cut, something
 * appearing), polygons clipped differently (corner count changed), and whole pictures when few
 * polygons match (a scene change, two-screen scenes whose lists take turns between the screens).
 * Only for the 3D drawn by the graphics card with the window drawn on the card too.
 *
 * Kept outside the save states (link_order.mk): it holds copies of the newest lists only; a
 * load makes them stale and they are dropped (interp3d_reset from state.c).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "gpu3d_poly.h"
#include "interp3d.h"

int g_frame_rate;   /* the setting: index into k_frame_rates; 0 = as the game draws it */
const int k_frame_rates[FR_COUNT] = {0, 60, 120, 144, 165, 240};
const char *const k_frame_rate_names[FR_COUNT] = {"Off (as the game)", "60", "120", "144", "165", "240"};

typedef struct {
    Poly *p; int n, cap;
    int *sub, *pos;   /* the polygons in the order the game sent them (p is in drawing order): sub[k] = index in p, pos[i] = k */
    GlFrame gf;
    u64 frame;        /* g_frames when it was drawn */
    u32 serial;       /* g_3d_serial it was drawn as */
    u32 loads;        /* g_state_loads then */
    int ok;
} Rec;
static Rec g_rec[2];          /* by output picture: 0 / 1 (gpu3d.c's front / back) */
u32 g_state_loads;            /* state.c: one more each time a state is loaded */
extern u32 g_3d_serial;
extern int g_hd_front, g_hd_back;

/* When each picture is shown. The game moves its world one step per picture, but holds every
 * fifth picture or so for 3 frames instead of 2 (a real DS does the same: about 55 pictures in
 * 120 frames). Timed by the clock, the in-between pictures then slowed to half speed for those 3
 * frames, five times a second: a judder that smooth pictures made plain (ground textures seemed
 * to shimmer). So the 3D is timed in pictures instead: a straight line fitted to when the recent
 * pictures arrived (picture number against frame) gives an even clock, and the picture shown is
 * that clock less a delay g_dly (in pictures) just long enough that the picture it needs has
 * always arrived. Every picture then gets the same share of time, and the world moves at an even
 * pace. */
static Rec g_z;               /* the picture before the shown one (made into the back's buffers before) */
#define HIST 48
static double g_hs[HIST], g_hf[HIST];   /* recent pictures: number (serial) and the frame it arrived */
static int g_hn, g_hi;
static double g_dly;          /* the delay, in pictures */
static void hist_add(u32 serial, u64 frame) {
    int last = (g_hi + HIST - 1) % HIST;
    if (g_hn && ((double)serial != g_hs[last] + 1 || (double)frame <= g_hf[last] || (double)frame - g_hf[last] > 4)) g_hn = 0;   /* (a gap: start again) */
    if (!g_hn) { g_hi = 0; g_dly = 0; }   /* (the delay then grows from none: no step back when the pictures start again) */
    g_hs[g_hi] = serial; g_hf[g_hi] = (double)frame; g_hi = (g_hi + 1) % HIST; if (g_hn < HIST) g_hn++;
}
/* the even clock: picture number at frame time x is a + r x; 0 when there is too little to go on */
static int hist_fit(double *a, double *r, double *need) {
    if (g_hn < 4) return 0;
    double ms = 0, mf = 0;
    for (int i = 0; i < g_hn; i++) { ms += g_hs[i]; mf += g_hf[i]; }
    ms /= g_hn; mf /= g_hn;
    double sff = 0, sfs = 0;
    for (int i = 0; i < g_hn; i++) { sff += (g_hf[i] - mf) * (g_hf[i] - mf); sfs += (g_hf[i] - mf) * (g_hs[i] - ms); }
    if (sff <= 0) return 0;
    *r = sfs / sff;
    if (*r < 0.2 || *r > 1.05) return 0;   /* (not a steady stream of pictures) */
    *a = ms - *r * mf;
    /* the delay needed: just before picture s arrives the clock must not have passed s - 1 */
    double late = 0;
    for (int i = 0; i < g_hn; i++) { double d = *a + *r * g_hf[i] - g_hs[i]; if (d > late) late = d; }
    *need = 1.0 + late + 0.15;
    return 1;
}

void interp3d_reset(void) { g_rec[0].ok = g_rec[1].ok = g_z.ok = 0; }

static const Poly *const *g_sort_order;
static int by_address(const void *a, const void *b) {
    const Poly *x = g_sort_order[*(const int *)a], *y = g_sort_order[*(const int *)b];
    return x < y ? -1 : x > y;
}
void interp3d_keep(int slot, const Poly *const *order, int n, const GlFrame *gf) {
    Rec *r = &g_rec[slot & 1];
    r->ok = 0;
    { int clips_replaying(void); if (!g_frame_rate && !clips_replaying()) return; }   /* (a clip's replay keeps them for its pause: interp3d_redraw) */
    if (n > r->cap) {
        Poly *q = realloc(r->p, sizeof(Poly) * (size_t)n);
        if (!q) return;
        r->p = q;
        int *s1 = realloc(r->sub, sizeof(int) * (size_t)n), *s2 = s1 ? realloc(r->pos, sizeof(int) * (size_t)n) : NULL;
        if (s1) r->sub = s1;
        if (s2) r->pos = s2;
        if (!s1 || !s2) return;
        r->cap = n;
    }
    for (int i = 0; i < n; i++) r->p[i] = *order[i];
    /* the order sent: the list is one array in that order, so by address (drawing sorts by height) */
    g_sort_order = order;
    for (int i = 0; i < n; i++) r->sub[i] = i;
    qsort(r->sub, (size_t)n, sizeof(int), by_address);
    for (int k = 0; k < n; k++) r->pos[r->sub[k]] = k;
    r->n = n; r->gf = *gf; r->gf.readback = 0; r->gf.out = NULL; r->gf.out_alpha = NULL;
    r->frame = g_frames; r->serial = g_3d_serial + 1;   /* (gpu3d_vblank counts the render after drawing it) */
    r->loads = g_state_loads; r->ok = 1;
    hist_add(r->serial, r->frame);
}
void interp3d_drop(int slot) {   /* (gpu3d.c, before the back is drawn again: the picture there becomes the older one) */
    Rec *r = &g_rec[slot & 1];
    if (r->ok) { Rec t = g_z; g_z = *r; *r = t; }
    r->ok = 0;
}

/* ---- the match: newer polygon i -> older polygon g_match[i] (or -1) ----
 * The same polygon of the same model has the same key in both lists (gpu3d.c: its attributes,
 * texture and texture coordinates, not its place). Where a key repeats (floor tiles, the copies
 * of one enemy) the nearest unused copy on screen is taken: things move a little between two
 * pictures, much less than the distance between two copies. */
static int *g_match, g_match_cap;
static u32 g_match_for[2];   /* the two serials it was made for */
static int g_match_good;     /* enough of the picture matched to interpolate */
static void centre(const Poly *p, float *x, float *y) {
    float sx = 0, sy = 0;
    for (int v = 0; v < p->nv; v++) { sx += p->v[v].sx; sy += p->v[v].sy; }
    *x = p->nv ? sx / p->nv : 0; *y = p->nv ? sy / p->nv : 0;
}
/* Looser keys for the polygons whose own key (gpu3d.c) changed between the two pictures:
 * 1: without its polygon ID and alpha (the game gives grass tufts and people new ones);
 * 2: also without its texture coordinates (scrolling water and grass), used only for a polygon
 *    of the same shape in the same place: two layers of one model share a texture (Linebeck's
 *    scarf lies on his coat), and matched by centre alone the scarf took the coat's corners. */
static u64 loose_key(const Poly *p, int level) {
    u64 h = 1469598103934665603ull;
    #define MIXK(v) (h = (h ^ (u64)(u32)(v)) * 1099511628211ull)
    MIXK(p->attr & 0xFFFFu); MIXK(p->tex); MIXK(p->pltt); MIXK(p->nin);
    if (level < 2) for (int v = 0; v < p->nin; v++) { MIXK(p->in[v].s); MIXK(p->in[v].t); }
    #undef MIXK
    return h | 1;
}
static void corners(const Poly *a, const Poly *b, int map[4]);
/* a has b's shape: after moving by the centres' difference, each corner within 1.5 DS pixels
 * and a fifth of the polygon's size */
static int same_shape(const Poly *a, const Poly *b) {
    int map[4], n = b->nin;
    corners(a, b, map);
    float sa[4][2], sb[4][2], ca[2] = {0, 0}, cb[2] = {0, 0};
    for (int v = 0; v < n; v++) {
        const Vtx *va = &a->in[map[v]], *vb = &b->in[v];
        float wa = va->w > 0 ? (float)va->w : 1.0f, wb = vb->w > 0 ? (float)vb->w : 1.0f;
        sa[v][0] = (float)va->x / wa * b->vw * 0.5f; sa[v][1] = (float)va->y / wa * b->vh * 0.5f;
        sb[v][0] = (float)vb->x / wb * b->vw * 0.5f; sb[v][1] = (float)vb->y / wb * b->vh * 0.5f;
        ca[0] += sa[v][0]; ca[1] += sa[v][1]; cb[0] += sb[v][0]; cb[1] += sb[v][1];
    }
    for (int q = 0; q < 2; q++) { ca[q] /= n; cb[q] /= n; }
    float size = 0;   /* (a big polygon seen in perspective changes shape more as the camera moves; a limb bends) */
    for (int v = 0; v < n; v++) { float r = fabsf(sb[v][0] - cb[0]) + fabsf(sb[v][1] - cb[1]); if (r > size) size = r; }
    float tol = 1.5f + 0.2f * size;
    for (int v = 0; v < n; v++) {
        float dx = (sa[v][0] - ca[0]) - (sb[v][0] - cb[0]), dy = (sa[v][1] - ca[1]) - (sb[v][1] - cb[1]);
        if (dx * dx + dy * dy > tol * tol) return 0;
    }
    return 1;
}
static int same_view(const Poly *a, const Poly *b) {
    return a->nin == b->nin && a->vw == b->vw && a->vh == b->vh && a->vx0 == b->vx0 && a->vy0 == b->vy0;
}
static void match(const Rec *A, const Rec *B) {
    if (g_match_for[0] == A->serial && g_match_for[1] == B->serial) return;
    g_match_for[0] = A->serial; g_match_for[1] = B->serial;
    if (B->n > g_match_cap) { free(g_match); g_match = malloc(sizeof(int) * (size_t)B->n); g_match_cap = g_match ? B->n : 0; }
    g_match_good = 0;
    if (!g_match) return;
    int H = 1; while (H < A->n * 2) H <<= 1;
    int na = A->n ? A->n : 1;
    int *head = malloc(sizeof(int) * (size_t)H * 3), *next = malloc(sizeof(int) * (size_t)na * 3);
    u64 *ka = malloc(sizeof(u64) * (size_t)na * 3);   /* A's keys at levels 0 (its own), 1, 2 */
    float *cx = malloc(sizeof(float) * (size_t)na), *cy = malloc(sizeof(float) * (size_t)na);
    unsigned char *taken = calloc((size_t)na, 1);
    #define FREE_ALL() do { free(head); free(next); free(ka); free(cx); free(cy); free(taken); } while (0)
    if (!head || !next || !ka || !cx || !cy || !taken) { FREE_ALL(); return; }
    for (int i = 0; i < H * 3; i++) head[i] = -1;
    for (int i = A->n - 1; i >= 0; i--) {
        ka[i] = A->p[i].key; ka[na + i] = loose_key(&A->p[i], 1); ka[2 * na + i] = loose_key(&A->p[i], 2);
        for (int l = 0; l < 3; l++) {
            u32 h = (u32)(ka[l * na + i] ^ (ka[l * na + i] >> 32)) & (u32)(H - 1);
            next[l * na + i] = head[l * H + h]; head[l * H + h] = i;
        }
        centre(&A->p[i], &cx[i], &cy[i]);
    }
    int matched = 0;
    for (int i = 0; i < B->n; i++) g_match[i] = -1;
    /* Two passes in the order the game sent the polygons: the same polygon (same key) first, then
     * for what is left the same shape whose texture coordinates moved. Each pass first tries the
     * polygon sent after the last one matched (a model's polygons come in the same order every
     * time, so copies with one key inside one model, like the left and right legs, are told apart),
     * then the nearest free copy on screen (things move a little between two pictures, much less
     * than the distance between two copies). Farther than 48 DS pixels: a cut, not motion. */
    for (int pass = 0; pass < 3; pass++)
        for (int k = 0; k < B->n; k++) {
            int i = B->sub[k];
            const Poly *b = &B->p[i];
            if (!b->nin || g_match[i] >= 0) continue;
            float bx, by; centre(b, &bx, &by);
            u64 want = pass ? loose_key(b, pass) : b->key;
            const u64 *kp = ka + (size_t)pass * na;
            int best = -1; float bd = 48.0f * 48.0f;
            if (k > 0 && g_match[B->sub[k - 1]] >= 0) {
                int ra = A->pos[g_match[B->sub[k - 1]]] + 1;
                if (ra < A->n) {
                    int j = A->sub[ra];
                    if (!taken[j] && kp[j] == want && same_view(&A->p[j], b) && (pass < 2 || same_shape(&A->p[j], b))) {
                        /* (and it moved as the one before it did: a part of the same thing; a floor
                         * tile further along with the same key would move by a tile's width) */
                        int ip = B->sub[k - 1], jp = g_match[ip];
                        float px, py; centre(&B->p[ip], &px, &py);
                        float ex = (bx - cx[j]) - (px - cx[jp]), ey = (by - cy[j]) - (py - cy[jp]);
                        if (ex * ex + ey * ey < 4.0f * 4.0f) best = j;
                    }
                }
            }
            if (best < 0) {
                /* Nearest free copy: within 16 DS pixels, or within 48 when it moved as the polygon
                 * sent before it did (the scene turning fast); a lone copy farther than 16 is another
                 * one (two puffs of the ship's spray 35 pixels apart were paired: a streak). */
                float pdx = 1e9f, pdy = 1e9f;
                if (k > 0 && g_match[B->sub[k - 1]] >= 0) {
                    int ip = B->sub[k - 1], jp = g_match[ip]; float px, py; centre(&B->p[ip], &px, &py);
                    pdx = px - cx[jp]; pdy = py - cy[jp];
                }
                u32 h = (u32)(want ^ (want >> 32)) & (u32)(H - 1);
                for (int j = head[pass * H + h]; j >= 0; j = next[(size_t)pass * na + j]) {
                    if (taken[j] || kp[j] != want || !same_view(&A->p[j], b)) continue;
                    float ddx = bx - cx[j], ddy = by - cy[j], d = ddx * ddx + ddy * ddy;
                    if (d >= bd) continue;
                    if (d > 16.0f * 16.0f && (ddx - pdx) * (ddx - pdx) + (ddy - pdy) * (ddy - pdy) > 6.0f * 6.0f) continue;
                    if (pass < 2 || same_shape(&A->p[j], b)) { bd = d; best = j; }
                }
            }
            if (best < 0) {
                static int dbg = -1; if (dbg < 0) dbg = getenv("PH_INTERPMISS") != NULL;
                if (dbg && pass == 2) {   /* debug: why a polygon found no older copy */
                    int same = 0, shape = 0;
                    for (int j = 0; j < A->n; j++) { same += A->p[j].key == b->key; shape += ka[2 * na + j] == want; }
                    fprintf(stderr, "[miss] f%llu at %.0f,%.0f key %016llx copies %d shapes %d tex %08x attr %08x\n", (unsigned long long)g_frames, bx, by, (unsigned long long)b->key, same, shape, b->tex, b->attr);
                }
                continue;
            }
            taken[best] = 1;
            g_match[i] = best; matched++;
        }
    { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_INTERPMISS") != NULL;
      if (dbg) fprintf(stderr, "[match] f%llu %d of %d\n", (unsigned long long)g_frames, matched, B->n); }
    FREE_ALL();
    #undef FREE_ALL
    g_match_good = B->n > 0 && matched * 2 >= B->n;
}

/* The picture between the shown 3D picture and the next one, t of the way (0..1). 1 and drawn
 * into output picture 2 when it could be; 0: show the front picture as it is. */
static Poly *g_mix; static const Poly **g_mixp; static int g_mixcap; static unsigned char *g_amatched;
static int pair_ok(const Rec *A, const Rec *B) {
    if (!g_frame_rate || !A->ok || !B->ok) return 0;
    if (A->loads != g_state_loads || B->loads != g_state_loads) return 0;
    if (A->serial + 1 != B->serial || B->frame <= A->frame || B->frame - A->frame > 4) return 0;   /* (one after the other) */
    if (A->gf.S != B->gf.S || A->gf.ext != B->gf.ext) return 0;
    { extern int g_3d_union, g_3d_skip_parity; if (g_3d_union || g_3d_skip_parity >= 0) return 0; }   /* (two-screen scenes) */
    return 1;
}
/* Which corner of a is corner v of b. Usually the same number, but a polygon and its twin (the
 * front and back faces of a scarf or a coat: same texture, same place) can be matched to each
 * other, and their corners run the other way round: paired by number they twisted the polygon
 * in between, and NPCs' clothes flickered. So the turn (and direction) that puts each corner
 * nearest its partner is taken, corners with the same texture point first. */
static void corners(const Poly *a, const Poly *b, int map[4]) {
    int n = b->nin;
    float ax[4], ay[4], bx[4], by[4];
    for (int v = 0; v < n; v++) {
        float wa = a->in[v].w > 0 ? (float)a->in[v].w : 1.0f, wb = b->in[v].w > 0 ? (float)b->in[v].w : 1.0f;
        ax[v] = (float)a->in[v].x / wa; ay[v] = (float)a->in[v].y / wa;
        bx[v] = (float)b->in[v].x / wb; by[v] = (float)b->in[v].y / wb;
    }
    float best = 1e30f; int bo = 0, bd = 1;
    for (int dir = 1; dir >= -1; dir -= 2)
        for (int o = 0; o < n; o++) {
            float c = 0;
            for (int v = 0; v < n; v++) {
                int u = ((o + dir * v) % n + n) % n;
                float dx = ax[u] - bx[v], dy = ay[u] - by[v];
                c += dx * dx + dy * dy;
                if (a->in[u].s != b->in[v].s || a->in[u].t != b->in[v].t) c += 1.0f;   /* (clip space: the screen is 2 wide) */
            }
            if (c < best - 1e-9f) { best = c; bo = o; bd = dir; }
        }
    for (int v = 0; v < n; v++) map[v] = ((bo + bd * v) % n + n) % n;
}
static int render_pair(const Rec *A, const Rec *B, double t) {
    if (A->gf.S != B->gf.S || A->gf.ext != B->gf.ext) return 0;
    { static double f = -2; if (f == -2) { const char *e = getenv("PH_INTERPFORCE"); f = e ? atof(e) : -1; } if (f >= 0) t = f; }   /* (debug: every picture in between at this t) */
    if (t > 1) t = 1;
    match(A, B);
    if (!g_match_good) return 0;
    if (B->n + A->n > g_mixcap) {
        free(g_mix); free(g_mixp); free(g_amatched);
        int cap = B->n + A->n;
        g_mix = malloc(sizeof(Poly) * (size_t)cap); g_mixp = malloc(sizeof(Poly *) * (size_t)cap); g_amatched = malloc((size_t)cap);
        g_mixcap = g_mix && g_mixp && g_amatched ? cap : 0;
        if (!g_mixcap) return 0;
    }
    float ft = (float)t;
    int nm = 0;
    /* What is in one picture only (something appearing, a puff of spray, a polygon whose match was
     * refused) is drawn from the older picture in the first half and from the newer in the second:
     * drawn from the newer all through, it jumped ahead and back at each picture of the game's own. */
    int kpic = 64;   /* the corners' precision (see below): as much as the biggest coordinate leaves room for */
    {
        double mx = 1;
        for (int i = 0; i < B->n; i++) { const Poly *q = &B->p[i]; for (int v = 0; v < q->nin; v++) {
            double c4[4] = {q->in[v].x, q->in[v].y, q->in[v].z, q->in[v].w}; for (int z = 0; z < 4; z++) if (fabs(c4[z]) > mx) mx = fabs(c4[z]); } }
        for (int i = 0; i < A->n; i++) { const Poly *q = &A->p[i]; for (int v = 0; v < q->nin; v++) {
            double c4[4] = {q->in[v].x, q->in[v].y, q->in[v].z, q->in[v].w}; for (int z = 0; z < 4; z++) if (fabs(c4[z]) > mx) mx = fabs(c4[z]); } }
        while (kpic > 1 && mx * kpic >= 1073741824.0) kpic /= 2;
    }
    memset(g_amatched, 0, (size_t)A->n);
    for (int i = 0; i < B->n; i++) if (g_match[i] >= 0) g_amatched[g_match[i]] = 1;
    int nb = B->n;
    for (int i = 0; i < nb; i++) {
        Poly *m = &g_mix[i];
        *m = B->p[i];
        int j = g_match[i];
        int keep = 1;
        if (j < 0 && t < 0.5) keep = 0;
        if (j >= 0) {   /* the corners before clipping, in between; then clipped and projected as the DS would */
            const Poly *a = &A->p[j];
            Vtx in[4];
            int map[4];
            corners(a, m, map);
            /* Corners in between, in clip space with k times the precision: x, y, z and w all
             * scaled alike project to the same place, and rounding a scaled corner moves it k
             * times less. Rounded at the game's own precision, two layers a hair apart (Linebeck's
             * scarf on his coat) swapped depth now and then, and the clothes flickered. */
            /* (one k for the whole picture: a corner shared by two polygons must land on exactly
             * the same place in both, or hairline gaps open between them) */
            int k = kpic;
            double dt = t;
            int span_s = 16, span_t = 16;   /* (the polygon's span of its texture, 12.4; at least a texel) */
            { int s0 = 1 << 30, s1 = -(1 << 30), t0 = 1 << 30, t1 = -(1 << 30);
              for (int v = 0; v < m->nin; v++) { int ss = m->in[v].s, tt = m->in[v].t; if (ss < s0) s0 = ss; if (ss > s1) s1 = ss; if (tt < t0) t0 = tt; if (tt > t1) t1 = tt; }
              if (s1 - s0 > span_s) span_s = s1 - s0; if (t1 - t0 > span_t) span_t = t1 - t0; }
            for (int v = 0; v < m->nin; v++) {
                const Vtx *va = &a->in[map[v]], *vb = &m->in[v];
                in[v] = *vb;
                in[v].x = (s32)llround(((double)va->x + (double)(vb->x - va->x) * dt) * k);
                in[v].y = (s32)llround(((double)va->y + (double)(vb->y - va->y) * dt) * k);
                in[v].z = (s32)llround(((double)va->z + (double)(vb->z - va->z) * dt) * k);
                in[v].w = (s32)llround(((double)va->w + (double)(vb->w - va->w) * dt) * k);
                /* texture coordinates too, when they slid (scrolling water and sky) but not when they
                 * jumped to another picture in the texture (grass tufts and other animated things
                 * swap pictures in one sheet: slid across the sheet they showed other pictures in
                 * between); a slide is less than half the polygon's own span of the texture, and
                 * the short way round a repeating texture */
                if (va->s != vb->s || va->t != vb->t) {
                    int ps = 16 * (8 << ((m->tex >> 20) & 7)), pt = 16 * (8 << ((m->tex >> 23) & 7));   /* (a texture's width / height in 12.4) */
                    int ds = vb->s - va->s, dtt = vb->t - va->t;
                    if (m->tex & (1u << 16)) { ds %= ps; if (ds > ps / 2) ds -= ps; if (ds < -ps / 2) ds += ps; }   /* (repeating: the short way round) */
                    if (m->tex & (1u << 17)) { dtt %= pt; if (dtt > pt / 2) dtt -= pt; if (dtt < -pt / 2) dtt += pt; }
                    if (abs(ds) * 2 <= span_s && abs(dtt) * 2 <= span_t) {
                        in[v].s = (s32)lroundf((float)vb->s - (float)ds * (1.0f - ft));
                        in[v].t = (s32)lroundf((float)vb->t - (float)dtt * (1.0f - ft));
                    }
                }
                in[v].r = (s32)lroundf((float)va->r + (float)(vb->r - va->r) * ft);
                in[v].g = (s32)lroundf((float)va->g + (float)(vb->g - va->g) * ft);
                in[v].b = (s32)lroundf((float)va->b + (float)(vb->b - va->b) * ft);
            }
            {   /* transparency in between too (spray and smoke fade as they go) */
                int aa = (int)((a->attr >> 16) & 31), ab = (int)((m->attr >> 16) & 31);
                if (aa != ab && aa && ab) {
                    int al = (int)lroundf((float)aa + (float)(ab - aa) * ft);
                    m->attr = (m->attr & ~(31u << 16)) | ((u32)al << 16);
                    int fmt = (m->tex >> 26) & 7;
                    m->translucent = (al > 0 && al < 31) || fmt == 1 || fmt == 6;
                }
            }
            keep = gpu3d_project(m, in, m->nin) > 0;
            if (keep && k > 1)   /* (w back to the game's scale: the renderer's perspective, w-buffer depth and fog use it) */
                for (int v = 0; v < m->nv; v++) {
                    Vtx *o = &m->v[v];
                    o->x /= k; o->y /= k; o->z /= k;
                    o->w = o->w / k > 0 ? o->w / k : 1;
                    if (m->wbuffer) o->sz /= (float)k;
                }
            { static int on = -1; static float tx, ty;
              if (on < 0) { const char *e = getenv("PH_INTERPTRACE"); on = e && sscanf(e, "%f,%f", &tx, &ty) == 2; }
              if (on) { float ax, ay, bx, by, mx, my; centre(a, &ax, &ay); centre(&B->p[i], &bx, &by); centre(m, &mx, &my);
                        if (fabsf(bx - tx) < 12 && fabsf(by - ty) < 12)
                            fprintf(stderr, "[trace] f%llu t %.3f i %d key %016llx A %.2f,%.2f B %.2f,%.2f mix %.2f,%.2f\n", (unsigned long long)g_frames, t, i, (unsigned long long)B->p[i].key, ax, ay, bx, by, mx, my); } }
        }
        if (!keep) {
            static int dbg = -1; if (dbg < 0) dbg = getenv("PH_INTERPMISS") != NULL;
            if (dbg && j >= 0) { float bx, by; centre(&B->p[i], &bx, &by); fprintf(stderr, "[gone] f%llu t %.3f at %.0f,%.0f nin %d\n", (unsigned long long)g_frames, t, bx, by, m->nin); }
            continue;
        }
        g_mixp[nm++] = m;
    }
    if (t < 0.5) {   /* the older picture's own (see above): opaque ones before the newer's see-through ones */
        int no = 0; while (no < nm && !g_mixp[no]->translucent) no++;
        for (int pass = 0; pass < 2; pass++)
            for (int j = 0; j < A->n; j++) {
                if (g_amatched[j] || (A->p[j].translucent != 0) != pass) continue;
                Poly *m = &g_mix[nb++];
                *m = A->p[j];
                if (!pass) { memmove(&g_mixp[no + 1], &g_mixp[no], sizeof(Poly *) * (size_t)(nm - no)); g_mixp[no++] = m; nm++; }
                else g_mixp[nm++] = m;
            }
    }
    GlFrame gf = B->gf;
    gf.slot = 2;
    gf.readback = 0;
    return gl3d_render(g_mixp, nm, &gf) ? 1 : 0;
}

/* how far the next 3D picture is from the shown one, in frames (1 to 4; 0: not known) */
int interp3d_interval(void) {
    const Rec *A = &g_rec[g_hd_front & 1], *B = &g_rec[g_hd_back & 1];
    if (!A->ok || !B->ok || B->frame <= A->frame) return 0;
    u64 d = B->frame - A->frame;
    return d >= 1 && d <= 4 ? (int)d : 0;
}
/* frames since the next picture was drawn (0 on the frame it was drawn) */
int interp3d_age(void) {
    const Rec *B = &g_rec[g_hd_back & 1];
    if (!B->ok || g_frames < B->frame) return -1;
    return (int)(g_frames - B->frame);
}

/* The 3D for a picture seen `frac` of a frame after this frame began (frac may pass 1: seen
 * after the next frame began). 0: the shown one as usual (gpu3d.c's front); 1: the newest
 * (back); 2: drawn in between, into gl3d's output picture 2. */
/* the newest 3D picture drawn again (a clip's replay, paused: the camera moves), into the in-between output (2) */
static int interp3d_redraw(void) {
    const Rec *Rr = g_rec[g_hd_back & 1].ok ? &g_rec[g_hd_back & 1] : g_rec[g_hd_front & 1].ok ? &g_rec[g_hd_front & 1] : NULL;
    if (!Rr || Rr->n <= 0) return 0;
    static const Poly **ord; static int cap;
    if (Rr->n > cap) { const Poly **q = realloc(ord, sizeof *q * (size_t)Rr->n); if (!q) return 0; ord = q; cap = Rr->n; }
    for (int i = 0; i < Rr->n; i++) ord[i] = &Rr->p[i];
    GlFrame gf = Rr->gf; gf.slot = 2; gf.readback = 0;
    return gl3d_render(ord, Rr->n, &gf) ? 1 : 0;
}
int interp3d_show(double frac) {
    { int clips_paused(void); if (clips_paused()) return interp3d_redraw() ? 2 : 1; }
    const Rec *Z = &g_z, *A = &g_rec[g_hd_front & 1], *B = &g_rec[g_hd_back & 1];
    if (!pair_ok(A, B) || B->serial != g_3d_serial) return 0;   /* (the newest is the last made) */
    { extern int g_3d_union, g_3d_skip_parity; if (g_3d_union || g_3d_skip_parity >= 0) return 0; }   /* (two-screen scenes) */
    double x = (double)g_frames + frac, a, rate, need, c;   /* x: the moment shown, in frames */
    if (hist_fit(&a, &rate, &need)) {
        /* the delay follows what is needed, a little at a time (a step in it would be a step in
         * the movement); until it has caught up, a picture not there yet shows the newest */
        static double last_x;
        double dx = x - last_x; last_x = x;
        double up = dx > 0 && dx < 4 ? 0.5 * rate * dx : 0.002;   /* (at most half the pictures' own pace: a moment of slow motion) */
        if (need > g_dly) g_dly += need - g_dly < up ? need - g_dly : up; else g_dly += (need - g_dly) * 0.002;
        if (g_dly > 2.5) g_dly = 2.5;
        {   /* the fitted line, smoothed: each picture arriving moves it a little; followed at once,
             * the pictures in between stepped short once per arrival */
            static double cs = -1;
            double f = a + rate * x, step = dx > 0 && dx < 4 ? rate * dx : 0;
            if (cs < 0 || fabs(f - (cs + step)) > 0.5) cs = f;
            else cs += step + (f - (cs + step)) * 0.05;
            c = cs - g_dly;   /* the picture shown, as a number with a fraction */
        }
    } else c = (double)B->serial;   /* (no steady stream yet: the newest, as the game shows it) */
    { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_INTERPDBG") != NULL;
      if (dbg) fprintf(stderr, "[show] f%llu x %.3f c %.3f Z %u A %u B %u dly %.2f hn %d\n", (unsigned long long)g_frames, x, c, Z->serial, A->serial, B->serial, g_dly, g_hn); }
    if (c >= (double)B->serial - 0.001) return 1;
    if (c >= (double)A->serial) {
        double t = c - (double)A->serial;
        if (t <= 0.001) return 0;
        return render_pair(A, B, t) ? 2 : 0;
    }
    if (!pair_ok(Z, A) || Z->serial + 1 != A->serial || A->gf.S != Z->gf.S || A->gf.ext != Z->gf.ext) return 0;
    double t = c - (double)Z->serial;
    if (t < 0.001) t = 0.001;   /* (further behind than the pictures kept: the oldest) */
    if (t >= 0.999) return 0;
    return render_pair(Z, A, t) ? 2 : 0;
}
