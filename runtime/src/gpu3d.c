/* DS 3D engine: geometry (command FIFO, matrices, lighting, polygon setup,
 * clipping) and a software rasteriser (textures, shading modes, blending,
 * polygon IDs, edge marking, fog), plus display capture.
 * Reference: GBATEK "DS 3D Video"; edge cases follow melonDS GPU3D. */
#include <math.h>
#include <pthread.h>
#include "rt.h"
#include "texpack.h"

extern u16 g_3d_line[192][256];
extern u8 g_3d_alpha[192][256];
extern u32 g_screen[2][256 * 192];

/* ---- widescreen 3D ----
 * With g_wide_ext > 0 the 3D engine renders 256 + 2*ext columns whenever the game's
 * viewport covers the whole screen. Clip-space x is scaled by 256/W before clipping,
 * which keeps the game's camera and the centre 256 columns unchanged and simply
 * stops discarding geometry at the left/right edges. g_3d_line (what the DS 2D engine
 * and display capture see) is the centre crop; g_3d_wide holds the full width. */
#define WMAX WIDE_WMAX
int g_wide_ext;                       /* requested columns per side (0 = off) */
int g_3d_ext_override = -1;           /* single-screen stitched scenes: 3D width of its own */
int wide3d_ext(void) { return g_3d_ext_override >= 0 ? g_3d_ext_override : g_wide_ext; }
static int g_list_ext[2];             /* ext each polygon list was built with */
int g_3d_wide_ext;                    /* ext of the last rendered frame */
u16 g_3d_wide[192][WMAX];
u8 g_3d_wide_alpha[192][WMAX];
void gpu3d_set_wide(int ext) { g_wide_ext = ext < 0 ? 0 : ext > (WMAX - 256) / 2 ? (WMAX - 256) / 2 : ext; }
static inline int full_viewport(u32 vp) { return vp == 0xBFFF0000u; }
u32 gpu3d_debug_viewport(void);

/* ------------------------------------------------------------ registers */
static u8 g_regs[0x400];        /* 0x04000300..0x040006FF mirror */
#define R16(o) (*(u16 *)&g_regs[(o) - 0x300])
#define R32(o) (*(u32 *)&g_regs[(o) - 0x300])
static u64 g_gx_cmds;
static u32 g_gxstat_irq;
u64 gx_command_count(void) { return g_gx_cmds; }

/* -------------------------------------------------------------- matrices */
typedef struct { s32 m[16]; } Mat;   /* row-major, 20.12, row-vector convention */
static Mat g_proj, g_pos, g_vec, g_tex, g_clip;
static Mat g_proj_stk[1], g_pos_stk[32], g_vec_stk[32], g_tex_stk[1];
static int g_proj_sp, g_pos_sp, g_tex_sp, g_stk_err;
static int g_mtx_mode;
static int g_clip_dirty = 1;

static void mat_ident(Mat *m) { memset(m, 0, sizeof *m); m->m[0] = m->m[5] = m->m[10] = m->m[15] = 0x1000; }
static void mat_mul(Mat *r, const Mat *a, const Mat *b) {   /* r = a x b */
    Mat t;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            s64 s = 0;
            for (int k = 0; k < 4; k++) s += (s64)a->m[i * 4 + k] * b->m[k * 4 + j];
            t.m[i * 4 + j] = (s32)(s >> 12);
        }
    *r = t;
}
/* zoom out (single-screen presentation of a scene that wants a wider shot): the clip
 * matrix's x and y outputs are divided, which widens the view about its centre; box
 * and position tests see the same matrix, so the game's own culling follows */
float g_3d_zoom = 1.0f;
/* a custom view (single-screen "one camera" for scenes the DS splits over both
 * screens): x' = x / sx, y' = (y - cy * w) / sy in clip space, so the view widens and
 * moves up over what the other screen showed; culling follows as for the zoom */
static int g_cur;            /* (declared again below) */
float g_3d_view_sx = 1, g_3d_view_sy = 1, g_3d_view_cy = 0;
/* g_3d_union (single.c): a scene the DS splits over both screens, drawn as one
 * picture. The game alternates the halves' polygon lists; g_list_half[list] says
 * which half a list draws (0 top, 1 bottom: learned from the screen its picture
 * went to). Each list's clip space is moved into the shared view (top: up, bottom:
 * down), and each picture is drawn from this list plus the other half's last one. */
int g_3d_union;
int g_list_half[2] = {-1, -1};
static int g_last_list = -1;
void gpu3d_note_half(int scr) { if (g_last_list >= 0) { g_list_half[g_last_list] = scr; g_list_half[1 - g_last_list] = 1 - scr; } }
static void update_clip(void) {
    if (g_clip_dirty) {
        mat_mul(&g_clip, &g_pos, &g_proj); g_clip_dirty = 0;
        if (g_3d_zoom != 1.0f) {
            s32 k = (s32)(4096.0f / g_3d_zoom);
            for (int r = 0; r < 4; r++) for (int c = 0; c < 2; c++) g_clip.m[r * 4 + c] = (s32)(((s64)g_clip.m[r * 4 + c] * k) >> 12);
        }
        float cy = g_3d_view_cy;
        if (g_3d_union) cy = g_list_half[g_cur] == 0 ? -g_3d_view_cy : g_3d_view_cy;   /* the top half sits above */
        if (g_3d_view_sx != 1 || g_3d_view_sy != 1 || cy != 0)
            for (int r = 0; r < 4; r++) {
                s32 *m = &g_clip.m[r * 4];
                m[0] = (s32)(m[0] / g_3d_view_sx);
                m[1] = (s32)((m[1] - cy * m[3]) / g_3d_view_sy);
            }
    }
}
static Mat *cur_mtx(void) { return g_mtx_mode == 0 ? &g_proj : g_mtx_mode == 3 ? &g_tex : &g_pos; }

static void mtx_apply_mult(const Mat *n) {   /* current = n x current */
    switch (g_mtx_mode) {
    case 0: mat_mul(&g_proj, n, &g_proj); break;
    case 1: mat_mul(&g_pos, n, &g_pos); break;
    case 2: mat_mul(&g_pos, n, &g_pos); mat_mul(&g_vec, n, &g_vec); break;
    case 3: mat_mul(&g_tex, n, &g_tex); break;
    }
    g_clip_dirty = 1;
}
static void mtx_load(const Mat *n) {
    switch (g_mtx_mode) {
    case 0: g_proj = *n; break;
    case 1: g_pos = *n; break;
    case 2: g_pos = *n; g_vec = *n; break;
    case 3: g_tex = *n; break;
    }
    g_clip_dirty = 1;
}

/* ------------------------------------------------------------ vertices */
#include "gpu3d_poly.h"   /* Vtx, Poly */

#define MAX_POLYS 2048
#define MAX_VTXS 6144

static Poly g_polys[2][MAX_POLYS];
static int g_npolys[2], g_nverts[2];
/* the other half's last list (g_3d_union) */
static Poly g_union[2][MAX_POLYS];
static int g_union_n[2]; static u64 g_union_at[2];
static Poly g_mapped[MAX_POLYS];
static int g_cur;            /* list being filled; 1 - g_cur is the one rendered */
static int g_swap_pending, g_swap_param, g_render_param;

static s32 g_vx, g_vy, g_vz;            /* last vertex (4.12) */
static s32 g_cr = 31, g_cg = 31, g_cb = 31;
static s32 g_raw_s, g_raw_t, g_ts, g_tt;
static u32 g_poly_attr, g_poly_attr_latched, g_tex_param, g_pltt_base;
static int g_prim = -1;
static Vtx g_strip[4];
static int g_nstrip, g_strip_parity, g_prim_count;
static int g_strip_linked;   /* previous polygon of this strip was stored unclipped: its vertices are shared */
static u32 g_viewport = 0xBFFF0000;

/* lighting */
static s32 g_light_dir[4][3];
static u16 g_light_col[4];
static u16 g_diffuse, g_ambient, g_specular, g_emission;
static int g_use_shine;
static u8 g_shine[128];

static void calc_texcoords_vertex(s32 vx, s32 vy, s32 vz) {
    if ((g_tex_param >> 30) == 3) {
        g_ts = g_raw_s + (s32)(((s64)vx * g_tex.m[0] + (s64)vy * g_tex.m[4] + (s64)vz * g_tex.m[8]) >> 24);
        g_tt = g_raw_t + (s32)(((s64)vx * g_tex.m[1] + (s64)vy * g_tex.m[5] + (s64)vz * g_tex.m[9]) >> 24);
    }
}

static void add_polygon(Vtx *in, int n);

static void submit_vertex(void) {
    update_clip();
    calc_texcoords_vertex(g_vx, g_vy, g_vz);
    Vtx v;
    const s32 *c = g_clip.m;
    s64 x = g_vx, y = g_vy, z = g_vz;
    v.x = (s32)((x * c[0] + y * c[4] + z * c[8] + 0x1000ll * c[12]) >> 12);
    v.y = (s32)((x * c[1] + y * c[5] + z * c[9] + 0x1000ll * c[13]) >> 12);
    v.z = (s32)((x * c[2] + y * c[6] + z * c[10] + 0x1000ll * c[14]) >> 12);
    v.w = (s32)((x * c[3] + y * c[7] + z * c[11] + 0x1000ll * c[15]) >> 12);
    v.r = g_cr; v.g = g_cg; v.b = g_cb;
    v.s = g_ts; v.t = g_tt;
    switch (g_prim) {
    case 0:   /* triangles */
        g_strip[g_nstrip++] = v;
        if (g_nstrip == 3) { add_polygon(g_strip, 3); g_nstrip = 0; }
        break;
    case 1:   /* quads */
        g_strip[g_nstrip++] = v;
        if (g_nstrip == 4) { add_polygon(g_strip, 4); g_nstrip = 0; }
        break;
    case 2:   /* triangle strip */
        g_strip[g_nstrip++] = v;
        if (g_nstrip == 3) {
            Vtx t[3];
            if (g_strip_parity) { t[0] = g_strip[1]; t[1] = g_strip[0]; t[2] = g_strip[2]; }
            else { t[0] = g_strip[0]; t[1] = g_strip[1]; t[2] = g_strip[2]; }
            add_polygon(t, 3);
            g_strip_parity ^= 1;
            g_strip[0] = g_strip[1]; g_strip[1] = g_strip[2];
            g_nstrip = 2;
        }
        break;
    case 3:   /* quad strip: v0 v1 v3 v2 */
        g_strip[g_nstrip++] = v;
        if (g_nstrip == 4) {
            Vtx q[4] = {g_strip[0], g_strip[1], g_strip[3], g_strip[2]};
            add_polygon(q, 4);
            g_strip[0] = g_strip[2]; g_strip[1] = g_strip[3];
            g_nstrip = 2;
        }
        break;
    }
}

/* ------------------------------------------------------------ clipping */
static void lerp_vtx(Vtx *o, const Vtx *a, const Vtx *b, float t) {
    o->x = (s32)(a->x + (b->x - a->x) * t);
    o->y = (s32)(a->y + (b->y - a->y) * t);
    o->z = (s32)(a->z + (b->z - a->z) * t);
    o->w = (s32)(a->w + (b->w - a->w) * t);
    o->r = (s32)(a->r + (b->r - a->r) * t + 0.5f);
    o->g = (s32)(a->g + (b->g - a->g) * t + 0.5f);
    o->b = (s32)(a->b + (b->b - a->b) * t + 0.5f);
    o->s = (s32)(a->s + (b->s - a->s) * t);
    o->t = (s32)(a->t + (b->t - a->t) * t);
}

/* plane: coord index (0 x, 1 y, 2 z) and sign (+1: coord <= w, -1: -w <= coord).
 * For x the plane is |x| <= w * g_clip_xw / 256 (wider than normal in widescreen). */
static s64 g_clip_xw = 256;
static int clip_plane(Vtx *in, int n, Vtx *out, int axis, int sign) {
    int m = 0;
    s64 kw = axis == 0 ? g_clip_xw : 256;
    for (int i = 0; i < n; i++) {
        Vtx *a = &in[i], *b = &in[(i + 1) % n];
        s32 ca = axis == 0 ? a->x : axis == 1 ? a->y : a->z;
        s32 cb = axis == 0 ? b->x : axis == 1 ? b->y : b->z;
        s64 da = (s64)a->w * kw - (s64)sign * ca * 256, db = (s64)b->w * kw - (s64)sign * cb * 256;   /* >= 0 inside */
        if (da >= 0) out[m++] = *a;
        if ((da >= 0) != (db >= 0)) {
            float t = (float)da / (float)(da - db);
            lerp_vtx(&out[m++], a, b, t);
        }
        if (m >= 10) return 10;
    }
    return m;
}

