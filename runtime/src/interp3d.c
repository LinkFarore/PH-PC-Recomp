/* Frame interpolation for the 3D world (Settings > Display > Frame rate).
 *
 * Phantom Hourglass (and Spirit Tracks) draw their 3D world about 30 times a second: the DS
 * builds a new polygon list every other frame, and the same picture is shown twice. With a
 * higher frame rate chosen, the pictures in between are made here from the two newest lists:
 * each polygon of the newer list is found in the older one (the same model's same polygon:
 * gpu3d.c's identity key, which ignores where the view puts it, the n-th copy matched with the
 * n-th) and drawn where it was in between. The 2D on top (hearts, map, text) is not changed.
 *
 * The newest list is already drawn when it is shown (the DS shows a 3D picture one frame after
 * it is built, and gpu3d.c keeps that order: front = shown, back = the next one), so the frames
 * in between come from pictures the game had made already: no added delay.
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

void interp3d_reset(void) { g_rec[0].ok = g_rec[1].ok = 0; }

void interp3d_keep(int slot, const Poly *const *order, int n, const GlFrame *gf) {
    Rec *r = &g_rec[slot & 1];
    r->ok = 0;
    if (!g_frame_rate) return;
    if (n > r->cap) {
        Poly *q = realloc(r->p, sizeof(Poly) * (size_t)n);
        if (!q) return;
        r->p = q; r->cap = n;
    }
    for (int i = 0; i < n; i++) r->p[i] = *order[i];
    r->n = n; r->gf = *gf; r->gf.readback = 0; r->gf.out = NULL; r->gf.out_alpha = NULL;
    r->frame = g_frames; r->serial = g_3d_serial + 1;   /* (gpu3d_vblank counts the render after drawing it) */
    r->loads = g_state_loads; r->ok = 1;
}
void interp3d_drop(int slot) { g_rec[slot & 1].ok = 0; }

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
static void match(const Rec *A, const Rec *B) {
    if (g_match_for[0] == A->serial && g_match_for[1] == B->serial) return;
    g_match_for[0] = A->serial; g_match_for[1] = B->serial;
    if (B->n > g_match_cap) { free(g_match); g_match = malloc(sizeof(int) * (size_t)B->n); g_match_cap = g_match ? B->n : 0; }
    g_match_good = 0;
    if (!g_match) return;
    int H = 1; while (H < A->n * 2) H <<= 1;
    int na = A->n ? A->n : 1;
    int *head = malloc(sizeof(int) * (size_t)H), *next = malloc(sizeof(int) * (size_t)na);
    float *cx = malloc(sizeof(float) * (size_t)na), *cy = malloc(sizeof(float) * (size_t)na);
    unsigned char *taken = calloc((size_t)na, 1);
    if (!head || !next || !cx || !cy || !taken) { free(head); free(next); free(cx); free(cy); free(taken); return; }
    for (int i = 0; i < H; i++) head[i] = -1;
    for (int i = A->n - 1; i >= 0; i--) {
        u32 h = (u32)(A->p[i].key ^ (A->p[i].key >> 32)) & (u32)(H - 1);
        next[i] = head[h]; head[h] = i;
        centre(&A->p[i], &cx[i], &cy[i]);
    }
    int matched = 0;
    for (int i = 0; i < B->n; i++) {
        const Poly *b = &B->p[i];
        g_match[i] = -1;
        if (!b->nin) continue;
        float bx, by; centre(b, &bx, &by);
        u32 h = (u32)(b->key ^ (b->key >> 32)) & (u32)(H - 1);
        int best = -1; float bd = 48.0f * 48.0f;   /* (farther than 48 DS pixels in one picture: a cut, not motion) */
        for (int j = head[h]; j >= 0; j = next[j]) {
            const Poly *a = &A->p[j];
            if (taken[j] || a->key != b->key || a->nin != b->nin) continue;
            if (a->vw != b->vw || a->vh != b->vh || a->vx0 != b->vx0 || a->vy0 != b->vy0) continue;
            float d = (bx - cx[j]) * (bx - cx[j]) + (by - cy[j]) * (by - cy[j]);
            if (d < bd) { bd = d; best = j; }
        }
        if (best < 0) continue;
        taken[best] = 1;
        g_match[i] = best; matched++;
    }
    free(head); free(next); free(cx); free(cy); free(taken);
    g_match_good = B->n > 0 && matched * 2 >= B->n;
}

/* The picture between the shown 3D picture and the next one, t of the way (0..1). 1 and drawn
 * into output picture 2 when it could be; 0: show the front picture as it is. */
static Poly *g_mix; static const Poly **g_mixp; static int g_mixcap;
int interp3d_render(double t) {
    const Rec *A = &g_rec[g_hd_front & 1], *B = &g_rec[g_hd_back & 1];
    if (!g_frame_rate || !A->ok || !B->ok || t <= 0.001) return 0;
    if (A->loads != g_state_loads || B->loads != g_state_loads) return 0;
    if (B->serial != g_3d_serial || A->serial + 1 != B->serial) return 0;   /* (the two newest, in order) */
    if (A->gf.S != B->gf.S || A->gf.ext != B->gf.ext) return 0;
    { extern int g_3d_union, g_3d_skip_parity; if (g_3d_union || g_3d_skip_parity >= 0) return 0; }   /* (two-screen scenes) */
    if (t > 1) t = 1;
    match(A, B);
    if (!g_match_good) return 0;
    if (B->n > g_mixcap) {
        free(g_mix); free(g_mixp);
        g_mix = malloc(sizeof(Poly) * (size_t)B->n); g_mixp = malloc(sizeof(Poly *) * (size_t)B->n);
        g_mixcap = g_mix && g_mixp ? B->n : 0;
        if (!g_mixcap) return 0;
    }
    float ft = (float)t;
    int nm = 0;
    for (int i = 0; i < B->n; i++) {
        Poly *m = &g_mix[i];
        *m = B->p[i];
        int j = g_match[i];
        int keep = 1;
        if (j >= 0) {   /* the corners before clipping, in between; then clipped and projected as the DS would */
            const Poly *a = &A->p[j];
            Vtx in[4];
            for (int v = 0; v < m->nin; v++) {
                const Vtx *va = &a->in[v], *vb = &m->in[v];
                in[v] = *vb;
                in[v].x = (s32)lroundf((float)va->x + (float)(vb->x - va->x) * ft);
                in[v].y = (s32)lroundf((float)va->y + (float)(vb->y - va->y) * ft);
                in[v].z = (s32)lroundf((float)va->z + (float)(vb->z - va->z) * ft);
                in[v].w = (s32)lroundf((float)va->w + (float)(vb->w - va->w) * ft);
                in[v].r = (s32)lroundf((float)va->r + (float)(vb->r - va->r) * ft);
                in[v].g = (s32)lroundf((float)va->g + (float)(vb->g - va->g) * ft);
                in[v].b = (s32)lroundf((float)va->b + (float)(vb->b - va->b) * ft);
            }
            keep = gpu3d_project(m, in, m->nin) > 0;
        }
        if (!keep) continue;
        g_mixp[nm++] = m;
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