static int g_rej[4];   /* debug: culled, far, clipped, overflow */
static long long g_polylog_at = -2;
static void rej_log(const char *why, Vtx *in, int n) {
    if (g_polylog_at == -2) { const char *e = getenv("PH_POLYLOG"); g_polylog_at = e ? atoll(e) : -1; }
    if (g_polylog_at < 0 || (long long)g_frames < g_polylog_at - 1 || (long long)g_frames > g_polylog_at + 1) return;
    fprintf(stderr, "[rej] f%llu %s attr %08x tex %08x:", (unsigned long long)g_frames, why, g_poly_attr_latched, g_tex_param);
    for (int i = 0; i < n; i++) fprintf(stderr, " (%d,%d,%d,%d)", in[i].x, in[i].y, in[i].z, in[i].w);
    fprintf(stderr, "\n");
}
static void add_polygon(Vtx *in, int n) {
    if (g_npolys[g_cur] >= MAX_POLYS) { g_rej[3]++; g_strip_linked = 0; return; }
    u32 attr = g_poly_attr_latched;
    int linked = g_strip_linked;
    g_strip_linked = 0;
    /* face culling on the clip-space winding. Same formulation as melonDS:
     * normal = (v0 - v1) x (v2 - v1) over (x, y, w), scaled down to 32 bits, dotted
     * with v1. Negative = front-facing (counter-clockwise on screen). */
    {
        s64 ux = in[0].x - in[1].x, uy = in[0].y - in[1].y, uw = in[0].w - in[1].w;
        s64 tx = in[2].x - in[1].x, ty = in[2].y - in[1].y, tw = in[2].w - in[1].w;
        s64 nx = uy * tw - uw * ty, ny = uw * tx - ux * tw, nw = ux * ty - uy * tx;
        while (((nx >> 31) ^ (nx >> 63)) || ((ny >> 31) ^ (ny >> 63)) || ((nw >> 31) ^ (nw >> 63))) { nx >>= 4; ny >>= 4; nw >>= 4; }
        s64 dot = (s64)in[1].x * nx + (s64)in[1].y * ny + (s64)in[1].w * nw;
        if (dot < 0) { if (!(attr & 0x80)) { g_rej[0]++; rej_log("cull", in, n); return; } }
        else if (dot > 0) { if (!(attr & 0x40)) { g_rej[0]++; rej_log("cull", in, n); return; } }
    }
    /* reject polygons entirely behind the far plane unless allowed */
    int far_cross = 0;
    for (int i = 0; i < n; i++) if (in[i].z > in[i].w) far_cross = 1;
    if (far_cross && !(attr & (1u << 12))) { g_rej[1]++; rej_log("far", in, n); return; }
    Vtx b1[10], b2[10];
    memcpy(b1, in, sizeof(Vtx) * n);
    int ext = full_viewport(g_viewport) ? g_list_ext[g_cur] : 0;
    g_clip_xw = 256 + 2 * ext;
    int m = n;
    m = clip_plane(b1, m, b2, 2, 1); if (m < 3) { g_rej[2]++; return; }
    m = clip_plane(b2, m, b1, 2, -1); if (m < 3) return;
    m = clip_plane(b1, m, b2, 0, 1); if (m < 3) return;
    m = clip_plane(b2, m, b1, 0, -1); if (m < 3) return;
    m = clip_plane(b1, m, b2, 1, 1); if (m < 3) return;
    m = clip_plane(b2, m, b1, 1, -1); if (m < 3) return;
    /* Vertex RAM (6144 entries) holds only what accepted polygons store: culled and
     * fully clipped polygons cost nothing, and an unclipped strip polygon following
     * another stored one of the same strip shares two vertices with it. */
    int clipped = m != n;
    for (int i = 0; i < n && !clipped; i++) if (memcmp(&b1[i], &in[i], sizeof(Vtx))) clipped = 1;
    int cost = (linked && !clipped && g_prim >= 2) ? n - 2 : m;
    if (g_nverts[g_cur] + cost > MAX_VTXS) { g_rej[3]++; return; }
    g_nverts[g_cur] += cost;
    if (g_prim >= 2 && !clipped) g_strip_linked = 1;
    Poly *p = &g_polys[g_cur][g_npolys[g_cur]];
    p->nin = (u8)(n <= 4 ? n : 0);
    if (n <= 4) memcpy(p->in, in, sizeof(Vtx) * n);
    p->clip_xw = (u16)g_clip_xw;
    p->nv = m;
    p->attr = attr;
    p->tex = g_tex_param;
    p->pltt = g_pltt_base;
    {   /* the polygon itself (texture coordinates, not where the view puts it) */
        u64 h = 1469598103934665603ull;
        #define MIXK(v) (h = (h ^ (u64)(u32)(v)) * 1099511628211ull)
        MIXK(attr); MIXK(g_tex_param); MIXK(g_pltt_base); MIXK(n);
        for (int i = 0; i < n; i++) { MIXK(in[i].s); MIXK(in[i].t); }
        #undef MIXK
        p->key = h | 1; p->clipped = (u8)clipped;
    }
    int alpha = (attr >> 16) & 31;
    int fmt = (g_tex_param >> 26) & 7;
    p->translucent = (alpha > 0 && alpha < 31) || fmt == 1 || fmt == 6;
    p->wbuffer = g_swap_param & 2;
    int x1 = g_viewport & 0xFF, y1 = (g_viewport >> 8) & 0xFF, x2 = (g_viewport >> 16) & 0xFF, y2 = g_viewport >> 24;
    float vw = (float)(x2 - x1 + 1), vh = (float)(y2 - y1 + 1);
    float vx0 = (float)(x1 + g_list_ext[g_cur]), vy0 = (float)(191 - y2);
    p->ymin = 1e9f; p->ymax = -1e9f;
    p->vw = vw; p->vh = vh; p->vx0 = vx0; p->vy0 = vy0;
    for (int i = 0; i < m; i++) {
        Vtx *v = &b1[i];
        if (v->w <= 0) v->w = 1;
        float w = (float)v->w;
        v->sx = ((float)v->x + w) * vw / (2.0f * w) + vx0;
        v->sy = ((float)-v->y + w) * vh / (2.0f * w) + vy0;
        if (p->wbuffer) v->sz = w;
        else {
            float z = (((float)v->z * 16384.0f / w) + 16383.0f) * 512.0f;
            v->sz = z < 0 ? 0 : z > 16777215.0f ? 16777215.0f : z;
        }
        p->v[i] = *v;
        if (v->sy < p->ymin) p->ymin = v->sy;
        if (v->sy > p->ymax) p->ymax = v->sy;
    }
    g_npolys[g_cur]++;
}

/* the same clipping and projection for a polygon made in between two pictures (interp3d.c) */
int gpu3d_project(Poly *p, const Vtx *in, int n) {
    if (n < 3 || n > 4) return 0;
    Vtx b1[10], b2[10];
    memcpy(b1, in, sizeof(Vtx) * n);
    int keep = g_clip_xw; g_clip_xw = p->clip_xw ? p->clip_xw : 256;
    int m = n;
    m = clip_plane(b1, m, b2, 2, 1); if (m >= 3) m = clip_plane(b2, m, b1, 2, -1);
    if (m >= 3) m = clip_plane(b1, m, b2, 0, 1); if (m >= 3) m = clip_plane(b2, m, b1, 0, -1);
    if (m >= 3) m = clip_plane(b1, m, b2, 1, 1); if (m >= 3) m = clip_plane(b2, m, b1, 1, -1);
    g_clip_xw = keep;
    if (m < 3) return 0;
    p->nv = m; p->ymin = 1e9f; p->ymax = -1e9f;
    for (int i = 0; i < m; i++) {
        Vtx *v = &b1[i];
        if (v->w <= 0) v->w = 1;
        float w = (float)v->w;
        v->sx = ((float)v->x + w) * p->vw / (2.0f * w) + p->vx0;
        v->sy = ((float)-v->y + w) * p->vh / (2.0f * w) + p->vy0;
        if (p->wbuffer) v->sz = w;
        else {
            float z = (((float)v->z * 16384.0f / w) + 16383.0f) * 512.0f;
            v->sz = z < 0 ? 0 : z > 16777215.0f ? 16777215.0f : z;
        }
        p->v[i] = *v;
        if (v->sy < p->ymin) p->ymin = v->sy;
        if (v->sy > p->ymax) p->ymax = v->sy;
    }
    return m;
}

/* ------------------------------------------------------------ lighting */
static void do_normal(u32 param) {
    s32 n[3] = {(s32)(param << 22) >> 22, (s32)(param << 12) >> 22, (s32)(param << 2) >> 22};   /* 1.9 */
    if ((g_tex_param >> 30) == 2) {
        g_ts = g_raw_s + (s32)(((s64)n[0] * g_tex.m[0] + (s64)n[1] * g_tex.m[4] + (s64)n[2] * g_tex.m[8]) >> 21);
        g_tt = g_raw_t + (s32)(((s64)n[0] * g_tex.m[1] + (s64)n[1] * g_tex.m[5] + (s64)n[2] * g_tex.m[9]) >> 21);
    }
    u32 lights = g_poly_attr & 15;
    if (!lights) return;
    s32 nt[3];
    for (int i = 0; i < 3; i++)
        nt[i] = (s32)(((s64)n[0] * g_vec.m[0 + i] + (s64)n[1] * g_vec.m[4 + i] + (s64)n[2] * g_vec.m[8 + i]) >> 12);
    s32 col[3] = {g_emission & 31, (g_emission >> 5) & 31, (g_emission >> 10) & 31};
    for (int l = 0; l < 4; l++) {
        if (!(lights & (1 << l))) continue;
        s32 *ld = g_light_dir[l];
        s32 diff = -(ld[0] * nt[0] + ld[1] * nt[1] + ld[2] * nt[2]) >> 10;
        if (diff < 0) diff = 0; if (diff > 255) diff = 255;
        s32 shine = -(((ld[0] >> 1) * nt[0] + (ld[1] >> 1) * nt[1] + ((ld[2] - 0x200) >> 1) * nt[2]) >> 10);
        if (shine < 0) shine = 0; if (shine > 255) shine = 255;
        shine = ((shine * shine) >> 7) - 0x100;
        if (shine < 0) shine = 0;
        if (g_use_shine) shine = g_shine[shine >> 1];
        u16 lc = g_light_col[l];
        for (int k = 0; k < 3; k++) {
            s32 lcc = (lc >> (5 * k)) & 31;
            s32 sp = (g_specular >> (5 * k)) & 31, df = (g_diffuse >> (5 * k)) & 31, am = (g_ambient >> (5 * k)) & 31;
            col[k] += ((sp * lcc * shine) >> 13) + ((df * lcc * diff) >> 13) + ((am * lcc) >> 5);
        }
    }
    g_cr = col[0] > 31 ? 31 : col[0];
    g_cg = col[1] > 31 ? 31 : col[1];
    g_cb = col[2] > 31 ? 31 : col[2];
}

/* ------------------------------------------------------------- commands */
static const u8 g_nparams[256] = {
    [0x10] = 1, [0x11] = 0, [0x12] = 1, [0x13] = 1, [0x14] = 1, [0x15] = 0, [0x16] = 16, [0x17] = 12,
    [0x18] = 16, [0x19] = 12, [0x1A] = 9, [0x1B] = 3, [0x1C] = 3,
    [0x20] = 1, [0x21] = 1, [0x22] = 1, [0x23] = 2, [0x24] = 1, [0x25] = 1, [0x26] = 1, [0x27] = 1,
    [0x28] = 1, [0x29] = 1, [0x2A] = 1, [0x2B] = 1,
    [0x30] = 1, [0x31] = 1, [0x32] = 1, [0x33] = 1, [0x34] = 32,
    [0x40] = 1, [0x41] = 0, [0x50] = 1, [0x60] = 1, [0x70] = 3, [0x71] = 2, [0x72] = 1,
};
static const u8 g_valid[256] = {
    [0x10] = 1, [0x11] = 1, [0x12] = 1, [0x13] = 1, [0x14] = 1, [0x15] = 1, [0x16] = 1, [0x17] = 1,
    [0x18] = 1, [0x19] = 1, [0x1A] = 1, [0x1B] = 1, [0x1C] = 1, [0x20] = 1, [0x21] = 1, [0x22] = 1,
    [0x23] = 1, [0x24] = 1, [0x25] = 1, [0x26] = 1, [0x27] = 1, [0x28] = 1, [0x29] = 1, [0x2A] = 1,
    [0x2B] = 1, [0x30] = 1, [0x31] = 1, [0x32] = 1, [0x33] = 1, [0x34] = 1, [0x40] = 1, [0x41] = 1,
    [0x50] = 1, [0x60] = 1, [0x70] = 1, [0x71] = 1, [0x72] = 1,
};

static void box_test(const u32 *p) {
    s32 x = (s16)p[0], y = (s16)(p[0] >> 16), z = (s16)p[1];
    s32 w = (s16)(p[1] >> 16), h = (s16)p[2], d = (s16)(p[2] >> 16);
    update_clip();
    const s32 *c = g_clip.m;
    int out_all[6] = {1, 1, 1, 1, 1, 1};
    for (int k = 0; k < 8; k++) {
        s64 vx = x + ((k & 1) ? w : 0), vy = y + ((k & 2) ? h : 0), vz = z + ((k & 4) ? d : 0);
        s64 cx = (vx * c[0] + vy * c[4] + vz * c[8] + 0x1000ll * c[12]) >> 12;
        s64 cy = (vx * c[1] + vy * c[5] + vz * c[9] + 0x1000ll * c[13]) >> 12;
        s64 cz = (vx * c[2] + vy * c[6] + vz * c[10] + 0x1000ll * c[14]) >> 12;
        s64 cw = (vx * c[3] + vy * c[7] + vz * c[11] + 0x1000ll * c[15]) >> 12;
        s64 xw = (g_list_ext[g_cur] && full_viewport(g_viewport)) ? cw * (256 + 2 * g_list_ext[g_cur]) / 256 : cw;
        if (cx <= xw) out_all[0] = 0;
        if (cx >= -xw) out_all[1] = 0;
        if (cy <= cw) out_all[2] = 0;
        if (cy >= -cw) out_all[3] = 0;
        if (cz <= cw) out_all[4] = 0;
        if (cz >= -cw) out_all[5] = 0;
    }
    int visible = 1;
    for (int i = 0; i < 6; i++) if (out_all[i]) visible = 0;
    g_regs[0x600 - 0x300] = (g_regs[0x600 - 0x300] & ~2) | (visible ? 2 : 0);
}

static void exec_cmd(u8 cmd, const u32 *p) {
    g_gx_cmds++;
    { static long long at = -2; if (at == -2) { const char *e = getenv("PH_GXLOG"); at = e ? atoll(e) : -1; }
      if (at >= 0 && (long long)g_frames == at) {
          extern u32 g_recent[16]; extern unsigned g_recent_i;
          fprintf(stderr, "[gx] %02x", cmd);
          for (int i = 0; i < g_nparams[cmd]; i++) fprintf(stderr, " %08x", p[i]);
          fprintf(stderr, "  fn %08x\n", g_recent[(g_recent_i - 1) & 15]);
      } }
    switch (cmd) {
    case 0x10: g_mtx_mode = p[0] & 3; break;
    case 0x11:   /* push */
        if (g_mtx_mode == 0) { g_proj_stk[0] = g_proj; if (g_proj_sp++) g_stk_err = 1; }
        else if (g_mtx_mode == 3) { g_tex_stk[0] = g_tex; if (g_tex_sp++) g_stk_err = 1; }
        else {
            if (g_pos_sp >= 31) g_stk_err = 1;
            g_pos_stk[g_pos_sp & 31] = g_pos; g_vec_stk[g_pos_sp & 31] = g_vec;
            g_pos_sp = (g_pos_sp + 1) & 63;
        }
        break;
    case 0x12: {   /* pop */
        if (g_mtx_mode == 0) { if (g_proj_sp) g_proj_sp--; g_proj = g_proj_stk[0]; }
        else if (g_mtx_mode == 3) { if (g_tex_sp) g_tex_sp--; g_tex = g_tex_stk[0]; }
        else {
            s32 n = (s32)(p[0] << 26) >> 26;
            g_pos_sp = (g_pos_sp - n) & 63;
            if (g_pos_sp >= 31) g_stk_err = 1;
            g_pos = g_pos_stk[g_pos_sp & 31]; g_vec = g_vec_stk[g_pos_sp & 31];
        }
        g_clip_dirty = 1;
        break;
    }
    case 0x13: {   /* store */
        if (g_mtx_mode == 0) g_proj_stk[0] = g_proj;
        else if (g_mtx_mode == 3) g_tex_stk[0] = g_tex;
        else { int i = p[0] & 31; if (i == 31) g_stk_err = 1; g_pos_stk[i] = g_pos; g_vec_stk[i] = g_vec; }
        break;
    }
    case 0x14: {   /* restore */
        if (g_mtx_mode == 0) g_proj = g_proj_stk[0];
        else if (g_mtx_mode == 3) g_tex = g_tex_stk[0];
        else { int i = p[0] & 31; if (i == 31) g_stk_err = 1; g_pos = g_pos_stk[i]; g_vec = g_vec_stk[i]; }
        g_clip_dirty = 1;
        break;
    }
    case 0x15: { Mat m; mat_ident(&m); mtx_load(&m); break; }
    case 0x16: { Mat m; for (int i = 0; i < 16; i++) m.m[i] = (s32)p[i]; mtx_load(&m); break; }
    case 0x17: {
        Mat m;
        for (int r = 0; r < 4; r++) { for (int k = 0; k < 3; k++) m.m[r * 4 + k] = (s32)p[r * 3 + k]; m.m[r * 4 + 3] = r == 3 ? 0x1000 : 0; }
        mtx_load(&m);
        break;
    }
    case 0x18: { Mat m; for (int i = 0; i < 16; i++) m.m[i] = (s32)p[i]; mtx_apply_mult(&m); break; }
    case 0x19: {
        Mat m;
        for (int r = 0; r < 4; r++) { for (int k = 0; k < 3; k++) m.m[r * 4 + k] = (s32)p[r * 3 + k]; m.m[r * 4 + 3] = r == 3 ? 0x1000 : 0; }
        mtx_apply_mult(&m);
        break;
    }
    case 0x1A: {
        Mat m;
        mat_ident(&m);
        for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) m.m[r * 4 + k] = (s32)p[r * 3 + k];
        mtx_apply_mult(&m);
        break;
    }
    case 0x1B: {   /* scale: position only in mode 2 */
        Mat m; mat_ident(&m);
        m.m[0] = (s32)p[0]; m.m[5] = (s32)p[1]; m.m[10] = (s32)p[2];
        if (g_mtx_mode == 2) { mat_mul(&g_pos, &m, &g_pos); g_clip_dirty = 1; }
        else mtx_apply_mult(&m);
        break;
    }
    case 0x1C: {
        Mat m; mat_ident(&m);
        m.m[12] = (s32)p[0]; m.m[13] = (s32)p[1]; m.m[14] = (s32)p[2];
        mtx_apply_mult(&m);
        break;
    }
    case 0x20: g_cr = p[0] & 31; g_cg = (p[0] >> 5) & 31; g_cb = (p[0] >> 10) & 31; break;
    case 0x21: do_normal(p[0]); break;
    case 0x22:
        g_raw_s = (s16)p[0]; g_raw_t = (s16)(p[0] >> 16);
        if ((g_tex_param >> 30) == 1) {
            g_ts = (s32)(((s64)g_raw_s * g_tex.m[0] + (s64)g_raw_t * g_tex.m[4] + g_tex.m[8] + g_tex.m[12]) >> 12);
            g_tt = (s32)(((s64)g_raw_s * g_tex.m[1] + (s64)g_raw_t * g_tex.m[5] + g_tex.m[9] + g_tex.m[13]) >> 12);
        } else { g_ts = g_raw_s; g_tt = g_raw_t; }
        break;
    case 0x23: g_vx = (s16)p[0]; g_vy = (s16)(p[0] >> 16); g_vz = (s16)p[1]; submit_vertex(); break;
    case 0x24:
        g_vx = (s32)(p[0] << 22) >> 22 << 6; g_vy = (s32)(p[0] << 12) >> 22 << 6; g_vz = (s32)(p[0] << 2) >> 22 << 6;
        submit_vertex();
        break;
    case 0x25: g_vx = (s16)p[0]; g_vy = (s16)(p[0] >> 16); submit_vertex(); break;
    case 0x26: g_vx = (s16)p[0]; g_vz = (s16)(p[0] >> 16); submit_vertex(); break;
    case 0x27: g_vy = (s16)p[0]; g_vz = (s16)(p[0] >> 16); submit_vertex(); break;
    case 0x28:
        g_vx += (s32)(p[0] << 22) >> 22; g_vy += (s32)(p[0] << 12) >> 22; g_vz += (s32)(p[0] << 2) >> 22;
        g_vx = (s16)g_vx; g_vy = (s16)g_vy; g_vz = (s16)g_vz;
        submit_vertex();
        break;
    case 0x29: g_poly_attr = p[0]; break;
    case 0x2A: g_tex_param = p[0]; break;
    case 0x2B: g_pltt_base = p[0] & 0x1FFF; break;
    case 0x30:
        g_diffuse = p[0] & 0x7FFF; g_ambient = (p[0] >> 16) & 0x7FFF;
        if (p[0] & 0x8000) { g_cr = g_diffuse & 31; g_cg = (g_diffuse >> 5) & 31; g_cb = (g_diffuse >> 10) & 31; }
        break;
    case 0x31: g_specular = p[0] & 0x7FFF; g_emission = (p[0] >> 16) & 0x7FFF; g_use_shine = (p[0] >> 15) & 1; break;
    case 0x32: {
        int l = p[0] >> 30;
        s32 d[3] = {(s32)(p[0] << 22) >> 22, (s32)(p[0] << 12) >> 22, (s32)(p[0] << 2) >> 22};
        for (int i = 0; i < 3; i++)
            g_light_dir[l][i] = (s32)(((s64)d[0] * g_vec.m[0 + i] + (s64)d[1] * g_vec.m[4 + i] + (s64)d[2] * g_vec.m[8 + i]) >> 12);
        break;
    }
    case 0x33: g_light_col[p[0] >> 30] = p[0] & 0x7FFF; break;
    case 0x34: for (int i = 0; i < 32; i++) for (int k = 0; k < 4; k++) g_shine[i * 4 + k] = (p[i] >> (8 * k)) & 0xFF; break;
    case 0x40:
        g_prim = p[0] & 3; g_nstrip = 0; g_strip_parity = 0; g_strip_linked = 0;
        g_poly_attr_latched = g_poly_attr;
        break;
    case 0x41: break;
    case 0x50:
        g_swap_pending = 1; g_swap_param = p[0] & 3;
        /* polygons submitted from now on belong to the next frame */
        g_render_param = g_swap_param;
        g_cur ^= 1;
        g_npolys[g_cur] = 0; g_nverts[g_cur] = 0;
        if (g_3d_union) g_clip_dirty = 1;   /* (the next list may be the other half) */
        g_list_ext[g_cur] = wide3d_ext();
        break;
    case 0x60: g_viewport = p[0]; break;
    case 0x70: box_test(p); { static int on = -1; if (on < 0) on = getenv("PH_TESTLOG") != NULL; if (on) { extern u32 g_recent[16]; extern unsigned g_recent_i; LOG(0, "boxtest f%llu fn %08x %08x\n", (unsigned long long)g_frames, g_recent[(g_recent_i - 1) & 15], g_recent[(g_recent_i - 2) & 15]); } } break;
    case 0x71: { { static int on = -1; if (on < 0) on = getenv("PH_TESTLOG") != NULL; if (on) { extern u32 g_recent[16]; extern unsigned g_recent_i; LOG(0, "postest f%llu fn %08x %08x\n", (unsigned long long)g_frames, g_recent[(g_recent_i - 1) & 15], g_recent[(g_recent_i - 2) & 15]); } }
        g_vx = (s16)p[0]; g_vy = (s16)(p[0] >> 16); g_vz = (s16)p[1];
        update_clip();
        const s32 *c = g_clip.m;
        s64 x = g_vx, y = g_vy, z = g_vz;
        for (int i = 0; i < 4; i++) {
            s32 r = (s32)((x * c[i] + y * c[4 + i] + z * c[8 + i] + 0x1000ll * c[12 + i]) >> 12);
            memcpy(&g_regs[0x620 - 0x300 + i * 4], &r, 4);
        }
        break;
    }
    case 0x72: {
        s32 d[3] = {(s32)(p[0] << 22) >> 22 << 3, (s32)(p[0] << 12) >> 22 << 3, (s32)(p[0] << 2) >> 22 << 3};
        for (int i = 0; i < 3; i++) {
            s32 r = (s32)(((s64)d[0] * g_vec.m[0 + i] + (s64)d[1] * g_vec.m[4 + i] + (s64)d[2] * g_vec.m[8 + i]) >> 12);
            s16 hw = (s16)((r << 19) >> 19);
            memcpy(&g_regs[0x630 - 0x300 + i * 2], &hw, 2);
        }
        break;
    }
    default: break;
    }
}

/* FIFO / command-port front end */
static u32 g_fifo_cmds;     /* remaining packed command bytes */
static int g_fifo_ncmds;
static u8 g_cur_cmd;
static u32 g_params[32];
static int g_nparam, g_need;

static void fifo_next_cmd(void) {
    while (g_fifo_ncmds > 0) {
        g_cur_cmd = g_fifo_cmds & 0xFF;
        g_fifo_cmds >>= 8;
        g_fifo_ncmds--;
        g_need = g_nparams[g_cur_cmd];
        g_nparam = 0;
        if (g_need) return;
        if (g_valid[g_cur_cmd]) exec_cmd(g_cur_cmd, g_params);
    }
    g_need = 0;
}

static void fifo_write(u32 v) {
    if (g_need) {
        g_params[g_nparam++] = v;
        if (g_nparam == g_need) { exec_cmd(g_cur_cmd, g_params); g_need = 0; fifo_next_cmd(); }
        return;
    }
    /* a new packed command word */
    g_fifo_cmds = v;
    g_fifo_ncmds = 4;
    /* trailing zero bytes are padding */
    while (g_fifo_ncmds > 1 && !((g_fifo_cmds >> ((g_fifo_ncmds - 1) * 8)) & 0xFF)) g_fifo_ncmds--;
    fifo_next_cmd();
}

static u8 g_port_cmd;
static int g_port_n;
static u32 g_port_params[32];
static void port_write(u8 cmd, u32 v) {
    if (!g_valid[cmd]) return;
    int need = g_nparams[cmd];
    if (need == 0) { exec_cmd(cmd, g_port_params); return; }
    if (g_port_cmd != cmd) { g_port_cmd = cmd; g_port_n = 0; }
    g_port_params[g_port_n++] = v;
    if (g_port_n == need) { exec_cmd(cmd, g_port_params); g_port_n = 0; }
}

/* ------------------------------------------------------- register I/O */
void gx_update_irq(void) { if (g_gxstat_irq) irq9_raise(IRQ_GXFIFO); }

void gx_reset(void) {
    memset(g_regs, 0, sizeof g_regs);
    mat_ident(&g_proj); mat_ident(&g_pos); mat_ident(&g_vec); mat_ident(&g_tex);
    g_clip_dirty = 1;
}

/* polygons in the last finished list (0: the 3D layer shows nothing) */
int gpu3d_last_polys(void) { return g_npolys[g_cur ^ 1]; }
u32 gx_read(u32 a, int n) {
    u32 o = a & 0xFFF;
    u32 v = 0;
    if (o >= 0x600 && o < 0x604) {
        u32 st = (g_regs[0x600 - 0x300] & 3) | ((u32)(g_pos_sp & 31) << 8) | ((u32)(g_proj_sp & 1) << 13) |
                 (g_stk_err ? 0x8000u : 0) | (1u << 25) | (1u << 26) | g_gxstat_irq;
        v = st >> ((o - 0x600) * 8);
    } else if (o >= 0x604 && o < 0x608) {
        u32 rc = (u32)g_npolys[g_cur] | ((u32)g_nverts[g_cur] << 16);
        v = rc >> ((o - 0x604) * 8);
    } else if (o >= 0x640 && o < 0x680) {
        { static int on = -1; if (on < 0) on = getenv("PH_CLIPREADLOG") != NULL;
          if (on) { extern u32 g_recent[16]; extern unsigned g_recent_i; static u64 n; if (n++ < 40 || (n % 5000) == 0) LOG(0, "clipmtx read %03x f%llu fn %08x %08x n=%llu\n", o, (unsigned long long)g_frames, g_recent[(g_recent_i - 1) & 15], g_recent[(g_recent_i - 2) & 15], (unsigned long long)n); } }
        /* The game gets its own clip matrix (position x projection), without the port's zoom or one-camera framing:
         * NNS's billboards read it and load it back as the projection, which would apply the framing twice (bombs
         * on their flowers drawn small and off toward the middle of the boss arenas). */
        Mat raw; mat_mul(&raw, &g_pos, &g_proj);
        memcpy(&v, (u8 *)raw.m + (o - 0x640), n);
        return v;
    } else if (o >= 0x680 && o < 0x6A4) {
        int idx = (o - 0x680) >> 2, r = idx / 3, k = idx % 3;
        v = (u32)g_vec.m[r * 4 + k];
        return v;
    } else if (o >= 0x300 && o < 0x700) memcpy(&v, &g_regs[o - 0x300], n);
    return n == 4 ? v : v & ((1u << (n * 8)) - 1);
}

void gx_write(u32 a, u32 v, int n) {
    u32 o = a & 0xFFF;
    if (o >= 0x600 && o < 0x604) {
        u32 sh = (o - 0x600) * 8;
        u32 w = v << sh;
        if (sh + n * 8 > 30) { g_gxstat_irq = w & 0xC0000000u; gx_update_irq(); }
        if (w & 0x8000) { g_stk_err = 0; g_proj_sp = 0; g_tex_sp = 0; }
        return;
    }
    if (o >= 0x400 && o < 0x440) { fifo_write(v); return; }
    if (o >= 0x440 && o < 0x600) { port_write((u8)((o - 0x400) >> 2), v); return; }
    if (o >= 0x300 && o < 0x700) memcpy(&g_regs[o - 0x300], &v, n);
}

/* ------------------------------------------------------------ rasteriser */
/* The buffers hold either the DS-size frame (192 rows) or the high-resolution one
 * (192 * S rows, S = g_hd_scale), rendered from the same polygons scaled by S for the
 * presentation only (see render_hd). */
#define RH_MAX (192 * HD_SMAX)
#define RW_MAX (448 * HD_SMAX)
static u16 g_color[RH_MAX][RW_MAX];      /* RGB555 */
static u8 g_alpha[RH_MAX][RW_MAX];       /* 0..31 */
static u32 g_depth[RH_MAX][RW_MAX];
/* Anti-aliasing (DISP3DCNT bit 4): opaque pixels on a polygon's left/right edges keep
 * a coverage (0..31) and the pixel they covered is kept as a second layer; the final
 * pass blends the two. A pixel that fails the depth test against a partly covered
 * top pixel is drawn into the second layer instead, so polygons sharing an edge
 * (the inside of a mesh) blend with each other rather than with what's behind. */
static u16 g_color2[RH_MAX][RW_MAX];
static u8 g_alpha2[RH_MAX][RW_MAX];
static u32 g_depth2[RH_MAX][RW_MAX];
static u8 g_cov[RH_MAX][RW_MAX];
static u8 g_attr_id[RH_MAX][RW_MAX];     /* polygon id */
static u8 g_attr_flags[RH_MAX][RW_MAX];  /* bit0 translucent, bit1 fog, bit2 edge */
static u8 g_trans_id[RH_MAX][RW_MAX];

void vram_tex_pages(int pal, u8 **tab, int n);
static u8 *g_tex_pg[32], *g_pal_pg[8];   /* filled at the start of each frame's render */
static inline u8 *texv(u32 off) { off &= 0x7FFFF; return g_tex_pg[off >> 14] + (off & 0x3FFF); }
static inline u16 texpal16(u32 off) { off &= 0x1FFFF; u16 c; memcpy(&c, g_pal_pg[off >> 14] + (off & 0x3FFF), 2); return c; }

/* Returns 15-bit colour, alpha 0..31 (0 = transparent) */
static u16 tex_sample(const Poly *p, s32 s, s32 t, int *alpha) {
    u32 tp = p->tex;
    int fmt = (tp >> 26) & 7;
    int w = 8 << ((tp >> 20) & 7), h = 8 << ((tp >> 23) & 7);
    s >>= 4; t >>= 4;
    if (tp & (1u << 16)) {
        if (tp & (1u << 18)) { s &= (w * 2 - 1); if (s >= w) s = w * 2 - 1 - s; }
        else s &= w - 1;
    } else s = s < 0 ? 0 : s >= w ? w - 1 : s;
    if (tp & (1u << 17)) {
        if (tp & (1u << 19)) { t &= (h * 2 - 1); if (t >= h) t = h * 2 - 1 - t; }
        else t &= h - 1;
    } else t = t < 0 ? 0 : t >= h ? h - 1 : t;
    u32 base = (tp & 0xFFFF) << 3;
    u32 pal = p->pltt << 4;
    int c0t = (tp >> 29) & 1;
    *alpha = 31;
    switch (fmt) {
    case 1: {
        u8 v = *texv(base + t * w + s);
        int a = v >> 5; *alpha = (a << 2) + (a >> 1);
        return texpal16(pal + (v & 31) * 2);
    }
    case 2: {
        u8 v = *texv(base + ((t * w + s) >> 2));
        int ci = (v >> ((s & 3) * 2)) & 3;
        if (c0t && !ci) { *alpha = 0; return 0; }
        return texpal16((p->pltt << 3) + ci * 2);
    }
    case 3: {
        u8 v = *texv(base + ((t * w + s) >> 1));
        int ci = (s & 1) ? v >> 4 : v & 15;
        if (c0t && !ci) { *alpha = 0; return 0; }
        return texpal16(pal + ci * 2);
    }
    case 4: {
        u8 ci = *texv(base + t * w + s);
        if (c0t && !ci) { *alpha = 0; return 0; }
        return texpal16(pal + ci * 2);
    }
    case 5: {   /* 4x4 compressed */
        u32 blk = (t >> 2) * (w >> 2) + (s >> 2);
        u32 bits; memcpy(&bits, texv(base + blk * 4), 4);
        int ci = (bits >> (((t & 3) * 4 + (s & 3)) * 2)) & 3;
        u32 slot = base & 0x3FFFF, palinfo_addr = 0x20000 + ((base & 0x1FFFF) >> 1) + ((base >= 0x40000) ? 0x10000 : 0) + blk * 2;
        (void)slot;
        u16 pinfo; memcpy(&pinfo, texv(palinfo_addr), 2);
        u32 paddr = pal + (pinfo & 0x3FFF) * 4;
        int mode = pinfo >> 14;
        switch (ci) {
        case 0: return texpal16(paddr);
        case 1: return texpal16(paddr + 2);
        case 2:
            if (mode == 0 || mode == 2) return texpal16(paddr + 4);
            {
                u16 a = texpal16(paddr), b = texpal16(paddr + 2);
                if (mode == 1) return (u16)((((a & 31) + (b & 31)) >> 1) | (((((a >> 5) & 31) + ((b >> 5) & 31)) >> 1) << 5) | (((((a >> 10) & 31) + ((b >> 10) & 31)) >> 1) << 10));
                return (u16)((((a & 31) * 5 + (b & 31) * 3) >> 3) | (((((a >> 5) & 31) * 5 + ((b >> 5) & 31) * 3) >> 3) << 5) | (((((a >> 10) & 31) * 5 + ((b >> 10) & 31) * 3) >> 3) << 10));
            }
        default:
            if (mode == 2) return texpal16(paddr + 6);
            if (mode == 3) {
                u16 a = texpal16(paddr), b = texpal16(paddr + 2);
                return (u16)((((a & 31) * 3 + (b & 31) * 5) >> 3) | (((((a >> 5) & 31) * 3 + ((b >> 5) & 31) * 5) >> 3) << 5) | (((((a >> 10) & 31) * 3 + ((b >> 10) & 31) * 5) >> 3) << 10));
            }
            *alpha = 0; return 0;
        }
    }
    case 6: {
        u8 v = *texv(base + t * w + s);
        *alpha = v >> 3;
        return texpal16(pal + (v & 7) * 2);
    }
    case 7: {
        u16 c; memcpy(&c, texv(base + (t * w + s) * 2), 2);
        if (!(c & 0x8000)) *alpha = 0;
        return c & 0x7FFF;
    }
    }
    return 0x7FFF;
}

typedef struct { float x, z, iw, r, g, b, s, t; } Edge;

/* An edge shared by two polygons must give the same x on both, whichever way
 * round each polygon lists it, or pixels go missing (or doubled) along it: edges
 * are always interpolated from their upper vertex. */
#define EDGE_ORDER(a, b) do { if ((b)->sy < (a)->sy || ((b)->sy == (a)->sy && (b)->sx < (a)->sx)) { const Vtx *t_ = (a); (a) = (b); (b) = t_; } } while (0)
static void interp_edge(const Vtx *a, const Vtx *b, float y, Edge *e) {
    EDGE_ORDER(a, b);
    float dy = b->sy - a->sy;
    float t = dy != 0 ? (y - a->sy) / dy : 0;
    float iwa = 1.0f / (float)a->w, iwb = 1.0f / (float)b->w;
    e->x = a->sx + (b->sx - a->sx) * t;
    e->z = a->sz + (b->sz - a->sz) * t;
    e->iw = iwa + (iwb - iwa) * t;
    e->r = a->r * iwa + (b->r * iwb - a->r * iwa) * t;
    e->g = a->g * iwa + (b->g * iwb - a->g * iwa) * t;
    e->b = a->b * iwa + (b->b * iwb - a->b * iwa) * t;
    e->s = a->s * iwa + (b->s * iwb - a->s * iwa) * t;
    e->t = a->t * iwa + (b->t * iwb - a->t * iwa) * t;
}

static int g_rw = 256, g_rh = 192, g_rs = 1;   /* size being rendered (g_rs: the scale) */
/* the high-resolution 3D picture (front: the one the 2D engine's picture of this frame
 * goes with; back: being rendered) */
int g_hd_scale = 1;
int g_hd_lowered;   /* set when the scale was lowered for speed (the frontend says so) */
u64 g_hd_used;   /* the last frame the presentation used the high-resolution picture */
u16 g_3d_hd[2][192 * HD_SMAX][448 * HD_SMAX];
u8 g_3d_hd_alpha[2][192 * HD_SMAX][448 * HD_SMAX];
int g_3d_hd_w[2], g_3d_hd_s[2], g_3d_hd_ext[2], g_hd_back = 1, g_hd_front;
int g_3d_hd_card[2];   /* the picture is (also) on the graphics card (gl3d.c's output picture of that number) */

/* Pixel span [x0, x1) a polygon covers on the scanline at fy (0 if none). */
static int poly_span(const Poly *p, float fy, int *x0, int *x1) {
    float lx = 1e9f, rx = -1e9f; int found = 0;
    for (int i = 0; i < p->nv; i++) {
        const Vtx *a = &p->v[i], *b = &p->v[(i + 1) % p->nv];
        EDGE_ORDER(a, b);
        float ya = a->sy, yb = b->sy;
        if ((fy < ya && fy < yb) || (fy >= ya && fy >= yb)) continue;
        float t = (fy - ya) / (yb - ya), x = a->sx + (b->sx - a->sx) * t;
        if (x < lx) lx = x;
        if (x > rx) rx = x;
        found = 1;
    }
    if (!found) return 0;
    *x0 = (int)ceilf(lx - 0.5f); *x1 = (int)ceilf(rx - 0.5f);
    if (*x1 <= *x0) *x1 = *x0 + 1;
    return 1;
}

static int poly_xrange(const Poly *p, float fy, float *lx, float *rx) {
    *lx = 1e9f; *rx = -1e9f; int found = 0;
    for (int i = 0; i < p->nv; i++) {
        const Vtx *a = &p->v[i], *b = &p->v[(i + 1) % p->nv];
        EDGE_ORDER(a, b);
        float ya = a->sy, yb = b->sy;
        if ((fy < ya && fy < yb) || (fy > ya && fy > yb) || ya == yb) continue;
        float x = a->sx + (b->sx - a->sx) * (fy - ya) / (yb - ya);
        if (x < *lx) *lx = x;
        if (x > *rx) *rx = x;
        found = 1;
    }
    return found;
}

static u8 g_stencil[RH_MAX][RW_MAX];

enum { N_MEMO = 1024 };
static struct { u32 tex, pltt; u64 hash; const TexRepl *r; u64 frame; } g_tex_memo[N_MEMO];   /* attach_replacements */
/* scratch the save states skip (state.c): every frame rewrites it before use */
static u32 g_dump_img[1024 * 1024];
static u16 g_edge[RH_MAX][RW_MAX];
static Poly g_scaled[MAX_POLYS];
int gpu2d_scratch_regions(void **ptr, size_t *size, int max);
int gpu_scratch_regions(void **ptr, size_t *size, int max) {
    int n = 0;
#define CUT(v) do { if (n < max) { ptr[n] = (void *)&(v); size[n] = sizeof(v); n++; } } while (0)
    CUT(g_dump_img); CUT(g_edge); CUT(g_scaled); CUT(g_stencil); CUT(g_depth); CUT(g_cov);
    CUT(g_color); CUT(g_alpha); CUT(g_3d_hd); CUT(g_3d_hd_alpha); CUT(g_union); CUT(g_mapped);
    CUT(g_attr_id); CUT(g_attr_flags); CUT(g_trans_id); CUT(g_color2); CUT(g_alpha2); CUT(g_depth2); CUT(g_tex_memo);
#undef CUT
    return n + gpu2d_scratch_regions(ptr + n, size + n, max - n);
}
/* A band's own state (each band of rows is drawn by one thread at a time). Passed
 * along, not thread-local: Windows builds (MinGW) emulate thread-local variables
 * with a function call per use, which in the rasteriser's loops cost whole frames. */
typedef struct {
    int band0, band1;   /* the rows this band draws */
    int prev_mask;
    int cov_n;
    float cov_a[10], cov_b[10], cov_c[10];   /* side(px,py) = a*px + b*py + c, > 0 inside */
    u8 cov_tie[10];                          /* a sample exactly on the edge is inside */
} Band3;

/* Share of pixel (x, y) inside the polygon set up by cov_setup, 0..31, from 4x4
 * samples. Each edge's side test is computed from its upper vertex, so two
 * polygons sharing an edge get the same numbers and split every sample between
 * them exactly. */
static void cov_setup(Band3 *bd, const Poly *p, float area) {
    bd->cov_n = p->nv;
    for (int k = 0; k < p->nv; k++) {
        const Vtx *a = &p->v[k], *b = &p->v[(k + 1) % p->nv];
        int flip = 0;
        if (b->sy < a->sy || (b->sy == a->sy && b->sx < a->sx)) { const Vtx *t = a; a = b; b = t; flip = 1; }
        float A = -(b->sy - a->sy), B = b->sx - a->sx, C = (b->sy - a->sy) * a->sx - (b->sx - a->sx) * a->sy;
        float sgn = ((area > 0) != flip) ? 1.0f : -1.0f;   /* make "inside" positive */
        bd->cov_a[k] = A * sgn; bd->cov_b[k] = B * sgn; bd->cov_c[k] = C * sgn;
        bd->cov_tie[k] = !flip;   /* the edge's samples go to one of its two polygons */
    }
}
static int pixel_coverage(const Band3 *B, int x, int y) {
    int n = 0;
    for (int j = 0; j < 4; j++) {
        float py = y + (j + 0.5f) * 0.25f;
        for (int i = 0; i < 4; i++) {
            float px = x + (i + 0.5f) * 0.25f;
            int in = 1;
            for (int k = 0; k < B->cov_n; k++) {
                float c = B->cov_a[k] * px + B->cov_b[k] * py + B->cov_c[k];
                if (c < 0 || (c == 0 && !B->cov_tie[k])) { in = 0; break; }
            }
            n += in;
        }
    }
    return n == 16 ? 31 : (n * 31 + 8) / 16;
}
static u16 repl_sample(const Poly *p, s32 s, s32 t, int *alpha);
static void render_poly(Band3 *B, const Poly *p, u32 disp3d) {
    int alpha = (p->attr >> 16) & 31;
    int mode = (p->attr >> 4) & 3;
    int polyid = (p->attr >> 24) & 63;
    int texfmt = (disp3d & 1) ? (p->tex >> 26) & 7 : 0;
    int wire = alpha == 0;
    if (wire) alpha = 31;
    int depth_eq = p->attr & (1u << 14);
    int y0 = (int)ceilf(p->ymin - 0.5f), y1 = (int)ceilf(p->ymax - 0.5f);
    if (y0 < 0) y0 = 0;
    if (y1 > g_rh) y1 = g_rh;
    int b0 = B->band0, b1 = B->band1 < g_rh ? B->band1 : g_rh;   /* this thread's rows */
    /* Shadow volumes (polygon mode 3): a mask polygon (id 0) draws nothing and marks
     * the stencil where it FAILS the depth test (the volume's back faces behind the
     * scene); a shadow polygon (id != 0) then draws only on marked pixels, and never
     * over pixels of its own caster (same opaque polygon id). Consecutive masks build
     * one stencil; it is cleared when a mask follows any other polygon. */
    u8 (*stencil)[RW_MAX] = g_stencil;
    int is_mask = mode == 3 && polyid == 0, is_shadow = mode == 3 && polyid != 0;
    if (is_mask) { if (!B->prev_mask) for (int y = B->band0; y < B->band1 && y < g_rh; y++) memset(g_stencil[y], 0, (size_t)g_rw); B->prev_mask = 1; }
    else B->prev_mask = 0;
    static int noaa = -1; if (noaa < 0) noaa = getenv("PH_NOAA") != NULL;   /* debug */
    int aa = (disp3d & 0x10) && !wire && alpha == 31 && mode != 3 && !noaa;
    /* With AA every pixel the polygon touches is drawn, each with the share of it
     * the polygon covers (4x4 samples, tested against edges computed the same way
     * for both polygons sharing them, so their shares add up). Fully covered
     * pixels are plain; a partly covered pixel keeps what it was drawn over (pushed
     * under it), a polygon behind it can still go under it, and at the end it is
     * blended with what is under it. Inside a model the shares of neighbouring
     * polygons fill each pixel exactly; on its outline the scene behind shows. */
    int ry0 = y0, ry1 = y1;
    float area = 0;
    if (aa) {
        ry0 = (int)floorf(p->ymin); ry1 = (int)ceilf(p->ymax);
        if (ry0 < 0) ry0 = 0;
        if (ry1 > g_rh) ry1 = g_rh;
        for (int i = 0; i < p->nv; i++) {
            const Vtx *a = &p->v[i], *b = &p->v[(i + 1) % p->nv];
            area += a->sx * b->sy - b->sx * a->sy;
        }
        if (area == 0) aa = 0, ry0 = y0, ry1 = y1;
        else cov_setup(B, p, area);
    }
    if (ry0 < b0) ry0 = b0;
    if (ry1 > b1) ry1 = b1;
    for (int y = ry0; y < ry1; y++) {
        float fy = y + 0.5f;
        int center_row = y >= y0 && y < y1;
        /* attributes are interpolated along a scanline inside the polygon */
        float fa = fy;
        if (fa <= p->ymin) fa = p->ymin + 0.001f;
        if (fa >= p->ymax) fa = p->ymax - 0.001f;
        Edge l = {1e9f}, r = {-1e9f};
        int found = 0;
        for (int i = 0; i < p->nv; i++) {
            const Vtx *a = &p->v[i], *b = &p->v[(i + 1) % p->nv];
            float ya = a->sy, yb = b->sy;
            if ((fa < ya && fa < yb) || (fa >= ya && fa >= yb)) continue;
            Edge e;
            interp_edge(a, b, fa, &e);
            if (e.x < l.x) l = e;
            if (e.x > r.x) r = e;
            found = 1;
        }
        if (!found) continue;
        int x0 = (int)ceilf(l.x - 0.5f), x1 = (int)ceilf(r.x - 0.5f);
        if (x1 <= x0) x1 = x0 + 1;
        if (!center_row) x1 = x0;   /* no pixel centre on this row is inside */
        /* Edge pixels (what edge marking outlines, as on hardware): the polygon's top
         * and bottom rows, and on other rows the run each side edge sweeps across
         * between this scanline and its neighbours. Interior pixels are never edges,
         * even where a partly transparent texture leaves them as the only opaque ones. */
        /* (at a higher resolution, g_rs pixels: an outline as thick as the DS's) */
        int el = x0 + g_rs, er = x1 - g_rs;
        if (!(disp3d & 0x30)) { el = x0; er = x1; }   /* (only edge marking and anti-aliasing use them) */
        else if (y < y0 + g_rs || y >= y1 - g_rs) { el = x1; er = x0; }
        else {
            int a0, a1;
            if (poly_span(p, fy - g_rs, &a0, &a1)) { if (a0 + g_rs - 1 > el) el = a0 + g_rs - 1; if (a1 - g_rs + 1 < er) er = a1 - g_rs + 1; }
            if (poly_span(p, fy + g_rs, &a0, &a1)) { if (a0 + g_rs - 1 > el) el = a0 + g_rs - 1; if (a1 - g_rs + 1 < er) er = a1 - g_rs + 1; }
        }
        int xs = x0, xe = x1, in0 = x0, in1 = x1;   /* [in0, in1): certainly fully covered */
        if (aa) {
            float lmin = 1e9f, lmax = -1e9f, rmin = 1e9f, rmax = -1e9f, lt, rt;
            for (int k = 0; k < 2; k++)
                if (poly_xrange(p, (float)y + (k ? 0.9999f : 0.0001f), &lt, &rt)) {
                    if (lt < lmin) lmin = lt; if (lt > lmax) lmax = lt;
                    if (rt < rmin) rmin = rt; if (rt > rmax) rmax = rt;
                }
            for (int i = 0; i < p->nv; i++) {   /* vertices inside the row bound it too */
                const Vtx *v = &p->v[i];
                if (v->sy < y || v->sy > y + 1) continue;
                if (v->sx < lmin) lmin = v->sx; if (v->sx > lmax) lmax = v->sx;
                if (v->sx < rmin) rmin = v->sx; if (v->sx > rmax) rmax = v->sx;
            }
            if (lmin > rmax) continue;
            xs = (int)floorf(lmin); xe = (int)ceilf(rmax);
            in0 = (int)ceilf(lmax); in1 = (int)floorf(rmin);
            if (!center_row) in1 = in0;
        }
        if (xs < 0) xs = 0;
        if (xe > g_rw) xe = g_rw;
        float span = r.x - l.x, ispan = span > 0 ? 1.0f / span : 0;
        for (int x = xs; x < xe; x++) {
            int cov = 31, aa_edge = 0;
            if (aa && !(x >= in0 && x < in1)) {
                cov = pixel_coverage(B, x, y);
                if (!cov) continue;
                aa_edge = cov < 31;
            } else if (x < x0 || x >= x1) continue;
            if (wire && x != x0 && x != x1 - 1 && y != y0 && y != y1 - 1) continue;
            float t = ((x + 0.5f) - l.x) * ispan;
            if (t < 0) t = 0; if (t > 1) t = 1;
            float iw = l.iw + (r.iw - l.iw) * t;
            float z = l.z + (r.z - l.z) * t;
            u32 dz = p->wbuffer ? (u32)(1.0f / iw) : (u32)z;
            /* depth test */
            u32 old = g_depth[y][x];
            int pass = depth_eq ? ((dz >= old ? dz - old : old - dz) <= 0x200) : (dz < old);
            if (is_mask) { if (!pass) stencil[y][x] = 1; continue; }
            if (is_shadow && !stencil[y][x]) continue;
            /* behind an edge pixel (the only ones blended with what is under them): it
             * may still be what is under it */
            int under = !pass && aa && (g_attr_flags[y][x] & 0x0C) && !depth_eq && dz < g_depth2[y][x];
            if (!pass && !under) continue;
            float wcorr = 1.0f / iw;
            int vr = (int)((l.r + (r.r - l.r) * t) * wcorr + 0.5f);
            int vg = (int)((l.g + (r.g - l.g) * t) * wcorr + 0.5f);
            int vb = (int)((l.b + (r.b - l.b) * t) * wcorr + 0.5f);
            vr = vr < 0 ? 0 : vr > 31 ? 31 : vr; vg = vg < 0 ? 0 : vg > 31 ? 31 : vg; vb = vb < 0 ? 0 : vb > 31 ? 31 : vb;
            int cr, cg, cb, ca = alpha;
            /* 6-bit colour math as on hardware */
            int r6 = vr * 2 + (vr ? 1 : 0), g6 = vg * 2 + (vg ? 1 : 0), b6 = vb * 2 + (vb ? 1 : 0);
            if (mode == 2) {   /* toon / highlight */
                u16 toon; memcpy(&toon, &g_regs[0x380 - 0x300 + (vr & 31) * 2], 2);
                int tr = toon & 31, tg = (toon >> 5) & 31, tb = (toon >> 10) & 31;
                if (disp3d & 2) { r6 = vr * 2 + (vr ? 1 : 0); g6 = r6; b6 = r6; }
                else { r6 = tr * 2 + (tr ? 1 : 0); g6 = tg * 2 + (tg ? 1 : 0); b6 = tb * 2 + (tb ? 1 : 0); }
                (void)tg; (void)tb;
            }
            if (texfmt) {
                int ts = (int)((l.s + (r.s - l.s) * t) * wcorr);
                int tt = (int)((l.t + (r.t - l.t) * t) * wcorr);
                int ta;
                u16 tc = p->repl ? repl_sample(p, ts, tt, &ta) : tex_sample(p, ts, tt, &ta);
                int tr6 = (tc & 31) * 2 + ((tc & 31) ? 1 : 0), tg6 = ((tc >> 5) & 31) * 2 + (((tc >> 5) & 31) ? 1 : 0),
                    tb6 = ((tc >> 10) & 31) * 2 + (((tc >> 10) & 31) ? 1 : 0);
                if (mode == 1) {   /* decal */
                    if (ta == 31) { r6 = tr6; g6 = tg6; b6 = tb6; }
                    else if (ta > 0) {
                        r6 = (tr6 * ta + r6 * (31 - ta)) >> 5; g6 = (tg6 * ta + g6 * (31 - ta)) >> 5; b6 = (tb6 * ta + b6 * (31 - ta)) >> 5;
                    }
                } else {
                    r6 = ((tr6 + 1) * (r6 + 1) - 1) >> 6; g6 = ((tg6 + 1) * (g6 + 1) - 1) >> 6; b6 = ((tb6 + 1) * (b6 + 1) - 1) >> 6;
                    ca = ((ta + 1) * (alpha + 1) - 1) >> 5;
                }
            }
            if (mode == 2 && (disp3d & 2)) {   /* highlight: add toon colour */
                u16 toon; memcpy(&toon, &g_regs[0x380 - 0x300 + (vr & 31) * 2], 2);
                r6 += (toon & 31) * 2; g6 += ((toon >> 5) & 31) * 2; b6 += ((toon >> 10) & 31) * 2;
                if (r6 > 63) r6 = 63; if (g6 > 63) g6 = 63; if (b6 > 63) b6 = 63;
            }
            if (ca == 0) continue;
            if ((disp3d & 4) && ca <= (int)(g_regs[0x340 - 0x300] & 31)) continue;   /* alpha test */
            cr = r6 >> 1; cg = g6 >> 1; cb = b6 >> 1;
            if (under) {
                if (ca == 31) { g_color2[y][x] = (u16)(cr | cg << 5 | cb << 10); g_alpha2[y][x] = 31; g_depth2[y][x] = dz;
                                 g_attr_flags[y][x] = (u8)((g_attr_flags[y][x] & ~0x10) | ((p->attr >> 15) & 1) << 4); }
                continue;
            }
            if (ca == 31) {
                int is_edge_px = x < el || x >= er || x < x0 || x >= x1;
                if (aa) {
                    if (aa_edge || is_edge_px) {   /* an edge pixel: what it covers moves under it */
                        g_color2[y][x] = g_color[y][x]; g_alpha2[y][x] = g_alpha[y][x]; g_depth2[y][x] = g_depth[y][x];
                        g_attr_flags[y][x] = (u8)((g_attr_flags[y][x] & ~0x10) | (g_attr_flags[y][x] & 2) << 3);
                    }
                    g_cov[y][x] = (u8)cov;
                } else g_cov[y][x] = 31;
                g_color[y][x] = (u16)(cr | cg << 5 | cb << 10);
                g_alpha[y][x] = 31;
                g_depth[y][x] = dz;
                g_attr_id[y][x] = (u8)polyid;
                g_attr_flags[y][x] = (u8)((g_attr_flags[y][x] & 0x10) | ((p->attr >> 15) & 1) << 1 | (is_edge_px ? 4 : 0) | (aa_edge ? 8 : 0));
            } else {
                /* translucent: same translucent polygon id never draws twice */
                if ((g_attr_flags[y][x] & 1) && g_trans_id[y][x] == polyid) continue;
                /* a shadow is not cast onto its own caster */
                if (is_shadow && !(g_attr_flags[y][x] & 1) && g_attr_id[y][x] == polyid) continue;
                int alpha_of_src = ca, src_r = cr, src_g = cg, src_b = cb;
                if (disp3d & 8) {
                    u16 d = g_color[y][x];
                    int da = g_alpha[y][x];
                    if (da) {
                        int dr = d & 31, dg = (d >> 5) & 31, db = (d >> 10) & 31;
                        cr = (cr * (ca + 1) + dr * (31 - ca)) >> 5;
                        cg = (cg * (ca + 1) + dg * (31 - ca)) >> 5;
                        cb = (cb * (ca + 1) + db * (31 - ca)) >> 5;
                        if (cr > 31) cr = 31; if (cg > 31) cg = 31; if (cb > 31) cb = 31;
                        ca = ca > da ? ca : da;
                    }
                }
                if ((disp3d & 0x10) && g_cov[y][x] < 31 && g_alpha2[y][x] && (disp3d & 8)) {
                    int sa = alpha_of_src, sr = src_r, sg = src_g, sb = src_b;
                    u16 d = g_color2[y][x];
                    int dr = d & 31, dg = (d >> 5) & 31, db = (d >> 10) & 31;
                    sr = (sr * (sa + 1) + dr * (31 - sa)) >> 5; sg = (sg * (sa + 1) + dg * (31 - sa)) >> 5; sb = (sb * (sa + 1) + db * (31 - sa)) >> 5;
                    g_color2[y][x] = (u16)((sr > 31 ? 31 : sr) | (sg > 31 ? 31 : sg) << 5 | (sb > 31 ? 31 : sb) << 10);
                }
                g_color[y][x] = (u16)(cr | cg << 5 | cb << 10);
                g_alpha[y][x] = (u8)ca;
                if (p->attr & (1u << 11)) g_depth[y][x] = dz;
                g_trans_id[y][x] = (u8)polyid;
                g_attr_flags[y][x] = (u8)((g_attr_flags[y][x] & ~3) | 1 | (((p->attr >> 15) & 1) & ((g_attr_flags[y][x] >> 1) & 1)) << 1);
            }
        }
    }
}

static int poly_cmp_y(const void *a, const void *b) {
    const Poly *p = *(const Poly *const *)a, *q = *(const Poly *const *)b;
    if (p->ymax != q->ymax) return p->ymax < q->ymax ? -1 : 1;
    if (p->ymin != q->ymin) return p->ymin < q->ymin ? -1 : 1;
    return p < q ? -1 : p > q;
}

static void render_list(const Poly *const *order, int nt, u32 disp3d, int S, int ext);

/* ---- texture packs ----
 * A texture is known by a hash of what it looks like: its format and size, its texel
 * data and the palette colours it can use. */
static u64 hash_bytes(u64 h, u32 off, u32 len, int pal) {
    while (len) {
        u32 page = pal ? (off & 0x1FFFF) : (off & 0x7FFFF), in = 0x4000 - (page & 0x3FFF), n = len < in ? len : in;
        const u8 *q = pal ? g_pal_pg[page >> 14] + (page & 0x3FFF) : g_tex_pg[page >> 14] + (page & 0x3FFF);
        for (u32 i = 0; i < n; i++) { h ^= q[i]; h *= 0x100000001B3ull; }
        off += n; len -= n;
    }
    return h;
}
static u64 tex_hash(const Poly *p) {
    u32 tp = p->tex;
    int fmt = (tp >> 26) & 7, w = 8 << ((tp >> 20) & 7), h = 8 << ((tp >> 23) & 7);
    u32 base = (tp & 0xFFFF) << 3, pal = p->pltt << 4;
    static const int bits[8] = {0, 8, 2, 4, 8, 2, 8, 16}, ncol[8] = {0, 32, 4, 16, 256, 0, 8, 0};
    u64 hh = 0xCBF29CE484222325ull ^ ((u64)fmt << 32) ^ ((u64)w << 40) ^ ((u64)h << 48) ^ ((u64)((tp >> 29) & 1) << 56);
    hh = hash_bytes(hh, base, (u32)(w * h * bits[fmt] / 8), 0);
    if (fmt == 2) hh = hash_bytes(hh, p->pltt << 3, 8, 1);
    else if (ncol[fmt]) hh = hash_bytes(hh, pal, (u32)ncol[fmt] * 2, 1);
    else if (fmt == 5) {   /* 4x4 compressed: the block palette indices, then the colours they use */
        u32 pi = 0x20000 + ((base & 0x1FFFF) >> 1) + ((base >= 0x40000) ? 0x10000 : 0), nb = (u32)(w / 4) * (u32)(h / 4), top = 0;
        hh = hash_bytes(hh, pi, nb * 2, 0);
        for (u32 b = 0; b < nb; b++) { u16 v; memcpy(&v, texv(pi + b * 2), 2); u32 e = (v & 0x3FFF) * 4 + 8; if (e > top) top = e; }
        if (top > 0x4000) top = 0x4000;
        hh = hash_bytes(hh, pal, top, 1);
    }
    return hh;
}
/* this frame's textures: hash, replacement, and (dump mode) the picture written once.
 * The memo holds this run's replacement pointers: the save states leave it alone. */
static void attach_replacements(const Poly *const *order, int nt, u32 disp3d) {
    if ((!g_tex_packs && !g_tex_dump) || !(disp3d & 1)) { for (int i = 0; i < nt; i++) ((Poly *)order[i])->repl = NULL; return; }
    enum { N = N_MEMO };
#define memo g_tex_memo
    for (int i = 0; i < nt; i++) {
        Poly *p = (Poly *)order[i];
        p->repl = NULL;
        int fmt = (p->tex >> 26) & 7;
        if (!fmt) continue;
        u32 key = (p->tex & 0x3FFFFFFFu) ^ (p->tex >> 30), k = ((key * 2654435761u) ^ (p->pltt * 40503u)) & (N - 1);
        if (memo[k].frame != g_frames + 1 || memo[k].tex != (p->tex & 0x3FF0FFFFu) || memo[k].pltt != p->pltt) {
            memo[k].tex = p->tex & 0x3FF0FFFFu; memo[k].pltt = p->pltt; memo[k].frame = g_frames + 1;
            memo[k].hash = tex_hash(p);
            memo[k].r = texpack_find(memo[k].hash);
            if (g_tex_dump && !texpack_dumped(memo[k].hash)) {   /* the texture as the DS decodes it */
                int w = 8 << ((p->tex >> 20) & 7), h = 8 << ((p->tex >> 23) & 7);
                u32 *img = g_dump_img;
                for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                    int a; u16 c = tex_sample(p, x << 4, y << 4, &a);
                    u32 r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                    img[y * w + x] = (u32)(a * 255 / 31) << 24 | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
                }
                texpack_dump(memo[k].hash, img, w, h);
            }
        }
        p->repl = memo[k].r;
    }
}
#undef memo
/* a replacement's texel for texture coordinates s, t (1/16 texel of the original),
 * with the polygon's repeat / mirror / clamp */
static u16 repl_sample(const Poly *p, s32 s, s32 t, int *alpha) {
    const TexRepl *r = p->repl;
    u32 tp = p->tex;
    int w = 8 << ((tp >> 20) & 7), h = 8 << ((tp >> 23) & 7);
    s64 X = ((s64)s * r->w) / (16 * w), Y = ((s64)t * r->h) / (16 * h);
    if (s < 0) X = ((s64)s * r->w - 16 * w + 1) / (16 * w);
    if (t < 0) Y = ((s64)t * r->h - 16 * h + 1) / (16 * h);
    int RW = r->w, RH = r->h;
    if (tp & (1u << 16)) { if (tp & (1u << 18)) { X &= 0x7FFFFFFF; X %= 2 * RW; if (X >= RW) X = 2 * RW - 1 - X; } else { X %= RW; if (X < 0) X += RW; } }
    else X = X < 0 ? 0 : X >= RW ? RW - 1 : X;
    if (tp & (1u << 17)) { if (tp & (1u << 19)) { Y &= 0x7FFFFFFF; Y %= 2 * RH; if (Y >= RH) Y = 2 * RH - 1 - Y; } else { Y %= RH; if (Y < 0) Y += RH; } }
    else Y = Y < 0 ? 0 : Y >= RH ? RH - 1 : Y;
    const u8 *q = (const u8 *)&r->rgba[Y * RW + X];
    *alpha = q[3] >> 3;
    return (u16)((q[0] >> 3) | (q[1] >> 3) << 5 | (q[2] >> 3) << 10);
}

/* The polygons are drawn by several threads, each over its own band of rows, every
 * one in the same order, so the picture is the same as drawn by one. */
/* (on the worker pool, pool.c: no thread state here, which the save states copy) */
static int g_nrt = 1;   /* bands in the last frame (for the profile line) */
static const Poly *const *g_rt_order; static int g_rt_n; static u32 g_rt_disp;
static u16 g_rt_cc; static u8 g_rt_ca, g_rt_cid, g_rt_cflags; static u32 g_rt_cdepth;   /* the clear values */
static void band_draw(int k, int n) {
    Band3 band, *B = &band;
    B->band0 = g_rh * k / n; B->band1 = g_rh * (k + 1) / n;
    for (int y = B->band0; y < B->band1; y++)
        for (int x = 0; x < g_rw; x++) {
            g_color[y][x] = g_rt_cc; g_alpha[y][x] = g_rt_ca; g_depth[y][x] = g_rt_cdepth;
            g_attr_id[y][x] = g_rt_cid; g_attr_flags[y][x] = g_rt_cflags; g_trans_id[y][x] = 0xFF;
            g_color2[y][x] = g_rt_cc; g_alpha2[y][x] = g_rt_ca; g_depth2[y][x] = g_rt_cdepth; g_cov[y][x] = 31;
        }
    B->prev_mask = 0;
    for (int i = 0; i < g_rt_n; i++) render_poly(B, g_rt_order[i], g_rt_disp);
}
static void band_job(void *ctx, int k, int n) { (void)ctx; band_draw(k, n); }
int host_cpu_count(void);
#include "perf.h"
void pool_run(void (*fn)(void *, int, int), void *ctx);
static void raster_bands(const Poly *const *order, int nt, u32 disp3d) {
    g_rt_order = order; g_rt_n = nt; g_rt_disp = disp3d;
    { int pool_size(void); g_nrt = pool_size(); }
    void pool_run_n(void (*fn)(void *, int, int), void *ctx, int bands);
    pool_run_n(band_job, NULL, g_nrt);   /* (one band per thread: each band sets up every polygon) */
}
static u64 poly_key(const Poly *p) {
    u64 h = 1469598103934665603ull;
    #define MIXK(v) (h = (h ^ (u64)(u32)(v)) * 1099511628211ull)
    MIXK(p->attr); MIXK(p->tex); MIXK(p->pltt); MIXK(p->nv);
    for (int k = 0; k < p->nv; k++) { MIXK(lroundf(p->v[k].sx * 4)); MIXK(lroundf(p->v[k].sy * 4)); MIXK((s32)p->v[k].sz >> 6); }
    #undef MIXK
    return h | 1;
}
/* g_3d_union: the top half's polygons that the bottom half lacks, mapped into the
 * bottom half's view (see render_frame); g_mapped is declared with g_union */
static double g_umap[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
static int solve4(double A[4][4], double Y[4][4], double X[4][4]) {   /* A X = Y */
    double M[4][8];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { M[i][j] = A[i][j]; M[i][4 + j] = Y[i][j]; }
    for (int c = 0; c < 4; c++) {
        int pr = c; for (int r = c + 1; r < 4; r++) if (fabs(M[r][c]) > fabs(M[pr][c])) pr = r;
        if (fabs(M[pr][c]) < 1e-9) return 0;
        if (pr != c) for (int j = 0; j < 8; j++) { double t = M[c][j]; M[c][j] = M[pr][j]; M[pr][j] = t; }
        for (int r = 0; r < 4; r++) if (r != c) { double f = M[r][c] / M[c][c]; for (int j = 0; j < 8; j++) M[r][j] -= f * M[c][j]; }
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) X[i][j] = M[i][4 + j] / M[i][i];
    return 1;
}
static void map_vtx(const Vtx *a, const Poly *p, Vtx *o) {
    double c[4] = {a->x, a->y, a->z, a->w}, r[4];
    for (int j = 0; j < 4; j++) r[j] = c[0] * g_umap[0][j] + c[1] * g_umap[1][j] + c[2] * g_umap[2][j] + c[3] * g_umap[3][j];
    *o = *a;
    o->x = (s32)r[0]; o->y = (s32)r[1]; o->z = (s32)r[2]; o->w = (s32)r[3] > 0 ? (s32)r[3] : 1;
    float w = (float)o->w;
    o->sx = ((float)o->x + w) * p->vw / (2.0f * w) + p->vx0;
    o->sy = ((float)-o->y + w) * p->vh / (2.0f * w) + p->vy0;
    if (p->wbuffer) o->sz = w;
    else { float z = (((float)o->z * 16384.0f / w) + 16383.0f) * 512.0f; o->sz = z < 0 ? 0 : z > 16777215.0f ? 16777215.0f : z; }
}
int g_union_good = -1;   /* the last fit: 1 the halves are one camera, 0 they aren't (two different shots) */
float g_union_ytop = 3; u64 g_union_ytop_at;   /* the upper screen's reach in the lower view (union_add_top) */
static int fcmp_up(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static void union_add_top(const Poly *B, int nb, const Poly *T, int nt, const Poly **all, int *na) {
    enum { HS = 8192 };
    static u64 keys[HS]; static int idx[HS];
    memset(keys, 0, sizeof keys);
    for (int i = 0; i < nb; i++) {
        u32 j = (u32)B[i].key & (HS - 1);
        while (keys[j] && keys[j] != B[i].key) j = (j + 1) & (HS - 1);
        if (!keys[j]) { keys[j] = B[i].key; idx[j] = i; } else idx[j] = -1;   /* (-1: more than one: not for fitting) */
    }
    /* fit clip_bottom = clip_top x M on polygons both have, unclipped in both. The two
     * lists are a frame apart and share things that moved (the boss, Link, wind) or that
     * hang on each camera (sky pieces): a fit over all of them is pulled off, and
     * judged by that skewed fit most polygons disagreed (Cyclok's fight measured 66 of 97
     * within 0.02 px of a clean fit, but "bad" by the old one-pass test, so the halves
     * were stacked for the rest of the fight). So: fit, keep what lands within the
     * median error (at least 1.5 px), fit again, a few times. A fit that still disagrees
     * keeps the last good map (the cameras change little from frame to frame) */
    enum { MAXP = 1024 };
    static int ti[MAXP], bi[MAXP]; static float perr[MAXP]; static unsigned char use[MAXP];
    int matched = 0, inliers = 0;
    for (int i = 0; i < nt && matched < MAXP; i++) {
        if (T[i].clipped) continue;
        u32 j = (u32)T[i].key & (HS - 1);
        while (keys[j] && keys[j] != T[i].key) j = (j + 1) & (HS - 1);
        if (!keys[j] || idx[j] < 0) continue;
        const Poly *b = &B[idx[j]];
        if (b->clipped || b->nv != T[i].nv) continue;
        ti[matched] = i; bi[matched] = idx[j]; use[matched] = 1; matched++;
    }
    static double keep_map[4][4]; static int have_map;
    double cur[4][4]; memcpy(cur, g_umap, sizeof cur);
    int fitted = 0;
    for (int pass = 0; pass < 5 && matched >= 8; pass++) {
        double A[4][4] = {{0}}, Y[4][4] = {{0}}; int rows = 0;
        for (int m = 0; m < matched; m++) {
            if (!use[m]) continue;
            const Poly *t = &T[ti[m]], *b = &B[bi[m]];
            for (int k = 0; k < t->nv; k++) {
                double c[4] = {t->v[k].x, t->v[k].y, t->v[k].z, t->v[k].w}, d[4] = {b->v[k].x, b->v[k].y, b->v[k].z, b->v[k].w};
                for (int r = 0; r < 4; r++) for (int q = 0; q < 4; q++) { A[r][q] += c[r] * c[q]; Y[r][q] += c[r] * d[q]; }
                rows++;
            }
        }
        double X[4][4];
        if (rows < 24 || !solve4(A, Y, X)) break;
        memcpy(g_umap, X, sizeof X); fitted = 1;
        float sorted[MAXP]; int ns = 0;
        for (int m = 0; m < matched; m++) {
            const Poly *t = &T[ti[m]], *b = &B[bi[m]]; float e = 0;
            for (int k = 0; k < t->nv; k++) { Vtx mv; map_vtx(&t->v[k], t, &mv); e = fmaxf(e, fabsf(mv.sx - b->v[k].sx) + fabsf(mv.sy - b->v[k].sy)); }
            perr[m] = e; sorted[ns++] = e;
        }
        /* the median error, by partial selection */
        for (int a = 0; a <= ns / 2; a++) { int mi = a; for (int c = a + 1; c < ns; c++) if (sorted[c] < sorted[mi]) mi = c; float tmp = sorted[a]; sorted[a] = sorted[mi]; sorted[mi] = tmp; }
        float lim = fmaxf(1.5f, sorted[ns / 2]);
        inliers = 0;
        for (int m = 0; m < matched; m++) { use[m] = perr[m] <= lim; inliers += perr[m] <= 1.5f; }
    }
    /* one camera if enough shared polygons land where the other half has them */
    g_union_good = fitted && inliers >= 8 && inliers * 10 >= matched * 5;
    if (g_union_good) {
        memcpy(keep_map, g_umap, sizeof keep_map); have_map = 1;
        /* how high the upper screen's picture reaches in the lower camera's view: its
         * vertices that the upper screen showed, mapped, in the lower screen's own units
         * (1 = its top edge). single.c fits the view to it, so what the upper screen
         * showed (the ring, a boss high up) is in the picture and nothing more */
        static float ys[2 * MAXP]; int ny = 0;
        float s = g_3d_view_sy, c = g_3d_view_cy;
        for (int i = 0; i < nt && ny < 2 * MAXP; i++)
            for (int k = 0; k < T[i].nv && ny < 2 * MAXP; k++) {
                const Vtx *v = &T[i].v[k]; if (v->w <= 0) continue;
                float tx = (float)v->x / v->w * g_3d_view_sx, ty = (float)v->y / v->w * s - c;   /* the upper screen's own units */
                if (tx < -1 || tx > 1 || ty < -1 || ty > 1) continue;
                Vtx m; map_vtx(v, &T[i], &m); if (m.w <= 0) continue;
                ys[ny++] = (float)m.y / m.w * s + c;
            }
        if (ny >= 16) {   /* nearly the top (a few stray far vertices aside) */
            qsort(ys, (size_t)ny, sizeof ys[0], fcmp_up);
            g_union_ytop = ys[ny * 995 / 1000]; g_union_ytop_at = g_frames;
        }
    }
    else if (have_map) memcpy(g_umap, keep_map, sizeof keep_map);
    else { memcpy(g_umap, cur, sizeof cur); return; }   /* no map yet: the lower view alone */
    { static int ul = -1; if (ul < 0) ul = getenv("PH_UNIONLOG") != NULL;
      if (ul && g_frames % 30 == 0) fprintf(stderr, "[union-fit] f%llu matched %d inliers %d good %d\n", (unsigned long long)g_frames, matched, inliers, g_union_good); }
    /* what only the top list has */
    int nm = 0;
    for (int i = 0; i < nt && *na < MAX_POLYS; i++) {
        u32 j = (u32)T[i].key & (HS - 1);
        while (keys[j] && keys[j] != T[i].key) j = (j + 1) & (HS - 1);
        if (keys[j]) continue;
        Poly *q = &g_mapped[nm++]; *q = T[i];
        q->ymin = 1e9f; q->ymax = -1e9f;
        for (int k = 0; k < q->nv; k++) {
            map_vtx(&T[i].v[k], &T[i], &q->v[k]);
            if (q->v[k].sy < q->ymin) q->ymin = q->v[k].sy;
            if (q->v[k].sy > q->ymax) q->ymax = q->v[k].sy;
        }
        all[(*na)++] = q;
    }
}
static void render_frame(void) {
    vram_tex_pages(0, g_tex_pg, 32);
    vram_tex_pages(1, g_pal_pg, 8);
    u32 disp3d = *(u16 *)&g_io9[0x60];
    int list = 1 - g_cur;
    int ext = g_list_ext[list];
    int n = g_npolys[list];
    static const Poly *order[2 * MAX_POLYS];
    static const Poly *all[2 * MAX_POLYS];
    int na = 0;
    for (int i = 0; i < n; i++) all[na++] = &g_polys[list][i];
    g_last_list = list;
    if (g_3d_union && g_list_half[list] >= 0) {
        /* One camera: the picture is always the lower half's view of the whole scene
         * (both lists hold the whole scene: their clip spaces were widened). The upper
         * half's view is the same camera tilted, so its polygons map into the lower
         * view by one linear map of clip space, fitted each frame on the polygons
         * both lists have; what only the upper list has (things the game draws on the
         * top screen only, like a boss high up) is mapped and added. */
        int h = g_list_half[list], o = 1 - h;
        { static long long at = -2; if (at == -2) { const char *e = getenv("PH_UNIONDUMP"); at = e ? atoll(e) : -1; }
          if (at >= 0 && (long long)g_frames >= at && (long long)g_frames < at + 2) {
            char fn[64]; snprintf(fn, sizeof fn, "/tmp/uniondump_%d.txt", h); FILE *f = fopen(fn, "w");
            if (f) { for (int i = 0; i < n; i++) { const Poly *q = &g_polys[list][i]; fprintf(f, "%08x %08x %04x %d", q->attr, q->tex, q->pltt, q->nv);
                     for (int k = 0; k < q->nv; k++) fprintf(f, " %d %d %d %d %d %d", q->v[k].x, q->v[k].y, q->v[k].z, q->v[k].w, q->v[k].s, q->v[k].t); fprintf(f, "\n"); } fclose(f); } } }
        memcpy(g_union[h], g_polys[list], sizeof(Poly) * (size_t)n); g_union_n[h] = n; g_union_at[h] = g_frames;
        if (g_frames - g_union_at[o] <= 3) {
            const Poly *B = g_union[1], *T = g_union[0]; int nb = g_union_n[1], nt0 = g_union_n[0];
            na = 0;
            for (int i = 0; i < nb; i++) all[na++] = &B[i];
            union_add_top(B, nb, T, nt0, all, &na);
        }
    }
    int no = 0;
    for (int i = 0; i < na; i++) if (!all[i]->translucent) order[no++] = all[i];
    qsort(order, no, sizeof order[0], poly_cmp_y);
    int nt = no;
    for (int i = 0; i < na; i++) if (all[i]->translucent) order[nt++] = all[i];
    if (!(g_render_param & 1)) qsort(order + no, nt - no, sizeof order[0], poly_cmp_y);
    { static long long at = -2; if (at == -2) { const char *e = getenv("PH_POLYLOG"); at = e ? atoll(e) : -1; }
      if (at >= 0 && (long long)g_frames >= at && (long long)g_frames < at + 3) {
        fprintf(stderr, "[poly] frame %llu: %d polys, rejected cull %d far %d clip %d ovf %d, disp3d %04x\n", (unsigned long long)g_frames, n,
                g_rej[0], g_rej[1], g_rej[2], g_rej[3], disp3d);
        for (int i = 0; i < n; i++) {
            const Poly *p = &g_polys[list][i];
            float x0 = 1e9f, x1 = -1e9f;
            for (int k = 0; k < p->nv; k++) { if (p->v[k].sx < x0) x0 = p->v[k].sx; if (p->v[k].sx > x1) x1 = p->v[k].sx; }
            fprintf(stderr, "  #%d nv %d x %.0f..%.0f y %.0f..%.0f z %.0f attr %08x tex %08x (fmt %d %dx%d @%05x) pltt %04x col %d,%d,%d\n", i, p->nv, x0, x1,
                    p->ymin, p->ymax, p->v[0].sz, p->attr, p->tex, (p->tex >> 26) & 7, 8 << ((p->tex >> 20) & 7), 8 << ((p->tex >> 23) & 7),
                    (p->tex & 0xFFFF) << 3, p->pltt, p->v[0].r, p->v[0].g, p->v[0].b);
        }
      }
      memset(g_rej, 0, sizeof g_rej); }
    attach_replacements(order, nt, disp3d);
    render_list(order, nt, disp3d, 1, ext);
}

/* Clears the buffers, draws the polygons in order, then edge marking, fog and
 * anti-aliasing; S > 1: the high-resolution picture for the presentation. */
static void render_list(const Poly *const *order, int nt, u32 disp3d, int S, int ext) {
    u32 clr = R32(0x350);
    u16 cc = clr & 0x7FFF;
    u8 ca = (clr >> 16) & 31, cid = (clr >> 24) & 63;
    u32 cdepth = R16(0x354) & 0x7FFF;
    cdepth = (cdepth * 0x200) + ((cdepth + 1) / 0x8000) * 0x1FF;
    g_rs = S; g_rw = (256 + 2 * ext) * S; g_rh = 192 * S;
    g_rt_cc = cc; g_rt_ca = ca; g_rt_cid = cid; g_rt_cdepth = cdepth; g_rt_cflags = (clr >> 15) & 1 ? 0x12 : 0;
    double t0 = host_seconds();
    raster_bands(order, nt, disp3d);   /* (each thread clears its rows first) */
    double t1 = host_seconds();

    /* edge marking: opaque pixels next to a different polygon id that is farther */
    static int noedge = -1; if (noedge < 0) noedge = getenv("PH_NOEDGE") != NULL;   /* debug */
    if ((disp3d & 0x20) && !noedge) {
        u16 (*edge)[RW_MAX] = g_edge;
        for (int y = 0; y < g_rh; y++) memcpy(edge[y], g_color[y], (size_t)g_rw * 2);
        for (int y = 0; y < g_rh; y++)
            for (int x = 0; x < g_rw; x++) {
                if (!(g_attr_flags[y][x] & 4)) continue;
                u8 id = g_attr_id[y][x];
                u32 z = g_depth[y][x];
                int is_edge = 0;
                /* (at a higher resolution the neighbours are a DS pixel away, so the
                 * outline keeps the DS's thickness) */
                const int dx[4] = {-g_rs, g_rs, 0, 0}, dy[4] = {0, 0, -g_rs, g_rs};
                for (int k = 0; k < 4 && !is_edge; k++) {
                    int nx = x + dx[k], ny = y + dy[k];
                    if (nx < 0 || nx > g_rw - 1 || ny < 0 || ny > g_rh - 1) { if (id != cid) is_edge = 1; continue; }
                    if (g_attr_id[ny][nx] != id && z < g_depth[ny][nx]) is_edge = 1;
                }
                if (is_edge) {
                    u16 ec; memcpy(&ec, &g_regs[0x330 - 0x300 + (id >> 3) * 2], 2);
                    edge[y][x] = ec & 0x7FFF;
                    if (disp3d & 0x10) g_cov[y][x] = 16;
                }
            }
        for (int y = 0; y < g_rh; y++) memcpy(g_color[y], edge[y], (size_t)g_rw * 2);
    }
    /* fog */
    if (disp3d & 0x80) {
        int shift = (disp3d >> 8) & 15;
        u32 fogc = R32(0x358);
        u32 fofs = R16(0x35C) & 0x7FFF;
        int alpha_only = disp3d & 0x40;
        for (int y = 0; y < g_rh; y++)
            for (int x = 0; x < g_rw; x++)
              for (int layer = 0; layer < 2; layer++) {
                /* layer 1: what lies under a partly covered edge pixel (anti-aliasing
                 * blends it in below), fogged by its own depth: unfogged, the far
                 * side of a model showed through as lines along its polygon edges */
                if (layer ? !((g_attr_flags[y][x] & 0x10) && g_cov[y][x] < 31 && g_alpha2[y][x]) : !(g_attr_flags[y][x] & 2)) continue;
                s32 z = (s32)((layer ? g_depth2[y][x] : g_depth[y][x]) >> 9);
                s32 rel = z - (s32)fofs;
                int idx, dens;
                s32 step = 0x400 >> shift;
                if (step <= 0) step = 1;
                if (rel < 0) { dens = g_regs[0x360 - 0x300] & 0x7F; }
                else {
                    idx = rel / step;
                    if (idx >= 31) dens = g_regs[0x360 - 0x300 + 31] & 0x7F;
                    else {
                        int d0 = g_regs[0x360 - 0x300 + idx] & 0x7F, d1 = g_regs[0x360 - 0x300 + idx + 1] & 0x7F;
                        dens = d0 + (d1 - d0) * (rel % step) / step;
                    }
                }
                if (dens >= 127) dens = 128;
                u16 c = layer ? g_color2[y][x] : g_color[y][x];
                int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31, a = layer ? g_alpha2[y][x] : g_alpha[y][x];
                int fr = fogc & 31, fg = (fogc >> 5) & 31, fb = (fogc >> 10) & 31, fa = (fogc >> 16) & 31;
                if (!alpha_only) {
                    r = (fr * dens + r * (128 - dens)) >> 7;
                    g = (fg * dens + g * (128 - dens)) >> 7;
                    b = (fb * dens + b * (128 - dens)) >> 7;
                }
                a = (fa * dens + a * (128 - dens)) >> 7;
                if (layer) { g_color2[y][x] = (u16)(r | g << 5 | b << 10); g_alpha2[y][x] = (u8)a; }
                else { g_color[y][x] = (u16)(r | g << 5 | b << 10); g_alpha[y][x] = (u8)a; }
              }
    }
    /* anti-aliasing: blend partly covered edge pixels with the layer under them */
    if (disp3d & 0x10) {
        for (int y = 0; y < g_rh; y++)
            for (int x = 0; x < g_rw; x++) {
                int cv = g_cov[y][x];
                if (cv >= 31) continue;
                u16 t = g_color[y][x], b = g_color2[y][x];
                int ta = g_alpha[y][x], ba = g_alpha2[y][x], k = cv + 1;
                int tr = t & 31, tg = (t >> 5) & 31, tb = (t >> 10) & 31;
                if (ba) {
                    tr = (tr * k + (b & 31) * (32 - k)) >> 5;
                    tg = (tg * k + ((b >> 5) & 31) * (32 - k)) >> 5;
                    tb = (tb * k + ((b >> 10) & 31) * (32 - k)) >> 5;
                }
                g_color[y][x] = (u16)(tr | tg << 5 | tb << 10);
                g_alpha[y][x] = (u8)((ta * k + ba * (32 - k)) >> 5);
            }
    }
    { static int on = -1; static double ra, po; static int n; if (on < 0) on = getenv("PH_HDPROF") != NULL;
      if (on && S > 1) { ra += t1 - t0; po += host_seconds() - t1; if (++n == 50) { fprintf(stderr, "[hd] raster %.2f ms post %.2f ms (S=%d, %d polys, disp3d %04x, %d threads)\n", ra / n * 1e3, po / n * 1e3, S, nt, disp3d, g_nrt); ra = po = 0; n = 0; } } }
    if (g_rs > 1) {   /* the high-resolution picture: into the back buffer */
        int hb = g_hd_back;
        for (int y = 0; y < g_rh; y++)
            for (int x = 0; x < g_rw; x++) {
                g_3d_hd[hb][y][x] = g_alpha[y][x] ? (g_color[y][x] | 0x8000) : 0;
                g_3d_hd_alpha[hb][y][x] = g_alpha[y][x];
            }
        g_3d_hd_w[hb] = g_rw; g_3d_hd_s[hb] = g_rs; g_3d_hd_ext[hb] = ext;
        return;
    }
    for (int y = 0; y < 192; y++) {
        for (int x = 0; x < g_rw; x++) {
            g_3d_wide[y][x] = g_alpha[y][x] ? (g_color[y][x] | 0x8000) : 0;
            g_3d_wide_alpha[y][x] = g_alpha[y][x];
        }
        memcpy(g_3d_line[y], &g_3d_wide[y][ext], 256 * 2);
        memcpy(g_3d_alpha[y], &g_3d_wide_alpha[y][ext], 256);
    }
    g_3d_wide_ext = ext;
    { static int env = -1; if (env < 0) { const char *e = getenv("PH_HDSCALE"); env = e ? atoi(e) : 0; if (env) g_hd_scale = env; } }
    /* then the same polygons at g_hd_scale for the presentation. Until it is drawn the
     * back buffer holds no picture: if it isn't drawn this frame (1x chosen, lowered
     * for speed, not asked for) the presentation must not show an old one. */
    g_3d_hd_s[g_hd_back] = 0; g_3d_hd_card[g_hd_back] = 0;
    { void interp3d_drop(int); interp3d_drop(g_hd_back); }
    if (g_hd_scale > 1 && g_frames - g_hd_used < 20 && 256 + 2 * ext <= 448) {
        int S = g_hd_scale > HD_SMAX ? HD_SMAX : g_hd_scale;
        double t0 = host_seconds();
        int hb = g_hd_back;
        /* (read back only while something uses the picture in memory: with the window
         * drawn on the card too, the field's picture never leaves it) */
        int readback = !glshow_active() || g_frames - g_hd_cpu_used < 20;
        GlFrame gf = {disp3d, S, ext, g_regs, tex_sample, tex_hash, &g_3d_hd[hb][0][0], &g_3d_hd_alpha[hb][0][0], 448 * HD_SMAX, hb, readback};
        int drawn = gl3d_render(order, nt, &gf);
        { void interp3d_keep(int, const Poly *const *, int, const GlFrame *); void interp3d_drop(int);
          if (drawn) interp3d_keep(hb, order, nt, &gf); else interp3d_drop(hb); }   /* (frames in between: interp3d.c) */
        if (drawn) {   /* on the graphics card (gl3d.c) */
            if (drawn == 1) { g_3d_hd_w[hb] = (256 + 2 * ext) * S; g_3d_hd_s[hb] = S; g_3d_hd_ext[hb] = ext; }
            g_3d_hd_card[hb] = 1;
            static int on = -1; static double tt; static int k; if (on < 0) on = getenv("PH_HDPROF") != NULL;
            if (on) { tt += host_seconds() - t0; if (++k == 50) { fprintf(stderr, "[hd] gpu %.2f ms (S=%d, %d polys, disp3d %04x)\n", tt / k * 1e3, S, nt, disp3d); tt = 0; k = 0; } }
        } else {
        if (S > 4) S = 4;   /* (software: at most 4x) */
        Poly *scaled = g_scaled;
        static const Poly *sorder[MAX_POLYS];
        for (int i = 0; i < nt; i++) {
            scaled[i] = *order[i];
            for (int k = 0; k < scaled[i].nv; k++) { scaled[i].v[k].sx *= S; scaled[i].v[k].sy *= S; }
            scaled[i].ymin *= S; scaled[i].ymax *= S;
            sorder[i] = &scaled[i];
        }
        double ts = host_seconds();
        render_list(sorder, nt, disp3d, S, ext);
        perf_add(PF_HD, host_seconds() - ts);
        }
        /* too slow on this computer (over ~10 ms a picture for 3 s): one step lower.
         * On the graphics card the time here is mostly waiting for the card (a picture read
         * back for the shop board, the driver's queue) and the one-off enlarging of new
         * textures with a texture filter, so it alone lowered the scale on fast cards too
         * (GitHub issue 6: "3D resolution keeps dropping", RTX 5080): there it takes the
         * frame itself running late as well (over 17 ms from the start of its work to the
         * picture shown: a card that is the bottleneck shows up in the showing, so that
         * stays in; on time, V-sync's wait keeps it at 16.7 or under), and filter time is
         * left out */
        extern double g_tf_frame_ms;
        static double avg; static int slow;
        double ms = (host_seconds() - t0) * 1e3 - g_tf_frame_ms;
        g_tf_frame_ms = 0;
        avg = avg * 0.95 + ms * 0.05;
        int late = !drawn || perf_busy_ms() > 17.0;
        /* (frames really late on the card: act after 1 s, not 3; a slow PC's self-test measured
         * its speed while the 3 s ran and read 41-51 fps where it had read 50-58) */
        int need = drawn ? 60 : 180;
        if (avg > 8.0 && late && !getenv("PH_HDSCALE")) { if (++slow > need && g_hd_scale > 1) { g_hd_scale--; g_hd_lowered = g_hd_scale; slow = 0; avg = 0; } }
        else slow = 0;
    }
}
void gpu3d_hd_need(void) {
    g_hd_cpu_used = g_frames;
    for (int k = 0; k < 2; k++)
        if (g_3d_hd_card[k] && !g_3d_hd_s[k]) {
            int w, S, ext;
            if (gl3d_fetch(k, &g_3d_hd[k][0][0], &g_3d_hd_alpha[k][0][0], 448 * HD_SMAX, &w, &S, &ext)) { g_3d_hd_w[k] = w; g_3d_hd_s[k] = S; g_3d_hd_ext[k] = ext; }
            else g_3d_hd_card[k] = 0;
        }
}
int gpu3d_grab(int x, int y, int w, int h, u32 *out, size_t cap, int *S_out) {
    int hb = g_hd_back;
    if (g_3d_hd_card[hb] && gl3d_fetch_ds(hb, x, y, w, h, out, cap, S_out)) return 1;
    int S = g_3d_hd_s[hb], ext;
    if (S >= 2 && g_3d_hd_w[hb] >= 256 * S) ext = g_3d_hd_ext[hb]; else { S = 1; ext = g_3d_wide_ext; }
    int W = S > 1 ? g_3d_hd_w[hb] : 256 + 2 * ext;
    if (x + ext < 0 || y < 0 || (x + ext + w) * S > W || (y + h) > 192 || (size_t)w * S * h * S > cap) return 0;
    int ids = g_rs == S;   /* (the rasteriser's own buffers hold this picture's IDs) */
    for (int yy = 0; yy < h * S; yy++) {
        int py = y * S + yy, px0 = (x + ext) * S;
        const u16 *r = S > 1 ? &g_3d_hd[hb][py][px0] : &g_3d_wide[py][px0];
        u32 *o = out + (size_t)yy * w * S;
        for (int xx = 0; xx < w * S; xx++) {
            u16 c = r[xx];
            if (!(c & 0x8000)) { o[xx] = 0; continue; }
            u32 rr = c & 31, gg = (c >> 5) & 31, bb = (c >> 10) & 31;
            u32 id = 0;
            if (ids && py < RH_MAX && px0 + xx < RW_MAX) { u8 t = g_trans_id[py][px0 + xx]; id = (t != 0xFF && (t & 63) ? t : g_attr_id[py][px0 + xx]) & 63u; }   /* (a translucent polygon's over it, else the opaque one's) */
            o[xx] = (0x80u | id) << 24 | (rr << 3 | rr >> 2) << 16 | (gg << 3 | gg >> 2) << 8 | (bb << 3 | bb >> 2);
        }
    }
    *S_out = S;
    return 1;
}
/* the harness: the last 1x render's polygon IDs as a picture (each ID a colour) */
void gpu3d_dump_ids(const char *path) {
    static u32 px[192 * 448];
    int w = 256 + 2 * g_3d_wide_ext; if (w > 448) w = 448;
    for (int y = 0; y < 192; y++) for (int x = 0; x < w; x++) {
        u32 id = g_attr_id[y][x], a = g_alpha[y][x];
        px[y * w + x] = a ? 0xFF000000u | ((id * 97u) & 255) << 16 | ((id * 57u + 40) & 255) << 8 | ((id * 173u + 90) & 255) : 0xFF000000u;
    }
    int write_png(const char *p, const u32 *argb, int w, int h);
    write_png(path, px, w, 192);
    int seen[64] = {0}; for (int y = 0; y < 192; y++) for (int x = 0; x < w; x++) if (g_alpha[y][x]) seen[g_attr_id[y][x] & 63]++;
    fprintf(stderr, "[ids]"); for (int i = 0; i < 64; i++) if (seen[i]) fprintf(stderr, " %d:%d", i, seen[i]); fprintf(stderr, "\n");
}
/* ---------------------------------------------------------- display capture */
static inline u16 to555(u32 argb) {
    return (u16)(((argb >> 19) & 31) | (((argb >> 11) & 31) << 5) | (((argb >> 3) & 31) << 10));
}

u64 g_last_capture_frame = ~0ull;   /* display capture = 3D shown on both screens */
static void display_capture(void) {
    u32 cnt; memcpy(&cnt, &g_io9[0x64], 4);
    if (!(cnt & 0x80000000u)) return;
    g_last_capture_frame = g_frames;
    int bank = (cnt >> 16) & 3, wofs = ((cnt >> 18) & 3) * 0x8000;
    static const int cw[4] = {128, 256, 256, 256}, ch[4] = {128, 64, 128, 192};
    int sz = (cnt >> 20) & 3, w = cw[sz], h = ch[sz];
    int srca = (cnt >> 24) & 1, srcb = (cnt >> 25) & 1, rofs = ((cnt >> 26) & 3) * 0x8000;
    int src = (cnt >> 29) & 3;
    int eva = cnt & 31, evb = (cnt >> 8) & 31;
    if (eva > 16) eva = 16; if (evb > 16) evb = 16;
    u32 dispcnt; memcpy(&dispcnt, &g_io9[0], 4);
    int rbank = (dispcnt >> 18) & 3;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            u16 a, b = 0;
            int aa;
            if (srca) { a = g_3d_line[y][x] & 0x7FFF; aa = (g_3d_line[y][x] >> 15) & 1; }
            else { a = to555(g_screen[0][y * 256 + x]); aa = 1; }
            if (src >= 1 && !srcb) { memcpy(&b, &g_vram[rbank][(rofs + (y * 256 + x) * 2) & 0x1FFFF], 2); }
            u16 out;
            if (src == 0) out = a | (aa ? 0x8000 : 0);
            else if (src == 1) out = b;
            else {
                int ab = aa ? eva : 0, bb = (b & 0x8000) ? evb : 0;
                int r = ((a & 31) * ab + (b & 31) * bb) >> 4, g = (((a >> 5) & 31) * ab + ((b >> 5) & 31) * bb) >> 4,
                    bl = (((a >> 10) & 31) * ab + ((b >> 10) & 31) * bb) >> 4;
                if (r > 31) r = 31; if (g > 31) g = 31; if (bl > 31) bl = 31;
                out = (u16)(r | g << 5 | bl << 10 | ((ab || bb) ? 0x8000 : 0));
            }
            memcpy(&g_vram[bank][(wofs + (y * w + x) * 2) & 0x1FFFF], &out, 2);
        }
    cnt &= ~0x80000000u;
    memcpy(&g_io9[0x64], &cnt, 4);
}

/* Called at VBlank after the 2D engines have drawn the frame just shown. */
/* g_3d_skip_parity >= 0 (single-screen "one view" of a scene that renders the top and
 * bottom views on alternate frames, only the bottom one shown): the renders made at
 * vblanks of that frame parity go to the top screen, which isn't shown, so they are
 * skipped. g_3d_serial counts the renders actually made. */
int g_3d_skip_parity = -1;
u32 g_3d_serial;
/* Spirit Tracks' title: while the logo is up the game alternates two unrelated cameras between swaps
 * (the logo's and the scene's; NNS_G3dGlb 027E0208 +0x4C, the 3x4 camera matrix). Through the opening
 * the camera only moves between swaps (differences under ~700), so swaps in a row with a jump far over
 * that mean the logo is shown (single.c frames the title by it). */
int g_3d_cam_alt;
static u32 g_cam_prev[12];
void gpu3d_vblank(void) {
    display_capture();
    if (g_swap_pending && !g_game_ph) {
        u32 c[12]; s32 d = 0;
        for (int i = 0; i < 12; i++) { c[i] = rd32(0x027E0208u + 0x4C + 4 * i); s32 e = (s32)(c[i] - g_cam_prev[i]); if (e < 0) e = -e; if (e > d) d = e; }
        memcpy(g_cam_prev, c, sizeof c);
        g_3d_cam_alt = d > 16384 ? g_3d_cam_alt + 1 : 0;
    }
    if (g_swap_pending) {
        g_swap_pending = 0;
        if (g_3d_skip_parity >= 0 && (int)(g_frames & 1) == g_3d_skip_parity) {
            /* one camera (g_3d_union) draws only on the lower screen's turn; the upper
             * screen's list is kept for what only it holds (a boss high up) */
            if (g_3d_union) { int list = 1 - g_cur, n = g_npolys[list]; g_last_list = list;   /* (gpu3d_note_half learns the halves from it) */
                              memcpy(g_union[0], g_polys[list], sizeof(Poly) * (size_t)n); g_union_n[0] = n; g_union_at[0] = g_frames; }
            return;
        }
        g_hd_front = g_hd_back; g_hd_back ^= 1;   /* the last high-resolution picture goes with this frame's 2D */
        render_frame();
        g_3d_serial++;
    }
}

/* state.c, right after a state is loaded: the 3D lists came back with it, but the pictures
 * drawn from them did not (the high-resolution ones live on the graphics card, and states
 * leave the drawing buffers out), so the first frame showed the 3D from before the load.
 * The last finished list is drawn again into both pictures (the one shown now and the one
 * the next swap shows). Scenes drawn as one from both screens' lists are left alone: their
 * other half isn't in the state. */
void gpu3d_state_loaded(void) {
    if (g_3d_union) return;
    for (int k = 0; k < 2; k++) {
        render_frame();
        if (k == 0) { g_hd_front = g_hd_back; g_hd_back ^= 1; }
    }
}

u32 gpu3d_debug_viewport(void) { return g_viewport; }
