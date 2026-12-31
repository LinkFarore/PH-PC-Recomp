/* Playing Spirit Tracks without a stylus (the PH layer is runtime/src/assist.c).
 *
 * Spirit Tracks is played almost entirely on the touch screen: Link walks toward the
 * held stylus, a tap talks / checks / attacks, a stroke slashes, a circle spins, and
 * every menu is a set of buttons to touch. Here the stick, the action buttons and the
 * D-pad drive those touches:
 *   - field: the stick holds the pen around Link (farther = faster), Action taps just
 *     in front of him (talk, check, open, attack; it also moves dialogue on), Slash /
 *     Spin / Roll draw the strokes, Menu taps the Menu button;
 *   - touch-screen UIs other than the field (menus, the map view, the file screens) and
 *     answer bubbles: the buttons on the touch screen become focus targets; the D-pad /
 *     stick moves the focus, Action taps it, B taps the screen's back arrow.
 * Where Link is on the touch screen comes from the game's own camera: NitroSystem's 3D
 * state (NNS_G3dGlb, DTCM 027E0208: +0x08 the projection 4x4, +0x4C the camera 4x3)
 * and the player's position (UnkStruct_027e0ce0 at 027E0CE0: +0x40 -> +0x32C the
 * player actor, +0 position, +0x30 facing; +0x3C a cutscene's own positions). */
#include "rt.h"
#include "assist.h"
#include "gamestate.h"
#include "dialogue.h"
#include "romfs.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

extern u8 g_oam[];
extern u8 g_io9[];
int gpu_a_on_top(void);
int gpu2d_obj_tight(int e, int i, int *x0, int *y0, int *x1, int *y1);
int gpu2d_obj_wide_dx(int e, int i);
const u32 *single_bg_layer(int bg);
const u32 *single_obj_layer(void);

static float q12(u32 v) { return (float)(s32)v / 4096.0f; }
static int in_ram(u32 a) { return (a >= 0x02000000u && a < 0x02400000u) || (a >= 0x027E0000u && a < 0x027E4000u); }   /* (main RAM, DTCM) */

#define FCC(a, b, c, d) ((u32)(a) << 24 | (u32)(b) << 16 | (u32)(c) << 8 | (u32)(d))
/* ------------------------------------------------------------- where things are */
#define ST_G3DGLB   0x027E0208u   /* NNS_G3dGlb */
#define ST_PLAYERS  0x027E0CE0u   /* UnkStruct_027e0ce0 * */
#define ST_UI_MGR   0x0204A068u   /* UnkStruct_0204a088 * (touch-screen UI) */

/* The camera: NNS_G3dGlb (027E0208: +0x08 projection 4x4, +0x4C camera 3x4). Some places leave an identity camera there
 * once the frame is drawn (the Tower of Spirits always does: read between frames it is the identity; the game's own
 * control sees the real one, but not after a state load or a teleport), so: the Glb when it isn't the identity, else
 * the matrix the game draws the room with (st_cam_chain), else the last one kept (from the Glb, between frames or in
 * Link's control). A state load starts the copy over (the button layer's memory isn't in a state). */
static float g_cam_c[12], g_cam_p[16]; static int g_cam_have; static u64 g_cam_at;   /* (the frame it was noted) */
static int st_cam_read(float *c, float *p) {
    for (int i = 0; i < 12; i++) c[i] = q12(rd32(ST_G3DGLB + 0x4C + 4 * i));
    for (int i = 0; i < 16; i++) p[i] = q12(rd32(ST_G3DGLB + 0x08 + 4 * i));
    return !(fabsf(c[0] - 1) < 0.01f && fabsf(c[4] - 1) < 0.01f && fabsf(c[8] - 1) < 0.01f && fabsf(c[9]) + fabsf(c[10]) + fabsf(c[11]) < 0.01f);
}
/* The touch screen's projection where the 3D is on both screens with one camera split in two (Byrne's arena at the Tower's
 * top, b_deago: the game draws the two halves on alternate frames through the same camera, the upper one with its
 * projection shifted off its middle, +0x08's [9] 2.2, the lower one centred and otherwise the same; measured 2026-12-30,
 * the frames alternate with POWCNT1's swap bit). A point put on the touch screen through the upper half's projection
 * lands ~210 px low, so a target was off the screen or aimed wrong whenever that one had been read (Zelda's line to
 * Byrne's gauntlet missed on every other frame, and in her view it was never offered). For the touch screen the shift is
 * taken out: the lower half's own projection */
static int cam_offcentre(const float *p) { return fabsf(p[8]) > 0.01f || fabsf(p[9]) > 0.01f; }
static int g_cam_seen, g_cam_tries;
static void st_cam_note(void) { float c[12], p[16]; g_cam_tries++; if (st_cam_read(c, p)) { g_cam_seen++; memcpy(g_cam_c, c, sizeof c); memcpy(g_cam_p, p, sizeof p); g_cam_have = 1; g_cam_at = g_frames; } }
/* After a state load the game's control can see the identity too, in every frame of a room (the Tower: measured, 0 of
 * 18). Then the camera comes from the matrix the game draws the room with: *(*(0x02049990) + 0xA4), 3x4 (Rev 0 = Rev 1;
 * equal to NNS_G3dGlb's camera wherever both were read: Tower floors 10 and 18, the fire realm's field), with the field's
 * perspective (the same in every scene measured) until the real one is seen again. */
static const s32 k_cam_proj[16] = {29381, 0, 0, 0, 0, 39172, 0, 0, 0, 0, -4099, -4096, 0, 0, -4098, 0};
static int st_cam_chain(float *c) {
    u32 o = rd32(0x02049990u); if (!in_ram(o)) return 0;
    u32 m = rd32(o + 0xA4); if (!in_ram(m) && !(m >= 0x027E0000u && m < 0x027E4000u)) return 0;
    for (int i = 0; i < 12; i++) c[i] = q12(rd32(m + 4 * i));
    for (int r = 0; r < 3; r++) { float n = c[r * 3] * c[r * 3] + c[r * 3 + 1] * c[r * 3 + 1] + c[r * 3 + 2] * c[r * 3 + 2]; if (n < 0.8f || n > 1.2f) return 0; }   /* (a rotation) */
    return !(fabsf(c[0] - 1) < 0.01f && fabsf(c[4] - 1) < 0.01f && fabsf(c[8] - 1) < 0.01f);
}
static int st_camera(float *c, float *p) {
    if (st_cam_read(c, p)) { memcpy(g_cam_c, c, sizeof g_cam_c); memcpy(g_cam_p, p, sizeof g_cam_p); g_cam_have = 1; g_cam_at = g_frames; return 1; }
    /* the camera Link's own control saw this frame or the last: the game's own (the room's matrix below was off while
     * Phantom Zelda's path was drawn: the pen stopped after 3 points) */
    if (g_cam_have && g_frames - g_cam_at <= 2) { memcpy(c, g_cam_c, sizeof g_cam_c); memcpy(p, g_cam_p, sizeof g_cam_p); return 1; }
    /* the Glb is the identity: the room's draw matrix is the camera now (it follows the camera at once; the copy kept
     * from Link's control is a frame or more behind, and stops at a teleport: measured, Link projected 280 px off) */
    if (st_cam_chain(c)) {
        if (g_cam_have) memcpy(p, g_cam_p, sizeof g_cam_p); else for (int i = 0; i < 16; i++) p[i] = k_cam_proj[i] / 4096.0f;
        return 1;
    }
    if (g_cam_have) { memcpy(c, g_cam_c, sizeof g_cam_c); memcpy(p, g_cam_p, sizeof g_cam_p); return 1; }
    return 0;
}
static int st_project(float wx, float wy, float wz, float *sx, float *sy);
int assist_st_project_dbg(float x, float y, float z, float *sx, float *sy) { return st_project(x, y, z, sx, sy); }   /* (the harness's "proj") */
/* world -> touch-screen pixels through the camera the game last set */
static int st_project(float wx, float wy, float wz, float *sx, float *sy) {
    /* (NNS_G3dGlb holds the last camera set: now and then that is an identity camera, left by a pass that draws
     * in screen space (seen with the view on Phantom Zelda and right after a state load), which put everything
     * far off the screen: then the last real camera is used) */
    float c[12], p[16];
    if (!st_camera(c, p)) return 0;
    if (cam_offcentre(p)) p[8] = p[9] = 0;
    float v[3], cl[4];
    for (int j = 0; j < 3; j++) v[j] = wx * c[j] + wy * c[3 + j] + wz * c[6 + j] + c[9 + j];
    for (int j = 0; j < 4; j++) cl[j] = v[0] * p[j] + v[1] * p[4 + j] + v[2] * p[8 + j] + p[12 + j];
    if (cl[3] < 0.01f) return 0;
    *sx = (cl[0] / cl[3] + 1.0f) * 128.0f;
    *sy = (1.0f - cl[1] / cl[3]) * 96.0f;
    return *sx > -512 && *sx < 768 && *sy > -512 && *sy < 704;
}
static int link_world(float *x, float *y, float *z, float *ang) {
    u32 m = rd32(ST_PLAYERS);
    if (!in_ram(m)) return 0;
    u32 p, cs = rd32(m + 0x3C);
    if (in_ram(cs)) p = cs;   /* (a cutscene: its own position records, Link first) */
    else {
        u32 l = rd32(m + 0x40);
        if (!in_ram(l)) return 0;
        p = rd32(l + 0x32C);
        if (!in_ram(p)) return 0;
    }
    *x = q12(rd32(p)); *y = q12(rd32(p + 4)); *z = q12(rd32(p + 8));
    if (ang) *ang = in_ram(cs) ? 0 : (float)rd16(p + 0x30) * (6.2831853f / 65536.0f);
    return 1;
}
static float g_lsx = 128, g_lsy = 112, g_fx = 0, g_fy = 1;   /* Link on the touch screen; his facing there */
static int g_link_ok;
static void locate_link(void) {
    float x, y, z, a;
    g_link_ok = 0;
    if (!link_world(&x, &y, &z, &a)) return;
    float sx, sy, fx, fy;
    if (!st_project(x, y + 0.45f, z, &sx, &sy)) return;
    g_lsx = sx; g_lsy = sy; g_link_ok = 1;
    if (st_project(x + sinf(a) * 0.8f, y + 0.45f, z + cosf(a) * 0.8f, &fx, &fy)) {
        float dx = fx - sx, dy = fy - sy, m = sqrtf(dx * dx + dy * dy);
        if (m > 0.5f) { g_fx = dx / m; g_fy = dy / m; }
    }
}

/* ------------------------------------------------------------- the pen */
typedef struct { s16 x, y; u8 down; } Step;
#define MAX_STEPS 512
static Step g_script[MAX_STEPS]; static int g_nscript, g_pos, g_pen_was;
static void script_clear(void) { g_nscript = g_pos = 0; }
static void push(int down, float x, float y, int frames) {
    if (x < 1) x = 1; if (x > 254) x = 254; if (y < 1) y = 1; if (y > 190) y = 190;
    for (int i = 0; i < frames && g_nscript < MAX_STEPS; i++) g_script[g_nscript++] = (Step){(s16)x, (s16)y, (u8)down};
}
/* a stroke starts with the pen down fresh: one held for walking is lifted first */
static void pen_up_first(void) { script_clear(); if (g_pen_was) push(0, 0, 0, 4); }
static void tap(float x, float y) { pen_up_first(); push(1, x, y, 4); push(0, x, y, 3); }
/* a button press: held a little longer (the menu bar's items want more than 4 frames) */
static void press_at(float x, float y) { pen_up_first(); push(1, x, y, 9); push(0, x, y, 3); }
/* The strokes are the Phantom Hourglass ones (assist.c), whose touch-gesture code Spirit
 * Tracks carries on: a quick curve in front of Link slashes (a straight one thrusts); two
 * turns around him, 16 samples clear of the 8 px edge band, spin; the pen going back into
 * the edge band it just left, fast, rolls toward that edge. */
/* (none of Link's strokes or taps may put the pen down on Zelda's Phantom: a touch on her hands the game to her.
 * Playtest: "Whenever Link is next to Zelda, pressing A will switch to Zelda"; the sword and the roll did the same
 * with her beside him. The swing then starts from its other end, the spin on the other side of him, the roll's
 * taps further out the same way) */
static int zelda_at(float sx, float sy);
static void slash(void) {
    pen_up_first();
    float f = atan2f(g_fx, g_fy), s0 = -0.9f, ds = 1.8f;
    if (zelda_at(g_lsx + sinf(f + s0) * 30, g_lsy + cosf(f + s0) * 26)) {
        s0 = 0.9f; ds = -1.8f;
        if (zelda_at(g_lsx + sinf(f + s0) * 30, g_lsy + cosf(f + s0) * 26)) push(1, g_lsx, g_lsy - 6, 1);   /* (she is in
            * front of him: the pen goes down on Link himself, and the swing still comes; measured beside her at the
            * Tower's ringed door) */
    }
    for (int i = 0; i < 5; i++) { float a = f + s0 + ds * i / 4.0f; push(1, g_lsx + sinf(a) * 30, g_lsy + cosf(a) * 26, 1); }
    push(0, 0, 0, 2);
}
static void spin(void) {
    pen_up_first();
    float f = atan2f(g_fx, g_fy);
    if (zelda_at(fminf(fmaxf(g_lsx + sinf(f) * 36, 10), 245), fminf(fmaxf(g_lsy + cosf(f) * 30, 10), 181))) f += 3.14159265f;
    for (int i = 0; i <= 31; i++) {
        float a = f + 6.2831853f * i / 16.0f;
        push(1, fminf(fmaxf(g_lsx + sinf(a) * 36, 10), 245), fminf(fmaxf(g_lsy + cosf(a) * 30, 10), 181), 1);
    }
    push(0, 0, 0, 2);
}
/* rolling: Spirit Tracks' own gesture is two quick taps in the direction to roll (village 121: "tap the
 * screen twice in the direction you want to roll"); Phantom Hourglass's edge scribble only walked him
 * toward the edge. The taps go 40 px from Link in the stick's direction, or the way he faces. */
static void roll(float dx, float dy) {
    pen_up_first();
    float m = sqrtf(dx * dx + dy * dy);
    if (m < 0.1f) { dx = g_fx; dy = g_fy; m = sqrtf(dx * dx + dy * dy); if (m < 0.1f) { dx = 0; dy = 1; m = 1; } }
    dx /= m; dy /= m;
    /* two 3-frame taps 3 frames apart (the game reads the stylus at 30 Hz, so 2-frame taps can fall
     * between its reads), after 2 frames of nothing: while he runs, a tap with no pause before it is
     * read as a sword swing. Measured in Aboda: a full roll standing and while running. */
    int td = 3, tg = 3, dist = 40, pre = 2;
    { const char *e = getenv("PH_ROLLT"); if (e) sscanf(e, "%d,%d,%d,%d", &td, &tg, &dist, &pre); }   /* (tuning) */
    if (pre) push(0, g_lsx, g_lsy, pre);
    float px = fminf(fmaxf(g_lsx + dx * dist, 6), 249), py = fminf(fmaxf(g_lsy + dy * dist, 6), 185);
    for (int d = dist + 12; d <= 110 && zelda_at(px, py); d += 12) { px = fminf(fmaxf(g_lsx + dx * d, 6), 249); py = fminf(fmaxf(g_lsy + dy * d, 6), 185); }
    push(1, px, py, td); push(0, px, py, tg); push(1, px, py, td); push(0, px, py, 4);
}

/* ------------------------------------------------------------- menu focus */
typedef struct { s16 x0, y0, x1, y1; } Rect;
#define MAX_TG 64
static Rect g_tg[MAX_TG]; static int g_ntg, g_focus = -1, g_nav;
#define MAX_JUNC 48
static Rect g_junc[MAX_JUNC]; static int g_njunc;   /* (the rail map's forks: waypoint targets) */
static void rail_junctions(void);
static int junc_at(const Rect *t);
static Rect g_focus_rect; static int g_focus_ok;
static float fx; static int foff, fon, g_fl_sel = 2, g_fl_blow;   /* the Spirit Flute's pen */
/* The flute's pipes (measured from the upper screen's sprites, engine A: six 64x64 sprites of tile 0, palettes 2-7 left to
 * right, 37 px apart; the mouthpiece's line is three sprites of tiles 64 / 68 / 72 at x 124, in the palette of the pipe it
 * stands on). With the pen up the row rests with the line on the third pipe's right edge. With it down the row follows
 * the pen: the fourth pipe (orange) sits at the pen's x, easing there, so pipe k's middle is at pen x + 37 (k - 3), and
 * the pipe nearest the line is the one played. So pipe k is under the line with the pen at 239 - 37 k. (The pen used to
 * go to 202 - 37 k, which left the line on a pipe's edge, where the note could slip to its neighbour: playtest) */
static int K_FL_X0 = 239;   /* (PH_FLX0 for tests) */
/* the pipe the line stands on (0-5), and how far the line is from that pipe's middle; -1 if the flute's row isn't up.
 * *mid3: where pipe 3's middle is (from any pipe on the screen) */
static int flute_on_pipe(int *off, int *mid3) {
    int sel = -1, mid[6] = {-999, -999, -999, -999, -999, -999};
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[i * 8];   /* (engine A: the upper screen here) */
        if ((o[1] & 3) == 2) continue;
        int tile = (o[4] | o[5] << 8) & 0x3FF, pal = o[5] >> 4, x = (o[2] | o[3] << 8) & 0x1FF;
        if (x >= 256) x -= 512;
        if (tile == 64 && x >= 116 && x <= 132) sel = pal - 2;
        if (tile == 0 && (o[1] >> 6) == 0 && (o[3] >> 6) == 3 && pal >= 2 && pal <= 7) mid[pal - 2] = x + 32;
    }
    for (int k = 0; k < 6; k++) if (mid[k] != -999) { *mid3 = mid[k] + 37 * (3 - k); if (k == 3) break; }
    if (sel < 0 || sel > 5 || mid[sel] == -999) return -1;
    *off = 128 - mid[sel];
    return sel;
}
/* The flute's pipes on the touch screen: six sprites of one picture along an arc (palette 14; Carben's duet: tile 24, x
 * -15..169 37 apart, y 40..107; they slide along it). After a duet the game keeps the flute's mode (UI 9) through the scene that follows, the pipes gone:
 * the key row showed over that whole scene (nightly 13/14, Steem's and Carben's duets). The row shows only with the pipes. */
static int flute_pipes_shown(void) {
    static u64 at = ~0ull; static int was;
    if (at == g_frames) return was;
    at = g_frames;
    was = 0;
    for (int e = 0; e < 2 && !was; e++) {   /* (either engine: which one draws the touch screen changes with the scene) */
    int n = 0, px[128], py[128], pt[128];
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2 || (o[5] >> 4) != 14) continue;
        int x = (o[2] | o[3] << 8) & 0x1FF, y = o[0];
        if (x >= 256) x -= 512; if (y >= 192) y -= 256;
        px[n] = x; py[n] = y; pt[n] = (o[4] | o[5] << 8) & 0x3FF; n++;
    }
    for (int i = 0; i < n && !was; i++) {   /* (the pipes lie along an arc: one picture, x 37 apart, each at its own height) */
        int k = 0, x0 = 999, x1 = -999;
        for (int j = 0; j < n; j++) {
            if (pt[j] != pt[i]) continue;
            int dup = 0; for (int m = 0; m < j; m++) if (pt[m] == pt[i] && py[m] == py[j]) dup = 1;
            if (dup) continue;
            k++; if (px[j] < x0) x0 = px[j]; if (px[j] > x1) x1 = px[j];
        }
        if (k >= 5 && x1 - x0 >= 100) was = 1;
    }
    }
    return was;
}
int assist_st_flute(int *sel, int *blowing) { if (!fon || !flute_pipes_shown()) return 0; *sel = g_fl_sel; *blowing = g_fl_blow; return 1; }
static int g_touch_e_force = -1;   /* (find_targets: the engine whose buttons are read, when the other shows a captured picture) */
static int touch_engine(void) { return g_touch_e_force >= 0 ? g_touch_e_force : gpu_a_on_top() ? 1 : 0; }   /* the engine drawing the touch screen */
/* A message box on the touch screen (the Lokomo duets' lessons; nightly 7): the game's message window in sprites, as its
 * top-screen bubbles (item 53): the box palette 14, the words palette 15 (and the page arrow palette 13 below). Measured
 * in the Forest Sanctuary's lesson: box and words at y 109..173, x 20..228 of the touch screen. r: x0 y0 x1 y1 */
int assist_st_touch_msgbox(int r[4]) {
    if (gs_mode() != GS_ADVENTURE) return 0;
    int e = touch_engine(), nw = 0, x0 = 999, y0 = 999, x1 = -999, y1 = -999;
    static const u8 W[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, H[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    int bx[128], by[128], bw_[128], bh_[128], nb = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2) continue;
        int pal = o[5] >> 4, sh = o[1] >> 6, sz = o[3] >> 6;
        if ((pal != 14 && pal != 15) || sh > 2 || ((o[1] >> 2) & 3) == 3) continue;
        int x = (o[2] | o[3] << 8) & 0x1FF, y = o[0];
        if (x >= 256) x -= 512; if (y >= 192) y -= 256;
        if (pal == 14) { bx[nb] = x; by[nb] = y; bw_[nb] = W[sh][sz]; bh_[nb] = H[sh][sz]; nb++; continue; }
        nw++;   /* (the words: palette 15; the pipes' sprites use palette 14 too, so the box is found from its words) */
        if (x < x0) x0 = x; if (y < y0) y0 = y; if (x + W[sh][sz] > x1) x1 = x + W[sh][sz]; if (y + H[sh][sz] > y1) y1 = y + H[sh][sz];
    }
    int over = 0;
    for (int i = 0; i < nb; i++) if (bx[i] < x1 && bx[i] + bw_[i] > x0 && by[i] < y1 && by[i] + bh_[i] > y0) over++;
    { static int lg = -1; if (lg < 0) lg = getenv("PH_MBLOG") != NULL; if (lg && g_frames % 20 == 0) fprintf(stderr, "[msgbox] f%llu e %d over %d nw %d %d,%d-%d,%d\n", (unsigned long long)g_frames, e, over, nw, x0, y0, x1, y1); }
    if (over < 2 || nw < 1 || x1 - x0 < 120 || y1 - y0 < 16 || y1 - y0 > 100) return 0;
    x0 -= 8; y0 -= 6; x1 += 8; y1 += 6;
    r[0] = x0 < 0 ? 0 : x0; r[1] = y0 < 0 ? 0 : y0; r[2] = x1 > 256 ? 256 : x1; r[3] = y1 > 192 ? 192 : y1;
    return 1;
}
/* A screen shown as a captured picture: with 3D on both screens the game draws its 3D on engine A, which trades screens
 * every frame, and engine B shows the last frame's capture as a sheet of bitmap sprites (twelve 64x64 in the Castle
 * Town shop). On such a frame the touch screen's own buttons (Quit, Buy) are in engine A's sprites, not B's */
static int capture_sheet(int e) {
    int n = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2) continue;
        if (((o[1] >> 2) & 3) == 3 && (o[3] >> 6) == 3) n++;   /* (a bitmap sprite, 64 wide) */
    }
    return n >= 6;
}

static u32 dcnt(void) { u32 d; memcpy(&d, &g_io9[touch_engine() ? 0x400 : 0], 4); return d; }
static void add_target(Rect r) {
    if (r.x0 < 0) r.x0 = 0; if (r.y0 < 0) r.y0 = 0; if (r.x1 > 256) r.x1 = 256; if (r.y1 > 192) r.y1 = 192;
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    if (w < 8 || h < 8 || w * h > 256 * 192 / 3 || g_ntg >= MAX_TG) return;
    for (int i = 0; i < g_ntg; i++) {   /* one already covering most of it: the same button */
        int ix = (r.x1 < g_tg[i].x1 ? r.x1 : g_tg[i].x1) - (r.x0 > g_tg[i].x0 ? r.x0 : g_tg[i].x0);
        int iy = (r.y1 < g_tg[i].y1 ? r.y1 : g_tg[i].y1) - (r.y0 > g_tg[i].y0 ? r.y0 : g_tg[i].y0);
        int ai = (g_tg[i].x1 - g_tg[i].x0) * (g_tg[i].y1 - g_tg[i].y0), mn = w * h < ai ? w * h : ai, mx = w * h > ai ? w * h : ai;
        if (ix > 0 && iy > 0 && ix * iy * 2 > mn && mx < mn * 5 / 2) {   /* the same button found twice */
            if (w * h > ai) g_tg[i] = r;   /* (keep the bigger) */
            return;
        }
    }
    g_tg[g_ntg++] = r;
}
/* the touch screen's sprites as drawn: connected opaque pixels (on a 2 px grid) are one
 * thing, so two buttons side by side stay two however their sprites are cut */
/* a pixel's colour family: 0 none / dark / grey; else 1 + 12 hue buckets (saturated colours:
 * a button's face is one family, its outline, text and icons others) */
static int hue_of(u32 c) {
    if (!(c >> 24)) return 0;
    int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (mx < 70 || (mx - mn) * 100 < mx * 14) return 0;
    float h;
    if (mx == r) h = (float)(g - b) / (mx - mn);
    else if (mx == g) h = 2.0f + (float)(b - r) / (mx - mn);
    else h = 4.0f + (float)(r - g) / (mx - mn);
    h *= 60.0f; if (h < 0) h += 360.0f;
    return 1 + ((int)(h / 30.0f) % 12);
}
static int touching(Rect a, Rect b, int gap);
static u8 g_cell[96][128]; static int g_lab[96 * 128], g_stk[96 * 128];
/* connected cells of one family (or neighbouring hues) inside box q: each a button's face */
static void split_by_colour(const u32 *img, Rect q) {
    static u8 hc[96][128];
    int cx0 = q.x0 / 2, cy0 = q.y0 / 2, cx1 = (q.x1 + 1) / 2, cy1 = (q.y1 + 1) / 2;
    if (cx1 > 128) cx1 = 128; if (cy1 > 96) cy1 = 96;
    for (int cy = cy0; cy < cy1; cy++) for (int cx = cx0; cx < cx1; cx++) hc[cy][cx] = (u8)hue_of(img[(cy * 2) * 256 + cx * 2]);
    for (int cy = cy0; cy < cy1; cy++) for (int cx = cx0; cx < cx1; cx++) g_lab[cy * 128 + cx] = 0;
    int nl = 0;
    for (int cy = cy0; cy < cy1; cy++) for (int cx = cx0; cx < cx1; cx++) {
        int h = hc[cy][cx];
        if (!h || g_lab[cy * 128 + cx]) continue;
        int sp = 0, x0 = 128, y0 = 96, x1 = -1, y1 = -1, n = 0;
        g_lab[cy * 128 + cx] = ++nl; g_stk[sp++] = cy * 128 + cx;
        while (sp) {
            int j = g_stk[--sp], x = j % 128, y = j / 128; n++;
            if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
            static const int d4[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (int k = 0; k < 4; k++) {
                int X = x + d4[k][0], Y = y + d4[k][1];
                if (X < cx0 || X >= cx1 || Y < cy0 || Y >= cy1 || g_lab[Y * 128 + X]) continue;
                int hh = hc[Y][X], dh = abs(hh - h); if (dh > 6) dh = 12 - dh;
                if (!hh || dh > 0) continue;
                g_lab[Y * 128 + X] = nl; g_stk[sp++] = Y * 128 + X;
            }
        }
        int w = (x1 - x0 + 1) * 2, hgt = (y1 - y0 + 1) * 2;
        if (n < 40 || w < 20 || hgt < 10 || n * 4 * 3 < w * hgt) continue;   /* (a face: big, and mostly filled) */
        /* the face plus its outline: a couple of pixels round it */
        add_target((Rect){(s16)(x0 * 2 - 2), (s16)(y0 * 2 - 2), (s16)((x1 + 1) * 2 + 2), (s16)((y1 + 1) * 2 + 2)});
    }
}
/* the touch screen's sprites as drawn: connected opaque pixels (on a 2 px grid) are one
 * thing, so two buttons side by side stay two however their sprites are cut; a piece too
 * big for one button (buttons touching, a panel with buttons on it) is split by colour */
/* Writing drawn as sprites: the Collection's letters are pages of 64-pixel sprites (a row of them per band of
 * text) and its lists' rows carry their names the same way. Split by colour, the ink became one target per word
 * (playtest: the ring picked "'re" in a letter, and the page arrow beside the letter was lost in the sheet). In the
 * Collection, three or more 64-wide sprites of one palette side by side on one line are writing, not buttons: they
 * are left out of the button finder. */
static int g_sheet_pal = -1;   /* a letter's page is up (its 64x64 sheet's palette), else -1 */
static void text_sheets_out(void) {
    g_sheet_pal = -1;
    if (gs_mode() != GS_ADVENTURE || gs_ui_mode() != 5) return;
    static const u8 W[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, H[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    int e = touch_engine();
    Rect r[128]; int pal[128], n = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2) continue;   /* (hidden) */
        int sh = o[1] >> 6, sz = o[3] >> 6;
        if (sh > 2) continue;
        int w = W[sh][sz], h = H[sh][sz];
        if (w != 64) continue;
        if (o[1] & 2) { w *= 2; h *= 2; }   /* (double size) */
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        r[n] = (Rect){(s16)x, (s16)y, (s16)(x + w), (s16)(y + h)}; pal[n] = o[5] >> 4; n++;
    }
    for (int i = 0; i < n; i++) {
        int row = 0;
        for (int j = 0; j < n; j++) if (pal[j] == pal[i] && r[j].y0 == r[i].y0 && r[j].y1 == r[i].y1) row++;
        if (row < 3) continue;
        if (r[i].x1 - r[i].x0 == 64 && r[i].y1 - r[i].y0 == 64) g_sheet_pal = pal[i];   /* (a page: squares) */
        else {   /* a list's row (a strip of 64x32 pieces, its end piece narrower): one target, the whole row */
            Rect u = r[i];
            for (int j = 0; j < 128; j++) {
                const u8 *o = &g_oam[(e ? 0x400 : 0) + j * 8];
                if ((o[1] & 3) == 2 || (o[5] >> 4) != pal[i] || (o[1] >> 6) > 2) continue;
                int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
                int y = o[0]; if (y >= 192) y -= 256;
                if (y != u.y0) continue;
                int w = W[o[1] >> 6][o[3] >> 6];
                if (x < u.x0) u.x0 = (s16)x; if (x + w > u.x1) u.x1 = (s16)(x + w);
            }
            /* (a row scrolled under the list's frame: a background in front of the sprites covers it) */
            int prio = 0, hidden = 0;
            { const u8 *o0 = NULL;
              for (int j = 0; j < 128 && !o0; j++) { const u8 *o = &g_oam[(e ? 0x400 : 0) + j * 8]; int y = o[0]; if (y >= 192) y -= 256; if ((o[5] >> 4) == pal[i] && y == u.y0) o0 = o; }
              prio = o0 ? (o0[5] >> 2) & 3 : 0; }
            u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
            int cy = (u.y0 + u.y1) / 2, cx = (u.x0 + u.x1) / 2;
            for (int bg = 0; bg < 4 && !hidden; bg++) {
                u16 cnt; memcpy(&cnt, &g_io9[(e ? 0x400 : 0) + 8 + bg * 2], 2);
                if (!(dc & (0x100u << bg)) || (int)(cnt & 3) >= prio) continue;
                const u32 *img = single_bg_layer(bg);
                if (img && cy >= 0 && cy < 192 && cx >= 0 && cx < 256 && (img[cy * 256 + cx] >> 24)) hidden = 1;
            }
            if (!hidden) add_target(u);
            else for (int j = 0; j < 128; j++) {   /* (a hidden row: its icon and words are hidden too; not the buttons in front) */
                const u8 *o = &g_oam[(e ? 0x400 : 0) + j * 8];
                if ((o[1] & 3) == 2 || (o[1] >> 6) > 2 || ((o[5] >> 2) & 3) == 0) continue;
                int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
                int y = o[0]; if (y >= 192) y -= 256;
                int w = W[o[1] >> 6][o[3] >> 6], h = H[o[1] >> 6][o[3] >> 6];
                if (y < u.y0 - 8 || y + h > u.y1 + 8 || x < u.x0 - 8 || x + w > u.x1 + 8) continue;
                for (int yy = y / 2; yy < (y + h) / 2; yy++) for (int xx = x / 2; xx < (x + w) / 2; xx++)
                    if (yy >= 0 && yy < 96 && xx >= 0 && xx < 128) g_cell[yy][xx] = 0;
            }
        }
        for (int y = r[i].y0 / 2; y < r[i].y1 / 2; y++) for (int x = r[i].x0 / 2; x < r[i].x1 / 2; x++)
            if (y >= 0 && y < 96 && x >= 0 && x < 128) g_cell[y][x] = 0;
    }
}
static int sprite_targets_drawn(void) {
    const u32 *img = single_obj_layer();
    if (!img) return 0;
    int any = 0;
    /* the rail map seen from the menu bar (UI 8): the places, the dashed tracks between them and the back arrow are
     * all sprites, so the tracks join the places into one piece; split by colour, a stretch of track came out as a
     * target and a small place was lost. The tracks' two purples (blue at full) are left out there, so each place
     * (its icon on its base) and the arrow are pieces of their own; a tap on a place shows its map, as on the DS */
    int rail8 = gs_mode() == GS_ADVENTURE && gs_ui_mode() == 8;
    for (int cy = 0; cy < 96; cy++) for (int cx = 0; cx < 128; cx++) {
        const u32 *p = &img[(cy * 2) * 256 + cx * 2];
        int on = 0;
        for (int k = 0; k < 4; k++) {
            u32 c = p[(k >> 1) * 256 + (k & 1)];
            if (!(c >> 24)) continue;
            if (rail8) { int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255; if (b >= 240 && r >= 130 && r <= 200 && g >= 105 && g <= 175 && r > g) continue; }
            on = 1;
        }
        g_cell[cy][cx] = (u8)on;
        any |= g_cell[cy][cx];
    }
    text_sheets_out();
    if (!any) return 1;
    memset(g_lab, 0, sizeof g_lab);
    int nl = 0;
    Rect big[16]; int nbig = 0;
    for (int i = 0; i < 96 * 128; i++) {
        if (!g_cell[i / 128][i % 128] || g_lab[i]) continue;
        int sp = 0, x0 = 128, y0 = 96, x1 = -1, y1 = -1;
        g_lab[i] = ++nl; g_stk[sp++] = i;
        while (sp) {
            int j = g_stk[--sp], x = j % 128, y = j / 128;
            if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                int X = x + dx, Y = y + dy;
                if (X < 0 || X >= 128 || Y < 0 || Y >= 96 || !g_cell[Y][X] || g_lab[Y * 128 + X]) continue;
                g_lab[Y * 128 + X] = nl; g_stk[sp++] = Y * 128 + X;
            }
        }
        Rect q = {(s16)(x0 * 2), (s16)(y0 * 2), (s16)((x1 + 1) * 2), (s16)((y1 + 1) * 2)};
        int w = q.x1 - q.x0, h = q.y1 - q.y0;
        if (w > 150 || h > 60) { if (nbig < 16) big[nbig++] = q; continue; }
        add_target(q);
    }
    for (int k = 0; k < nbig; k++) split_by_colour(img, big[k]);
    /* icons on a strip (the menu bar's items): touching sprites of one palette, of an icon's size,
     * within a big piece (in play; the file screens' big pieces are rows and bars) */
    if (nbig && gs_mode() == GS_ADVENTURE) {
        int e = touch_engine();
        Rect r[128]; int pal[128], n = 0;
        for (int i = 0; i < 128; i++) {
            const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
            int x0, y0, x1, y1;
            if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
            int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
            int y = o[0]; if (y >= 192) y -= 256;
            Rect q = {(s16)(x + x0), (s16)(y + y0), (s16)(x + x1), (s16)(y + y1)};
            if (q.x1 - q.x0 > 34 || q.y1 - q.y0 > 34) continue;
            r[n] = q; pal[n] = o[5] >> 4; n++;
        }
        int par[128]; for (int i = 0; i < n; i++) par[i] = i;
        for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
            if (pal[i] != pal[j] || !touching(r[i], r[j], 1)) continue;
            int a2 = i, b2 = j; while (par[a2] != a2) a2 = par[a2]; while (par[b2] != b2) b2 = par[b2];
            if (a2 != b2) par[b2] = a2;
        }
        for (int i = 0; i < n; i++) {
            if (par[i] != i) continue;
            Rect u = r[i];
            for (int j = 0; j < n; j++) { int b2 = j; while (par[b2] != b2) b2 = par[b2]; if (b2 != i) continue;
                if (r[j].x0 < u.x0) u.x0 = r[j].x0; if (r[j].y0 < u.y0) u.y0 = r[j].y0;
                if (r[j].x1 > u.x1) u.x1 = r[j].x1; if (r[j].y1 > u.y1) u.y1 = r[j].y1; }
            int w = u.x1 - u.x0, h = u.y1 - u.y0;
            if (w < 12 || h < 12 || w > 34 || h > 34) continue;
            for (int k = 0; k < nbig; k++)
                if (u.x0 >= big[k].x0 && u.x1 <= big[k].x1 && u.y0 >= big[k].y0 && u.y1 <= big[k].y1) { add_target(u); break; }
        }
    }
    return 1;
}
/* (before the first render: touching pieces of one palette are one thing) */
static void sprite_targets(void) {
    if (g_touch_e_force < 0 && sprite_targets_drawn()) return;
    int e = touch_engine();
    u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
    if (!(dc & 0x1000)) return;
    Rect r[128]; int pal[128], n = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x0, y0, x1, y1;
        if (((o[1] >> 2) & 3) == 3) continue;   /* (a bitmap sprite: a captured picture) */
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        Rect q = {(s16)(x + x0), (s16)(y + y0), (s16)(x + x1), (s16)(y + y1)};
        if (q.x1 <= 0 || q.y1 <= 0 || q.x0 >= 256 || q.y0 >= 192) continue;
        if (q.x1 - q.x0 >= 128 && q.y1 - q.y0 >= 64) continue;   /* (a panel, a backdrop) */
        r[n] = q; pal[n] = o[5] >> 4; n++;
    }
    int par[128]; for (int i = 0; i < n; i++) par[i] = i;
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
        if (pal[i] != pal[j]) continue;
        if (r[i].x0 > r[j].x1 + 2 || r[j].x0 > r[i].x1 + 2 || r[i].y0 > r[j].y1 + 2 || r[j].y0 > r[i].y1 + 2) continue;
        int a = i, b = j; while (par[a] != a) a = par[a]; while (par[b] != b) b = par[b];
        if (a != b) par[b] = a;
    }
    for (int i = 0; i < n; i++) {
        int a = i; while (par[a] != a) a = par[a];
        if (a != i) continue;
        Rect u = r[i];
        for (int j = 0; j < n; j++) { int b = j; while (par[b] != b) b = par[b]; if (b != i) continue;
            if (r[j].x0 < u.x0) u.x0 = r[j].x0; if (r[j].y0 < u.y0) u.y0 = r[j].y0;
            if (r[j].x1 > u.x1) u.x1 = r[j].x1; if (r[j].y1 > u.y1) u.y1 = r[j].y1; }
        add_target(u);
    }
}
/* buttons drawn as background tiles (on each background above the lowest one, solid
 * regions of a button's size on a 4x4 grid; needs the compositor's layer renders) */
static char g_bgdbg[256];
static void bg_targets(void) {
    int dl = 0; g_bgdbg[0] = 0;
    int e = touch_engine();
    u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
    int lowest = -1, lp = -1;
    for (int bg = 0; bg < 4; bg++) {
        if (!(dc & (0x100u << bg)) || (e == 0 && bg == 0 && (dc & 8))) continue;
        u16 cnt; memcpy(&cnt, &g_io9[(e ? 0x400 : 0) + 8 + bg * 2], 2);
        if ((int)(cnt & 3) >= lp) { lp = cnt & 3; lowest = bg; }
    }
    static u8 cell[48][64]; static int lab[48 * 64], stk[48 * 64];
    for (int bg = 0; bg < 4; bg++) {
        if (bg == lowest || !(dc & (0x100u << bg))) continue;
        const u32 *img = single_bg_layer(bg);
        if (!img) { dl += snprintf(g_bgdbg + dl, sizeof g_bgdbg - dl, " bg%d:none", bg); continue; }
        int filled = 0;
        for (int cy = 0; cy < 48; cy++) for (int cx = 0; cx < 64; cx++) {
            int k = 0;
            for (int y = 0; y < 4; y += 2) for (int x = 0; x < 4; x += 2) k += (img[(cy * 4 + y + 1) * 256 + cx * 4 + x + 1] >> 24) != 0;
            cell[cy][cx] = k >= 3; filled += cell[cy][cx];
        }
        dl += snprintf(g_bgdbg + dl, sizeof g_bgdbg - dl, " bg%d:%d", bg, filled);
        if (filled > 64 * 48 * 6 / 10) continue;   /* a panel, not buttons */
        memset(lab, 0, sizeof lab);
        int nl = 0;
        for (int i = 0; i < 48 * 64; i++) {
            if (!cell[i / 64][i % 64] || lab[i]) continue;
            int sp = 0, x0 = 64, y0 = 48, x1 = -1, y1 = -1, cnt = 0;
            lab[i] = ++nl; stk[sp++] = i;
            while (sp) {
                int j = stk[--sp], x = j % 64, y = j / 64; cnt++;
                if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
                static const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                for (int k = 0; k < 4; k++) {
                    int X = x + d[k][0], Y = y + d[k][1];
                    if (X < 0 || X >= 64 || Y < 0 || Y >= 48 || !cell[Y][X] || lab[Y * 64 + X]) continue;
                    lab[Y * 64 + X] = nl; stk[sp++] = Y * 64 + X;
                }
            }
            int w = (x1 - x0 + 1) * 4, h = (y1 - y0 + 1) * 4;
            if (w < 16 || h < 12 || (w > 220 && h > 72) || cnt * 16 < w * h / 2) continue;
            add_target((Rect){(s16)(x0 * 4), (s16)(y0 * 4), (s16)((x1 + 1) * 4), (s16)((y1 + 1) * 4)});
        }
    }
}
static int touching(Rect a, Rect b, int gap) {
    return !(a.x0 > b.x1 + gap || b.x0 > a.x1 + gap || a.y0 > b.y1 + gap || b.y0 > a.y1 + gap);
}
static int area(Rect r) { return (r.x1 - r.x0) * (r.y1 - r.y0); }
static int inside(Rect in, Rect out) { return in.x0 >= out.x0 - 1 && in.y0 >= out.y0 - 1 && in.x1 <= out.x1 + 1 && in.y1 <= out.y1 + 1; }
static void item_row(void);
static void bar_buttons(void);
static void tidy_targets(int ui) {
    /* a panel holding buttons is not one: drop anything with two others inside it, and strips */
    for (int i = 0; i < g_ntg; i++) {
        int n = 0;   /* (buttons inside it; the hearts and icons on a file's row are not) */
        for (int j = 0; j < g_ntg; j++) if (j != i && inside(g_tg[j], g_tg[i]) && area(g_tg[j]) >= 300) n++;
        if (n >= 2 || g_tg[i].y1 - g_tg[i].y0 > 120 || g_tg[i].x1 - g_tg[i].x0 > 232) { g_tg[i--] = g_tg[--g_ntg]; }
    }
    /* a small piece laid over the end of a bigger one (a file's number on its row) is part of it */
    for (int i = 0; i < g_ntg; i++) for (int j = 0; j < g_ntg; j++) {
        if (i == j) continue;
        Rect a = g_tg[i], b = g_tg[j];
        int ix = (a.x1 < b.x1 ? a.x1 : b.x1) - (a.x0 > b.x0 ? a.x0 : b.x0), iy = (a.y1 < b.y1 ? a.y1 : b.y1) - (a.y0 > b.y0 ? a.y0 : b.y0);
        if (ix <= 2 || iy <= 2 || area(a) * 10 > area(b) * 4 || inside(a, b)) continue;
        Rect u = {a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1};
        g_tg[j] = u; g_tg[i] = g_tg[--g_ntg]; i = -1; break;
    }
    /* a label and its icon (or an item and its count) are one button: touching pieces whose
     * bounds hardly exceed the two */
    for (int again = 1; again; ) {
        again = 0;
        for (int i = 0; i < g_ntg && !again; i++) for (int j = i + 1; j < g_ntg && !again; j++) {
            Rect a = g_tg[i], b = g_tg[j];
            if (inside(b, a)) { g_tg[j] = g_tg[--g_ntg]; again = 1; break; }
            if (inside(a, b)) { g_tg[i] = b; g_tg[j] = g_tg[--g_ntg]; again = 1; break; }
            if (!touching(a, b, 2)) continue;
            Rect u = {a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1};
            if ((area(a) < area(b) ? area(a) : area(b)) >= 320 || area(u) * 4 > (area(a) + area(b)) * 5 || u.x1 - u.x0 > 64 || u.y1 - u.y0 > 64) continue;
            g_tg[i] = u; g_tg[j] = g_tg[--g_ntg]; again = 1;
        }
    }
    /* a pointer beside a wide button (the Game Over screen's arrows either side of the one chosen) points at it:
     * it is part of that button, not a button of its own (the focus sat on the arrow by "Continue") */
    for (int i = 0; i < g_ntg; i++) for (int j = 0; j < g_ntg; j++) {
        if (i == j) continue;
        Rect a = g_tg[i], b = g_tg[j];
        int aw = a.x1 - a.x0, bw = b.x1 - b.x0;
        if (aw > 32 || bw < 4 * aw || a.y0 < b.y0 - 2 || a.y1 > b.y1 + 2 || (a.x0 <= 8 && a.y1 >= 176)) continue;
        if (!((a.x1 <= b.x0 && b.x0 - a.x1 <= 8) || (a.x0 >= b.x1 && a.x0 - b.x1 <= 8))) continue;
        Rect u = {a.x0 < b.x0 ? a.x0 : b.x0, b.y0, a.x1 > b.x1 ? a.x1 : b.x1, b.y1};
        g_tg[j] = u; g_tg[i] = g_tg[--g_ntg]; i = -1; break;
    }
    /* a title bar along the top edge (Select File, ...) names the screen; it isn't a button */
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 <= 1 && g_tg[i].x1 - g_tg[i].x0 >= 160 && g_tg[i].y1 - g_tg[i].y0 <= 28) { g_tg[i--] = g_tg[--g_ntg]; }
    /* the menu bar's item row: the icons stand on one orange strip, so they are found by columns:
     * across the row, columns holding pixels of other colours than the strip's are icons */
    if (ui == 6) item_row();
    if (ui == 6) bar_buttons();
    /* over the field (the menu bar): the hearts and the rupee count are shown, not touched */
    if (ui == 6) for (int i = 0; i < g_ntg; i++) if (g_tg[i].y1 <= 60) { g_tg[i--] = g_tg[--g_ntg]; }
}

/* the menu bar's lower row (UI 6): Save, Collection, Map, Rail Map and the arrow that folds the bar away are sprites
 * of their own, laid on a green panel and a brown frame that are one tile each, repeated along the row, and all of it
 * touches, so the drawn sprites are one piece and were split by colour: the panel's green cut across the buttons
 * (Collection and Map came out as two targets each), and with an early save (no Rail Map yet: an empty stretch of
 * panel) Map, the empty panel and the arrow were one target whose middle was bare panel, so neither Map nor the arrow
 * could be chosen (PH lesson 103: test a screen on an early save too). Now the row's targets are the game's own
 * button sprites: those whose tile isn't repeated in the row, joined by palette where they touch (an icon and its
 * label). Kept as before if that finds fewer than two. */
static void bar_buttons(void) {
    int e = touch_engine();
    Rect r[64]; int pal[64], tile[64], n = 0;
    for (int i = 0; i < 128 && n < 64; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2) continue;   /* (hidden) */
        int y = o[0]; if (y >= 192) y -= 256;
        if (y < 155 || y >= 186) continue;   /* (the row's sprites start at 159-175; the item strip's end at 150) */
        int x0, y0, x1, y1;
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        r[n] = (Rect){(s16)(x + x0), (s16)(y + y0), (s16)(x + x1), (s16)(y + y1)};
        pal[n] = o[5] >> 4; tile[n] = o[4] | (o[5] & 3) << 8; n++;
    }
    int keep[64], par[64];
    for (int i = 0; i < n; i++) {
        keep[i] = 1; par[i] = i;
        for (int j = 0; j < n; j++) if (j != i && tile[j] == tile[i] && pal[j] == pal[i]) keep[i] = 0;   /* (panel, frame) */
    }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
        if (!keep[i] || !keep[j] || pal[i] != pal[j] || !touching(r[i], r[j], 2)) continue;
        int a = i, b = j; while (par[a] != a) a = par[a]; while (par[b] != b) b = par[b];
        if (a != b) par[b] = a;
    }
    Rect g[16]; int ng = 0;
    for (int i = 0; i < n && ng < 16; i++) {
        if (!keep[i] || par[i] != i) continue;
        Rect u = r[i];
        for (int j = 0; j < n; j++) { if (!keep[j]) continue; int b = j; while (par[b] != b) b = par[b]; if (b != i) continue;
            if (r[j].x0 < u.x0) u.x0 = r[j].x0; if (r[j].y0 < u.y0) u.y0 = r[j].y0;
            if (r[j].x1 > u.x1) u.x1 = r[j].x1; if (r[j].y1 > u.y1) u.y1 = r[j].y1; }
        int w = u.x1 - u.x0, h = u.y1 - u.y0;
        if (w < 12 || h < 12 || w > 64 || h > 40 || u.x1 <= 0 || u.x0 >= 256) continue;
        if (u.y1 > 192) u.y1 = 192;
        g[ng++] = u;
    }
    /* a piece lying mostly on another is part of that button (a save in Aboda has a 16x16 sprite of its own palette
     * over Map, behind the bar: it came out as a sixth button) */
    for (int i = 0; i < ng; i++) for (int j = 0; j < ng; j++) {
        if (i == j || area(g[i]) > area(g[j])) continue;
        int ix = (g[i].x1 < g[j].x1 ? g[i].x1 : g[j].x1) - (g[i].x0 > g[j].x0 ? g[i].x0 : g[j].x0);
        int iy = (g[i].y1 < g[j].y1 ? g[i].y1 : g[j].y1) - (g[i].y0 > g[j].y0 ? g[i].y0 : g[j].y0);
        if (ix <= 0 || iy <= 0 || ix * iy * 2 <= area(g[i])) continue;
        if (g[i].x0 < g[j].x0) g[j].x0 = g[i].x0; if (g[i].y0 < g[j].y0) g[j].y0 = g[i].y0;
        if (g[i].x1 > g[j].x1) g[j].x1 = g[i].x1; if (g[i].y1 > g[j].y1) g[j].y1 = g[i].y1;
        g[i] = g[--ng]; i = -1; break;
    }
    if (ng < 2) return;
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 152) { g_tg[i--] = g_tg[--g_ntg]; }
    for (int k = 0; k < ng && g_ntg < MAX_TG; k++) g_tg[g_ntg++] = g[k];
}

/* the menu bar's item row (UI 6): the band the strip pieces cover; within it, per column, the
 * pixels that are not the strip's own hue; runs of such columns are the icons */
static void item_row(void) {
    const u32 *img = single_obj_layer();
    if (!img) return;
    int y0 = 999, y1 = -1;
    for (int i = 0; i < g_ntg; i++) {
        int h = g_tg[i].y1 - g_tg[i].y0;
        if (g_tg[i].y0 >= 118 && g_tg[i].y0 <= 148 && h <= 36 && g_tg[i].y1 <= 166) {
            if (g_tg[i].y0 < y0) y0 = g_tg[i].y0; if (g_tg[i].y1 > y1) y1 = g_tg[i].y1; }
    }
    /* (nightly 13: on a later save, htw 10-1 with nine items held, nothing small was found in the band: the row came as one
     * 248 x 59 target over the strip and the buttons under it, so neither the stick nor Action could pick an item and the
     * Spirit Flute at the row's end was out of reach. Then the band is that target's top 30 rows, the strip's icon height
     * on the saves where the row splits: 131-161) */
    int wide = -1;
    if (y1 < 0)
        for (int i = 0; i < g_ntg; i++)
            if (g_tg[i].y0 >= 118 && g_tg[i].y0 <= 148 && g_tg[i].x1 - g_tg[i].x0 >= 150 && g_tg[i].y1 - g_tg[i].y0 > 36) {
                wide = i; y0 = g_tg[i].y0; y1 = y0 + 30; break; }
    if (y1 < 0 || y1 - y0 < 14) return;
    if (wide >= 0) g_tg[wide] = g_tg[--g_ntg];   /* (dropped: the band's items replace it, the buttons below are their own) */
    /* the strip's hue: the commonest family in the band */
    int hist[13] = {0};
    for (int y = y0; y < y1; y += 2) for (int x = 0; x < 256; x += 2) hist[hue_of(img[y * 256 + x])]++;
    int sh = 1; for (int k = 2; k < 13; k++) if (hist[k] > hist[sh]) sh = k;
    int col[256];
    for (int x = 0; x < 256; x++) {
        int n = 0;
        for (int y = y0 + 2; y < y1 - 2; y++) {
            u32 c = img[y * 256 + x];
            if (!(c >> 24)) continue;
            int h = hue_of(c), d = abs(h - sh); if (d > 6) d = 12 - d;
            if (h == 0 || d > 1) n++;   /* (outlines, white, other colours) */
        }
        col[x] = n;
    }
    /* drop what was found in the band; keep the rest (tab, buttons below) */
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= y0 - 2 && g_tg[i].y1 <= y1 + 2) { g_tg[i--] = g_tg[--g_ntg]; }
    int thr = (y1 - y0) / 4;
    for (int x = 0; x < 256;) {
        if (col[x] < thr) { x++; continue; }
        int x0 = x; while (x < 256 && col[x] >= thr / 2) x++;
        /* (nightly 13: the chosen item's white ring can touch its neighbours, htw 20-1: bombs, Sand Wand and flute came as one
         * 85 px item. An item is at most ~32 px, so a longer run is cut at its thinnest column, again until each piece fits) */
        int cut[16], nc = 0, a0 = x0;
        while (x - a0 > 38 && nc < 15) {
            int best = -1; for (int k = a0 + 12; k <= a0 + 36 && k < x - 12; k++) if (best < 0 || col[k] < col[best]) best = k;
            if (best < 0) break;
            cut[nc++] = best; a0 = best + 1;
        }
        cut[nc] = x;
        for (int c = 0, s0 = x0; c <= nc; s0 = cut[c] + 1, c++)
            if (cut[c] - s0 >= 8 && g_ntg < MAX_TG) g_tg[g_ntg++] = (Rect){(s16)(s0 - 1), (s16)y0, (s16)(cut[c] + 1), (s16)y1};
    }
}

/* A letter open in the Collection: its page is a sheet of sprites, and the list it came from stays behind it
 * (its rows, scroll arrows and bar, all at a lower priority). What can be touched are the page's own buttons,
 * drawn in front: the page arrows, the arrow that puts the letter's map or picture on the upper screen, the
 * map icon, Back. Those are the targets then: the front sprites (priority 0) apart from the sheet, joined by
 * palette where they touch (playtest: the page arrow couldn't be chosen, so a letter's second page was
 * out of reach). */
static int letter_targets(void) {
    if (g_sheet_pal < 0) return 0;
    int e = touch_engine();
    Rect r[128]; int pal[128], n = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x0, y0, x1, y1;
        if (((o[5] >> 2) & 3) != 0 || (o[5] >> 4) == g_sheet_pal) continue;
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        Rect q = {(s16)(x + x0), (s16)(y + y0), (s16)(x + x1), (s16)(y + y1)};
        if (q.x1 <= 0 || q.y1 <= 0 || q.x0 >= 256 || q.y0 >= 192) continue;
        r[n] = q; pal[n] = o[5] >> 4; n++;
    }
    int par[128]; for (int i = 0; i < n; i++) par[i] = i;
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
        if (pal[i] != pal[j] || !touching(r[i], r[j], 2)) continue;
        int a = i, b = j; while (par[a] != a) a = par[a]; while (par[b] != b) b = par[b];
        if (a != b) par[b] = a;
    }
    g_ntg = 0;
    for (int i = 0; i < n; i++) {
        int a = i; while (par[a] != a) a = par[a];
        if (a != i) continue;
        Rect u = r[i];
        for (int j = 0; j < n; j++) { int b = j; while (par[b] != b) b = par[b]; if (b != i) continue;
            if (r[j].x0 < u.x0) u.x0 = r[j].x0; if (r[j].y0 < u.y0) u.y0 = r[j].y0;
            if (r[j].x1 > u.x1) u.x1 = r[j].x1; if (r[j].y1 > u.y1) u.y1 = r[j].y1; }
        if (u.x1 - u.x0 >= 12 && u.y1 - u.y0 >= 12) add_target(u);
    }
    return 1;
}
/* The shop's wares (UI 16) as targets (nightly 7, the hunt list's "choosing a ware": only the mouse could choose one, and
 * only above where it was drawn). Each ware on the counter is a SHIT actor (+0x50 its slot, +0x52 the item; shown while
 * flags & 3 == 3; the Castle Town shop has five: three at z -1.1, two at -0.3). The touch screen is the game's close-up of
 * the counter, drawn by its own camera on every other frame (3D on both screens), so a ware is where it projects through
 * that camera: on those frames all of them land on the touch screen (the other camera, the shopkeeper's, puts some off
 * it). Measured: the red potion at (128, 59), where the game takes its tap; boxes of 40 px as the game's own. */
static float g_sw_x[8], g_sw_y[8]; static int g_sw_n; static u64 g_sw_at;
static u32 g_sw_actor[8]; static int g_sw_id[8]; static u64 g_sw_seen;   /* (each ware: its actor and the item it is, +0xE4) */
static void shop_wares_track(void) {   /* (every frame: the close-up's camera is the game's on every other one) */
    float *wx = g_sw_x, *wy = g_sw_y;
    u32 m = rd32(0x027E0CE4u);
    if (in_ram(m)) {
        u32 t = rd32(m), e = rd32(m + 4);
        float px[8], py[8]; u32 ac[8]; int id[8], n = 0, ok = 1;
        for (u32 q = t; in_ram(q) && q < e && q < t + 4096 && n < 8; q += 4) {
            u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x90) : 0;
            if (!in_ram(pr) || rd32(pr + 0x20) != FCC('S','H','I','T') || (rd32(a + 0x58) & 3) != 3) continue;
            float sx, sy;
            if (!st_project(q12(rd32(a + 4)), q12(rd32(a + 8)), q12(rd32(a + 12)), &sx, &sy) || sx < 4 || sx > 252 || sy < 4 || sy > 188) ok = 0;
            px[n] = sx; py[n] = sy; ac[n] = a; id[n] = (int)rd32(a + 0xE4); n++;
        }
        /* (the wares are known as soon as they are on the counter, for the board from its first frame: playtest
         * 2026-12-19, "a few frames ... where it seems to go into an overhead view"; their places on the screen, which
         * only the clicks need, once the camera has come to the close-up with every ware in view) */
        if (n) { memcpy(g_sw_actor, ac, sizeof ac); memcpy(g_sw_id, id, sizeof id); g_sw_n = n; g_sw_seen = g_frames; }
        /* (and only from the close-up's frames: the 3D engine shown on top (measured in Castle Town's shop and the Anouki
         * General Store, the close-up's frames every one, the shopkeeper's never). Castle Town's shopkeeper camera puts
         * wares off the screen, which alone had told the frames apart; the Anouki store's keeps all five on it, so the
         * taps went to the shopkeeper's view and no ware could be picked; nightly 10) */
        if (n && ok && gpu_a_on_top()) { memcpy(wx, px, sizeof px); memcpy(wy, py, sizeof py); g_sw_at = g_frames; }
        else if (!n) g_sw_n = 0;
    }
}
static void shop_wares(void) {
    const float *wx = g_sw_x, *wy = g_sw_y;
    if (g_frames - g_sw_at > 6) return;   /* (no close-up lately: none) */
    for (int i = 0; i < g_sw_n && g_ntg < MAX_TG; i++) {
        Rect r = { (s16)lrintf(wx[i] - 20), (s16)lrintf(wy[i] - 20), (s16)lrintf(wx[i] + 20), (s16)lrintf(wy[i] + 20) };
        int dup = 0;   /* (a ware's own sprite target, if the finder made one there) */
        for (int k = 0; k < g_ntg; k++) if (g_tg[k].x0 < r.x1 && r.x0 < g_tg[k].x1 && g_tg[k].y0 < r.y1 && r.y0 < g_tg[k].y1 && g_tg[k].y1 <= 150) dup = 1;
        if (!dup) g_tg[g_ntg++] = r;
    }
}
static int g_msg_box;   /* a message box across the bottom (waiting for a press: A turns the page) */
static u64 g_rail_lesson;   /* (the frame a rail map lesson was last up) */
int assist_st_rail_lesson(void) { return g_rail_lesson && g_frames - g_rail_lesson <= 2; }
static int shop_btn_st(int quit); static int ware_target(int w); static int g_shop_click, g_sv_pick = -1, g_shop_a;
static void find_targets(void) {
    g_ntg = 0;
    g_sheet_pal = -1;
    /* (3D on both screens with one screen shown as a captured picture, the Castle Town shop: engine A draws the 3D and
     * trades screens every frame; on the frame it shows the top screen, its sprites are the top screen's (the
     * shopkeeper's words) and the touch screen is engine B's capture of the frame before, bitmap sprites only. The
     * button finder read whichever engine it guessed and found nothing (or the words' box), so Quit could only be
     * clicked: buttons were stuck in the shop. Now the touch screen's own frame is read from its engine's sprites
     * (the layer render may be of the other engine), and the captured frame keeps those targets) */
    if (gs_mode() == GS_ADVENTURE && (gs_ui_mode() == 16 || gs_ui_mode() == -1)) shop_wares_track();   /* (-1: the counter coming, below) */
    { void st_rupee_icon(void); if (gs_mode() == GS_ADVENTURE && (gs_ui_mode() == 16 || gs_ui_mode() == 6)) st_rupee_icon(); }   /* (the shop, and the Menu bar's wallet if it is the same) */
    int e = touch_engine();
    static Rect kept[MAX_TG]; static int nkept, kept_frame = -100;
    if (capture_sheet(e) && !capture_sheet(1 - e)) {   /* the captured frame: last frame's buttons stand */
        if (g_frames - kept_frame <= 2) { memcpy(g_tg, kept, sizeof(Rect) * (size_t)nkept); g_ntg = nkept; }
        return;
    }
    int live = capture_sheet(1 - e);   /* the live frame of such a scene: this engine's own sprites (the layer render may be the other's) */
    if (live) g_touch_e_force = e;
    sprite_targets();
    if (!letter_targets()) {
        if (g_touch_e_force < 0) bg_targets();
        tidy_targets(gs_mode() == GS_ADVENTURE ? gs_ui_mode() : -1);
    }
    g_touch_e_force = -1;
    /* the shop (UI 16): the Rupee count at the top left is shown, not touched */
    if (gs_mode() == GS_ADVENTURE && gs_ui_mode() == 16) for (int i = 0; i < g_ntg; i++) if (g_tg[i].y1 <= 44) { g_tg[i--] = g_tg[--g_ntg]; }
    if (gs_mode() == GS_ADVENTURE && gs_ui_mode() == 16) shop_wares();
    g_njunc = 0;
    if (gs_mode() == GS_ADVENTURE && gs_ui_mode() == 3) {   /* the rail map: its forks are targets too (waypoints), unless GO! / CANCEL are up */
        int popup = 0;
        for (int i = 0; i < g_ntg; i++) { int w = g_tg[i].x1 - g_tg[i].x0, h = g_tg[i].y1 - g_tg[i].y0; if (w >= 50 && w <= 90 && h >= 24 && h <= 50 && g_tg[i].y0 >= 80 && g_tg[i].y0 <= 130) popup = 1; }
        if (!popup) { rail_junctions(); for (int i = 0; i < g_njunc && g_ntg < MAX_TG; i++) g_tg[g_ntg++] = g_junc[i]; }
    }
    g_msg_box = 0;
    if (gs_mode() == GS_FILESELECT) for (int i = 0; i < g_ntg; i++)   /* (the file screens' messages; in play text is its own thing) */
        if (g_tg[i].x1 - g_tg[i].x0 >= 180 && g_tg[i].y1 - g_tg[i].y0 >= 40 && g_tg[i].y1 >= 180) { g_msg_box = 1; g_tg[i--] = g_tg[--g_ntg]; }
    /* reading order: top to bottom, left to right */
    for (int i = 1; i < g_ntg; i++) for (int j = i; j > 0; j--) {
        Rect a = g_tg[j - 1], b = g_tg[j];
        int ay = (a.y0 + a.y1) / 2, by = (b.y0 + b.y1) / 2;
        if (ay > by + 8 || (abs(ay - by) <= 8 && a.x0 > b.x0)) { g_tg[j - 1] = b; g_tg[j] = a; } else break;
    }
    if (g_njunc) {   /* (the rail map: stations first, so the ring starts on a station, never a fork) */
        Rect t[MAX_TG]; int n = 0;
        for (int i = 0; i < g_ntg; i++) if (junc_at(&g_tg[i]) < 0) t[n++] = g_tg[i];
        for (int i = 0; i < g_ntg; i++) if (junc_at(&g_tg[i]) >= 0) t[n++] = g_tg[i];
        memcpy(g_tg, t, sizeof(Rect) * (size_t)n);
    }
    /* (kept for the captured frame in reading order, as the live one: the shop's list changed order every other frame) */
    if (live) { memcpy(kept, g_tg, sizeof(Rect) * (size_t)g_ntg); nkept = g_ntg; kept_frame = (int)g_frames; }
}

/* Answers to a question are speech bubbles on the touch screen, each with a small tail
 * sprite (8x8, the same tile) at its left end, stacked one under another as in Phantom
 * Hourglass; the bubble's body is the larger sprites of the tail's palette to its right.
 * A lone bubble (Link's single reply) counts too. */
static int g_nchoice;
static Rect g_choice[4];
static void find_choices(void) {
    int e = touch_engine();
    const u8 *oam = &g_oam[e ? 0x400 : 0];
    g_nchoice = 0;
    for (int i = 0; i < 128 && !g_nchoice; i++) {
        const u8 *o = oam + i * 8;
        u16 a0 = (u16)(o[0] | o[1] << 8), a1 = (u16)(o[2] | o[3] << 8), a2 = (u16)(o[4] | o[5] << 8);
        if ((a0 & 0x300) == 0x200 || (a0 >> 14) || (a1 >> 14)) continue;   /* hidden, or not 8x8 */
        int x = a1 & 0x1FF, y = a0 & 0xFF;
        if (x >= 240 || y >= 150) continue;
        {   /* a bubble's tail sticks out at its left end: nothing else drawn just left of it */
            int clear = 1;
            for (int k = 0; k < 128 && clear; k++) {
                const u8 *r = oam + k * 8;
                u16 c0 = (u16)(r[0] | r[1] << 8), c2 = (u16)(r[4] | r[5] << 8);
                if (k == i || (c0 & 0x300) == 0x200 || c2 == a2) continue;
                int x0r, y0r, x1r, y1r;
                if (!gpu2d_obj_tight(e, k, &x0r, &y0r, &x1r, &y1r)) continue;
                int cx = (r[2] | r[3] << 8) & 0x1FF, cy = c0 & 0xFF; if (cx >= 256) cx -= 512; if (cy >= 192) cy -= 256;
                if (cx + x0r <= x - 3 && cx + x1r >= x - 1 && cy + y0r <= y + 4 && cy + y1r >= y + 4) clear = 0;
            }
            if (!clear) continue;
        }
        int n = 0;
        for (int j = 0; j < 128 && n < 4; j++) {
            const u8 *q = oam + j * 8;
            u16 b0 = (u16)(q[0] | q[1] << 8), b1 = (u16)(q[2] | q[3] << 8), b2 = (u16)(q[4] | q[5] << 8);
            if ((b0 & 0x300) == 0x200 || (b0 >> 14) || (b1 >> 14) || b2 != a2 || (int)(b1 & 0x1FF) != x) continue;
            int yy = b0 & 0xFF;
            if (yy >= 150) continue;
            /* its bubble: bigger sprites of the same palette just right of it, at its height */
            int x1 = -1, y0 = 999, y1 = -1, adj = 0, over = 0;
            for (int k = 0; k < 128; k++) {
                const u8 *r = oam + k * 8;
                u16 c0 = (u16)(r[0] | r[1] << 8), c1 = (u16)(r[2] | r[3] << 8), c2 = (u16)(r[4] | r[5] << 8);
                if ((c0 & 0x300) == 0x200 || (c2 >> 12) != (a2 >> 12) || (c2 & 0x3FF) == (a2 & 0x3FF)) continue;
                if (!(c0 >> 14) && !(c1 >> 14)) continue;   /* (another 8x8) */
                int cx = c1 & 0x1FF, cy = c0 & 0xFF;
                if (cy >= 192) cy -= 256;
                if (cx >= 256) cx -= 512;
                int x0r, y0r, x1r, y1r;
                if (cy < yy - 14 || cy > yy + 2 || !gpu2d_obj_tight(e, k, &x0r, &y0r, &x1r, &y1r)) continue;
                if (cx + x0r < x && cx + x1r > x + 2) over = 1;   /* (something of its palette under it: not a tail) */
                if (cx < x || cx > x + 160) continue;
                if (cx + x0r <= x + 10) adj = 1;   /* the body starts right beside the tail */
                if (cx + x1r > x1) x1 = cx + x1r;
                if (cy + y0r < y0) y0 = cy + y0r;
                if (cy + y1r > y1) y1 = cy + y1r;
            }
            if (x1 < x + 40 || y1 - y0 < 14 || !adj || over) continue;   /* (a bubble, not two small pieces of something else) */
            if (y1 > yy + 22) y1 = yy + 22;   /* (the next bubble overlaps this one's pieces) */
            g_choice[n++] = (Rect){(s16)x, (s16)(y0 < yy - 10 ? yy - 10 : y0), (s16)(x1 > 256 ? 256 : x1), (s16)y1};
        }
        if (!n) continue;
        for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (g_choice[b].y0 < g_choice[a].y0) { Rect t = g_choice[a]; g_choice[a] = g_choice[b]; g_choice[b] = t; }
        int ok = 1;
        for (int k = 1; k < n; k++) { int d = g_choice[k].y0 - g_choice[k - 1].y0; if (d < 16 || d > 40) ok = 0; }
        if (ok) g_nchoice = n;
    }
}

/* the back arrow (bottom-left corner of many screens) */
static int back_target(void) {
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].x0 <= 2 && g_tg[i].y1 >= 176 && g_tg[i].x1 <= 48 && g_tg[i].y1 - g_tg[i].y0 <= 42) return i;
    /* (the arrow run together with the panel beside it, the Collection's lists: its own square at the corner) */
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].x0 <= 2 && g_tg[i].y1 >= 176 && g_tg[i].y1 - g_tg[i].y0 <= 42) {
        g_tg[i].x1 = (s16)(g_tg[i].x0 + (g_tg[i].y1 - g_tg[i].y0)); return i;
    }
    if (gs_mode() == GS_ADVENTURE && gs_ui_mode() == 16) {   /* the shop: Quit, the button at the bottom left (Buy beside it once a ware is chosen) */
        int b = -1;
        for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 140 && g_tg[i].x1 - g_tg[i].x0 >= 40 && (b < 0 || g_tg[i].x0 < g_tg[b].x0)) b = i;
        if (b >= 0) return b;
    }
    if (gs_mode() == GS_ADVENTURE && gs_ui_mode() == 6)   /* the menu bar: its Menu tab (above the right end of the bar) folds it away */
        for (int i = 0; i < g_ntg; i++) if (g_tg[i].x0 >= 196 && g_tg[i].y0 >= 90 && g_tg[i].y1 <= 168 && g_tg[i].y1 - g_tg[i].y0 <= 30 && g_tg[i].x1 - g_tg[i].x0 >= 26) return i;
    return -1;
}
static int step_focus(int from, int dx, int dy) {
    if (from < 0 || from >= g_ntg) return g_ntg ? 0 : -1;
    float fx = (g_tg[from].x0 + g_tg[from].x1) * 0.5f, fy = (g_tg[from].y0 + g_tg[from].y1) * 0.5f;
    /* the nearest that way: first within a cone (a row, a column), else anywhere that way */
    for (int pass = 0; pass < 2; pass++) {
        int best = -1; float bs = 1e9f;
        for (int i = 0; i < g_ntg; i++) {
            if (i == from) continue;
            const Rect *t = &g_tg[i];
            /* (along: the gap between the two boxes that way; across: centre offset the other way) */
            float x = (t->x0 + t->x1) * 0.5f - fx, y = (t->y0 + t->y1) * 0.5f - fy;
            float along = x * dx + y * dy, across = fabsf(x * dy - y * dx);
            if (along <= (pass ? 8 : 2)) continue;
            if (pass == 0 && across > along * 1.2f + 8) continue;
            float s = along + across * 2.5f;
            if (s < bs) { bs = s; best = i; }
        }
        if (best >= 0) return best;
    }
    return from;
}


/* ------------------------------------------------------------- walking: the game's own control
 * Link's touch control (UnkStruct_027e0ce0_40_Base_14) steers him toward a held stylus: a
 * speed (+0x3C, from how far the stylus is) and a world angle (+0x44 / +0x46, 0 = +z, 0x4000
 * = +x). With no stylus down its update calls func_ov000_02096af4 (Rev 0 02096ad4) to clear
 * them; there the stick's own direction and tilt go in instead, so the stick walks Link as
 * exactly as a held stylus would, in any direction, without a stylus position to aim (the
 * fields are the ones StraDaMa's D-Pad Patch for the DS game uses). */
static float g_walk_m, g_walk_x, g_walk_y;   /* this frame's stick (screen directions), 0 = none */
static int g_walk_frames; static u32 g_walk_self, g_walk_sp, g_walk_ang;   /* (the harness's "targets") */
static u64 g_walk_last;   /* the frame the stick last walked Link (hle_st_no_touch) */
static int g_walk_frames_recent(void) { return g_walk_last && g_frames - g_walk_last < 6; }
/* Action on a prompt while the stick walks Link (2026-12-15, found by nightly 3: "Lift" on a rock did nothing while
 * the stick was pushed, at any tilt; standing, it lifted). Two causes: a tap that lands while he is running is lost
 * (the game reads it as steering), and once the tap is done the held stick took him back through his own control,
 * which cancelled the game's walk to the thing. On the DS a tap commits him: he goes there and acts until the stylus
 * touches again. So: he stops for a few frames before the tap, and the stick waits after it, until it is let go (then
 * a new push is the player's again), the action has happened (the prompt is no longer that verb on that thing), he
 * can't act (talk opened), or 90 frames pass. */
#define ACT_GAP 8   /* (frames standing before the tap; 4 lost the tap at full speed) */
static struct { int on, verb, wait, throw_; u32 ref; u64 until; float x, y, z; } g_act; static u32 g_act_carry;
static u64 g_ctl_frame;   /* the last frame Link's touch control ran its no-stylus branch */
void hle_st_no_touch_orig(Cpu *c);
/* the harness's "call FN R0 R1 R2" (tests only): a game function called from Link's own control, in the game's
 * context, to put a test into a state a save has already passed (a door opened long ago). Here in the button layer,
 * not the core, so it doesn't stop states carrying over. */
static u32 g_tcall[4]; static int g_tcall_n; u32 g_tcall_ret; int g_tcall_done;
void st_test_call(u32 fn, u32 a0, u32 a1, u32 a2) { g_tcall[0] = fn; g_tcall[1] = a0; g_tcall[2] = a1; g_tcall[3] = a2; g_tcall_n = 1; g_tcall_done = 0; }
void hle_st_no_touch(Cpu *c) {
    u32 self = c->r[0], from = c->r[14];
    hle_st_no_touch_orig(c);
    if (from != (g_gen_rom_version == 1 ? 0x020be594u : 0x020be554u)) return;
    if (g_tcall_n) {
        g_tcall_n = 0;
        u32 save[16]; memcpy(save, c->r, sizeof save);
        c->r[13] = (c->r[13] - 0x100) & ~7u; c->r[0] = g_tcall[1]; c->r[1] = g_tcall[2]; c->r[2] = g_tcall[3];
        rt_call(c, g_tcall[0]); g_tcall_ret = c->r[0];
        memcpy(c->r, save, sizeof save); g_tcall_done = 1;
    }
    g_ctl_frame = g_frames;   /* (Link's own control ran this frame: he is the player's to move) */
    st_cam_note();   /* (the camera as the game's own control sees it) */
    if (g_walk_m <= 0) return;
    /* the screen direction on the ground, through the camera (row vectors: view = world * R + t) */
    float cm[12], pm[16];
    if (!st_camera(cm, pm)) { cm[0] = cm[4] = cm[8] = 1; cm[1] = cm[2] = cm[3] = cm[5] = cm[6] = cm[7] = 0; }   /* (the identity: the stick's way as is) */
    float c0 = cm[0], c1 = cm[1], c6 = cm[6], c7 = cm[7];
    float det = c0 * c7 - c6 * c1, vx = g_walk_x, vy = -g_walk_y, dx, dz;
    if (fabsf(det) < 1e-4f) { dx = g_walk_x; dz = g_walk_y; }
    else { dx = (vx * c7 - c6 * vy) / det; dz = (c0 * vy - c1 * vx) / det; }
    u16 ang = (u16)(s32)lrintf(atan2f(dx, dz) * (65536.0f / 6.2831853f));
    /* the speed is the stylus's distance from Link in pixels (16.16): under 6 he stands, 6 walks,
     * 7 jogs, 8 and up runs (measured; the D-Pad Patch uses 6 and 95). A light tilt walks. */
    float t = g_walk_m;
    u32 sp = t < 0.45f ? 0x60000u : t < 0.7f ? 0x70000u : 0x5F0000u;
    wr32(self + 0x3C, sp);
    wr16(self + 0x44, ang); wr16(self + 0x46, ang);
    wr16(self + 0x40, 0); wr16(self + 0x5C, 0);
    g_walk_frames++; g_walk_self = self; g_walk_sp = sp; g_walk_ang = ang; g_walk_last = g_frames;
}


/* ------------------------------------------------------------- the name keyboard
 * The file screen's keyboard (touch-screen UI 15) is the same as Phantom Hourglass's: a
 * background, its keys listed in assist.c (k_name_keys, DS touch-screen centres). Typed
 * characters are tapped on it (Shift first for a capital, Caps and Shift tracked from every
 * tap on them); the keys join the focus targets for pads; B deletes, Start is OK. */
typedef struct { char c; s16 x, y, w; } NameKey;
extern const NameKey k_name_keys[]; extern const int k_n_name_keys;
#define NK_CAPS 1
#define NK_SHIFT 2
static int g_name_on, g_caps, g_shift, g_name_steady;
static char g_typeq[64]; static int g_typen;
int assist_st_name_entry(void) { return g_name_on; }
void assist_st_type(int c) { if (g_name_on && g_typen < (int)sizeof g_typeq) g_typeq[g_typen++] = (char)c; }
static const NameKey *name_key(char c) {
    for (int i = 0; i < k_n_name_keys; i++) if (k_name_keys[i].c == c) return &k_name_keys[i];
    return NULL;
}
static const NameKey *name_key_at(int x, int y) {
    for (int i = 0; i < k_n_name_keys; i++) {
        const NameKey *k = &k_name_keys[i];
        if (k->w && abs(x - k->x) <= k->w / 2 && abs(y - k->y) <= 9) return k;
    }
    return NULL;
}
static void key_push(const NameKey *k) { push(1, k->x, k->y, 4); push(0, k->x, k->y, 4); }   /* (quicker taps are sometimes missed) */
static void name_type(char c) {
    if (c == '\b' || c == '\n') { const NameKey *k = name_key(c); if (k) key_push(k); return; }
    int upper = c >= 'A' && c <= 'Z';
    char lc = upper ? (char)(c - 'A' + 'a') : c;
    const NameKey *k = name_key(lc);
    if (!k) return;   /* not on this keyboard */
    int letter = lc >= 'a' && lc <= 'z';
    if ((letter && upper != (g_caps ^ g_shift)) || (!letter && g_shift)) { key_push(name_key(NK_SHIFT)); g_shift ^= 1; }
    key_push(k);
    if (g_shift) g_shift = 0;   /* (Shift lasts one letter) */
}
static int name_screen(void) {   /* UI 15 with its keys up (BG1; the name question keeps UI 15 without them) */
    if (gs_mode() != GS_FILESELECT || gs_ui_mode() != 15) return 0;
    const u32 *k = single_bg_layer(1);
    if (!k) return 0;
    int on = 0, n = 0;
    for (int y = 56; y < 150; y += 4) for (int x = 12; x < 244; x += 4) { n++; on += (k[y * 256 + x] >> 24) != 0; }
    return on * 2 > n;
}
static void name_targets(void) {
    for (int i = 0; i < k_n_name_keys && g_ntg < MAX_TG; i++) {
        const NameKey *k = &k_name_keys[i];
        if (!k->w) continue;
        g_tg[g_ntg++] = (Rect){(s16)(k->x - k->w / 2), (s16)(k->y - 9), (s16)(k->x + k->w / 2), (s16)(k->y + 9)};
    }
}


/* ------------------------------------------------------------- the rail map
 * On the DS a route is drawn with the stylus from the train along the tracks; the game then
 * names the destination and offers GO! / CANCEL. Here the stations are focus targets, and
 * Action on one draws the route itself: the shortest way along the tracks from the train,
 * found on the map's own track layer (BG1: the lines alone, no icons over them), dragged in
 * as a stroke from the train. The train is the little Link icon (a 16x16 sprite, tile 51). */
#include <float.h>
static int rail_train(float *x, float *y) {
    int e = touch_engine();
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        u16 a0 = (u16)(o[0] | o[1] << 8), a1 = (u16)(o[2] | o[3] << 8), a2 = (u16)(o[4] | o[5] << 8);
        if ((a0 & 0x300) == 0x200 || (a0 >> 14) != 0 || (a1 >> 14) != 1 || (a2 & 0x3FF) != 51) continue;
        int sx = a1 & 0x1FF, sy = a0 & 0xFF; if (sx >= 256) sx -= 512; if (sy >= 192) sy -= 256;
        *x = sx + 8.0f; *y = sy + 8.0f;
        return 1;
    }
    /* Not at tile 51: found by its picture (2026-12-21, playtest: after the Collection a station sometimes couldn't be
     * chosen; a train icon loaded at another place in sprite memory would do that). Any 16x16 square sprite whose
     * drawn shape is the icon's (the colours too, or the shape alone). Logged once a session if even that fails. */
    {   int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
        static u32 img[64 * 64];
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < 128; i++) {
                const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
                u16 a0 = (u16)(o[0] | o[1] << 8), a1 = (u16)(o[2] | o[3] << 8);
                if ((a0 & 0x300) == 0x200 || (a0 >> 14) != 0 || (a1 >> 14) != 1) continue;
                int w, h; if (!gpu2d_obj_image(e, i, img, 64, 64, &w, &h)) continue;
                u64 hc = 1469598103934665603ull, hs = 1469598103934665603ull;
                for (int k = 0; k < w * h; k++) { u32 c = img[k] >> 24 ? img[k] : 0; hc = (hc ^ c) * 1099511628211ull; hs = (hs ^ (u32)(c != 0)) * 1099511628211ull; }
                if (pass == 0 ? hc != 0x8d3b284baf066673ull : hs != 0x57ce0b05f3930c28ull) continue;
                int sx = a1 & 0x1FF, sy = a0 & 0xFF; if (sx >= 256) sx -= 512; if (sy >= 192) sy -= 256;
                *x = sx + 8.0f; *y = sy + 8.0f;
                return 1;
            }
    }
    { static int said; if (!said) { said = 1; fprintf(stderr, "[train-input] f%llu: the rail map's train icon wasn't found (a station is tapped instead of routed)\n", (unsigned long long)g_frames); } }
    return 0;
}
static float g_rd[192 * 256]; static int g_rprev[192 * 256], g_heap[192 * 256 * 4], g_nheap;
static float hk(int i) { return g_rd[i]; }
static void hpush(int v) {
    int i = g_nheap++; g_heap[i] = v;
    while (i > 0) { int p = (i - 1) / 2; if (hk(g_heap[p]) <= hk(g_heap[i])) break; int t = g_heap[p]; g_heap[p] = g_heap[i]; g_heap[i] = t; i = p; }
}
static int hpop(void) {
    int r = g_heap[0]; g_heap[0] = g_heap[--g_nheap];
    for (int i = 0;;) { int l = 2 * i + 1, rr = l + 1, m = i;
        if (l < g_nheap && hk(g_heap[l]) < hk(g_heap[m])) m = l;
        if (rr < g_nheap && hk(g_heap[rr]) < hk(g_heap[m])) m = rr;
        if (m == i) break; int t = g_heap[m]; g_heap[m] = g_heap[i]; g_heap[i] = t; i = m; }
    return r;
}
/* one leg of a route: the cheapest way along the track layer from (fx, fy) to (tx, ty), appended to path (start
 * first); off the lines costs a lot: the way crosses an icon's gap, never cuts across country */
static u8 g_ron[192 * 256];
static int rail_leg(float fx, float fy, float tx, float ty, int *path, int np, int cap) {
    int s = (int)fy * 256 + (int)fx, t = (int)ty * 256 + (int)tx;
    for (int i = 0; i < 192 * 256; i++) { g_rd[i] = FLT_MAX; g_rprev[i] = -1; }
    g_nheap = 0; g_rd[s] = 0; hpush(s);
    while (g_nheap) {
        int c = hpop();
        if (c == t) break;
        int cx = c & 255, cy = c >> 8;
        for (int d = 0; d < 8; d++) {
            static const int ddx[8] = {1, -1, 0, 0, 1, 1, -1, -1}, ddy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
            int nx = cx + ddx[d], ny = cy + ddy[d];
            if (nx < 0 || nx > 255 || ny < 0 || ny > 191) continue;
            int n = ny * 256 + nx;
            float w = (g_ron[n] ? 1.0f : 25.0f) * (d >= 4 ? 1.414f : 1.0f), nd = g_rd[c] + w;
            if (nd < g_rd[n] && g_nheap < (int)(sizeof g_heap / sizeof g_heap[0]) - 1) { g_rd[n] = nd; g_rprev[n] = c; hpush(n); }
        }
    }
    if (s != t && g_rprev[t] < 0) return -1;
    int n0 = np;
    for (int c = t; c >= 0 && np < cap; c = g_rprev[c]) path[np++] = c;
    for (int i = n0, j = np - 1; i < j; i++, j--) { int x = path[i]; path[i] = path[j]; path[j] = x; }
    return np;
}
/* Junction waypoints (build 23: waypoints, for routes that must go a particular way): the points the
 * route must pass, in the order chosen (junctions by Action, stations by Spin), shown numbered on the map */
#define MAX_VIA 8
static float g_via[MAX_VIA][2]; static int g_nvia, g_via_last = -1;   /* (last route: how many waypoints it went through) */
static void via_toggle(float x, float y) {
    for (int i = 0; i < g_nvia; i++)
        if (fabsf(g_via[i][0] - x) < 4 && fabsf(g_via[i][1] - y) < 4) {   /* again: off the list */
            for (int j = i + 1; j < g_nvia; j++) { g_via[j - 1][0] = g_via[j][0]; g_via[j - 1][1] = g_via[j][1]; }
            g_nvia--; return;
        }
    if (g_nvia < MAX_VIA) { g_via[g_nvia][0] = x; g_via[g_nvia][1] = y; g_nvia++; }
}
int assist_st_rail_vias(float (*xy)[2], int max) {   /* (single.c draws them and the legend; -1: not the rail map by buttons) */
    if (gs_mode() != GS_ADVENTURE || gs_ui_mode() != 3 || gs_ui_changing()) return -1;
    if (!g_njunc && !g_nvia) return -1;   /* (GO! / CANCEL up, or no map yet) */
    int n = g_nvia < max ? g_nvia : max;
    for (int i = 0; i < n; i++) { xy[i][0] = g_via[i][0]; xy[i][1] = g_via[i][1]; }
    return n;
}
static int rail_route(float fx, float fy, float tx, float ty) {
    const u32 *trk = single_bg_layer(1);
    if (!trk) return 0;
    for (int i = 0; i < 192 * 256; i++) g_ron[i] = (trk[i] >> 24) != 0;
    static int path[192 * 256]; int np = 0;
    float px = fx, py = fy;
    for (int v = 0; v <= g_nvia; v++) {   /* train -> each waypoint in turn -> the station: one stroke */
        float qx = v < g_nvia ? g_via[v][0] : tx, qy = v < g_nvia ? g_via[v][1] : ty;
        int r = rail_leg(px, py, qx, qy, path, np, 192 * 256);
        if (r < 0) return 0;
        np = r; px = qx; py = qy;
    }
    g_via_last = g_nvia;
    if (np < 1) return 0;
    script_clear();
    push(1, fx, fy, 4);   /* on the train */
    int steps = (np + 2) / 3, cap = 120 + 60 * g_nvia; if (steps > cap) steps = cap;   /* (about 3 px a frame: a quick, steady stroke) */
    for (int k = 0; k < steps; k++) { int c = path[(int)((long)k * (np - 1) / (steps > 1 ? steps - 1 : 1))]; push(1, c & 255, c >> 8, 1); }
    push(1, tx, ty, 4); push(0, tx, ty, 3);
    g_nvia = 0;
    return 1;
}
/* the track's forks: where a ring round a track pixel crosses three or more separate runs of track (computed once per
 * picture of the map; a fork near a station is the station's) */
static void rail_junctions(void) {
    g_njunc = 0;
    const u32 *trk = single_bg_layer(1);
    if (!trk) return;
    static const int RR = 7; int ring[64][2], nr = 0;
    for (int k = 0; k < 56; k++) { float a = k * 6.2831853f / 56; ring[nr][0] = (int)lrintf(cosf(a) * RR); ring[nr][1] = (int)lrintf(sinf(a) * RR); nr++; }
    float cx[256], cy[256]; int cn[256], nc = 0;
    for (int y = RR + 1; y < 192 - RR - 1; y += 2) for (int x = RR + 1; x < 256 - RR - 1; x += 2) {
        if (!(trk[y * 256 + x] >> 24)) continue;
        int runs = 0, prev = (trk[(y + ring[nr - 1][1]) * 256 + x + ring[nr - 1][0]] >> 24) != 0, first = -1;
        for (int k = 0; k < nr; k++) {
            int on = (trk[(y + ring[k][1]) * 256 + x + ring[k][0]] >> 24) != 0;
            if (on && !prev) runs++;
            prev = on; (void)first;
        }
        if (runs < 3) continue;
        int j = 0;
        for (; j < nc; j++) if (fabsf(cx[j] / cn[j] - x) < 14 && fabsf(cy[j] / cn[j] - y) < 14) break;
        if (j == nc) { if (nc >= 256) continue; cx[nc] = cy[nc] = 0; cn[nc] = 0; nc++; }
        cx[j] += x; cy[j] += y; cn[j]++;
    }
    for (int j = 0; j < nc && g_njunc < MAX_JUNC; j++) {
        if (cn[j] < 3) continue;
        int x = (int)(cx[j] / cn[j]), y = (int)(cy[j] / cn[j]), near_ = 0, bd = 1 << 30, bx = x, by = y;
        for (int yy = y - 6; yy <= y + 6; yy++) for (int xx = x - 6; xx <= x + 6; xx++)   /* (on the track itself) */
            if (xx >= 0 && xx < 256 && yy >= 0 && yy < 192 && (trk[yy * 256 + xx] >> 24) && (xx - x) * (xx - x) + (yy - y) * (yy - y) < bd)
                { bd = (xx - x) * (xx - x) + (yy - y) * (yy - y); bx = xx; by = yy; }
        x = bx; y = by;
        for (int i = 0; i < g_ntg && !near_; i++) if (x >= g_tg[i].x0 - 6 && x <= g_tg[i].x1 + 6 && y >= g_tg[i].y0 - 6 && y <= g_tg[i].y1 + 6) near_ = 1;
        if (!near_) g_junc[g_njunc++] = (Rect){(s16)(x - 5), (s16)(y - 5), (s16)(x + 5), (s16)(y + 5)};
    }
}
static int junc_at(const Rect *t) {
    for (int i = 0; i < g_njunc; i++) if (abs(t->x0 - g_junc[i].x0) <= 1 && abs(t->y0 - g_junc[i].y0) <= 1 && t->x1 - t->x0 <= 12) return i;
    return -1;
}

/* ------------------------------------------------------------- the train
 * Driving is all touch on the DS: a gear lever at the right edge (four notches, top to
 * bottom: fast, slow, stop, reverse), a whistle cord at the top right, the track switch
 * at the bottom when a fork is near, the Route button (bottom left), and a tap on the
 * view fires the cannon. Here: Up / Down shift one notch (the handle dragged as a finger
 * would), Left / Right set the switch, B pulls the whistle for as long as it is held,
 * Action taps ahead (the cannon), the right stick drags the view round. Measured on the
 * touch screen (DS pixels): the handle sprite (palette 8, x 200-215) sits at y 70 / 86 /
 * 103 / 122, the knob 16 px below; the cord hangs at x 237 from the top. */
static const int k_notch_y[4] = {70, 86, 103, 122};
/* The save's hand setting (title screen: a file, Start, Options, Hand Settings). The file screen copies it to
 * data_0204a110 +0 (0x0204a0f0 in Rev 0 and Rev 1; ov026, the train, reads it there): 1 = left hand. A left-handed
 * save mirrors the train's touch screen: the lever, the whistle cord and Menu on the left, Route on the right
 * (Phantom Tracks found it; measured here 2026-12-19: unmirrored, the lever and the cord did nothing, Route opened
 * the menu bar). The points below are the right-handed ones; MX mirrors them. */
int assist_st_left_handed(void) { return (rd32(0x0204a0f0u) & 0xFF) == 1; }
static int g_lh;
static float MX(float x) { return g_lh ? 255.0f - x : x; }
static int train_notch(void) {
    int e = touch_engine();
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x = (o[2] | o[3] << 8) & 0x1FF, y = o[0];
        /* (left-handed, the gear box is on the left and the handle's left edge at x 16 / 16 / 16 / 33 for the four notches:
         * not a mirror of the right-handed 211 / 210 / 209 / 209 in reverse, so the mirrored test lost the handle there
         * and every push was ignored. Playtest 2026-12-21 18:57, left-handed: "In the video I try pushing up on the stick
         * numerous times with no success. I also tried using the D pad". The handle is the first palette-8 sprite in the
         * gear box's columns either way) */
        int in_box = g_lh ? x <= 56 : x >= 200 && x <= 215;
        if ((o[1] & 3) == 2 || (o[5] >> 4) != 8 || !in_box || y >= 192) continue;
        int best = 0;
        for (int k = 1; k < 4; k++) if (abs(y - k_notch_y[k]) < abs(y - k_notch_y[best])) best = k;
        return best;
    }
    return -1;
}
static int train_switch_up(void) {   /* the track switch's two arrows (palette 12, bottom centre) */
    int e = touch_engine(), n = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x = (o[2] | o[3] << 8) & 0x1FF, y = o[0];
        if ((o[1] & 3) == 2 || (o[5] >> 4) != 12 || x < 70 || x > 180 || y < 160 || y >= 192) continue;
        n++;
    }
    return n >= 4;
}
/* the rail switch's handle (palette 10, above the arrows): its centre in DS pixels; 0 if not shown.
 * The game's own lesson (train_extra 11 / 35): "Slide the handle left or right to switch it". */
static int train_handle(int *hx, int *hy) {
    int e = touch_engine(), x0 = 999, x1 = -1, y0 = 999, y1 = -1;
    static const u8 k_w[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, k_h[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x = (o[2] | o[3] << 8) & 0x1FF, y = o[0], sh = o[1] >> 6, sz = o[3] >> 6;
        if ((o[1] & 3) == 2 || (o[5] >> 4) != 10 || sh > 2 || x < 60 || x > 200 || y < 120 || y >= 192) continue;
        if (x < x0) x0 = x; if (y < y0) y0 = y;
        if (x + k_w[sh][sz] > x1) x1 = x + k_w[sh][sz]; if (y + k_h[sh][sz] > y1) y1 = y + k_h[sh][sz];
    }
    if (x1 < 0) return 0;
    *hx = (x0 + x1) / 2; *hy = (y0 + (y1 > 191 ? 191 : y1)) / 2 + 8;
    return 1;
}
static struct { int on, whistle, look, has_tgt, rabbit; u64 want; float lx, ly, tx, ty, my, bx, by; u32 tgt; } g_tr;
/* THE CROSSHAIR (Spirit Tracks' train on a controller; asked for 2026-12-22, from a branch's test videos: "left stick to
 * control the pointer and right stick for the camera. Then we can use the dpad for other controls such as the engine box
 * and switching tracks"; he chose a crosshair with light assist and today's buttons). With a controller's prompts the left
 * stick moves a crosshair over the view and Action fires where it is; the D-pad works the gear lever and the track
 * switch. Over a creature the crosshair slows and is drawn onto it (and follows it while the stick rests), and the shot
 * then goes to the creature's own spot (the low spot that hits: train_target). Keyboard and mouse play as before. */
static struct { int on; float x, y; } g_xh;
static u64 g_riding_at;   /* (the last frame the train was ridden: the crosshair is drawn only then) */
static int st_riding_now(void) { return g_riding_at && g_frames - g_riding_at <= 2; }
#define XH_R 18.0f   /* (DS px: how near the crosshair a creature's body must be to count as under it) */
/* Is (x, y) on one of the touch screen's own sprites (the gear lever, whistle cord, Route, Menu, the track
 * switch, ...), within m px? A tap there presses that button, not the creature drawn behind it: a cannon shot
 * at a boar behind the Route button opened the rail map (2026-12-14, PH lesson 34). On the DS a player taps a
 * part of the creature that shows; the port does the same (train_target). */
static int touch_sprite_at(float x, float y, int m) {
    static const u8 k_w[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, k_h[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    int e = touch_engine();
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int mode = o[1] & 3, sh = o[1] >> 6, sz = o[3] >> 6;
        if (mode == 2 || sh > 2 || ((o[1] >> 2) & 3) == 2) continue;   /* (hidden; an OBJ window is no button) */
        int w = k_w[sh][sz], h = k_h[sh][sz];
        if (mode == 3) { w *= 2; h *= 2; }
        int sx = (o[2] | o[3] << 8) & 0x1FF, sy = o[0];
        if (sx >= 256) sx -= 512;
        if (sy >= 192) sy -= 256;
        if (x >= sx - m && x < sx + w + m && y >= sy - m && y < sy + h + m) return 1;
    }
    return 0;
}
static float K_NET_LEAD = 32;   /* (frames ahead of a hopping rabbit the net is thrown; measured on a Forest Realm rabbit: 30-40 caught it on the move, 0-22 only when it stopped, 55 never) */
void assist_st_net_lead(float f) { K_NET_LEAD = f; }
/* What the cannon (or the rabbit net) is for: on the DS a tap on an enemy fires the cannon at it, and a tap on
 * a rabbit throws the net. Here Action fires at the creature nearest the middle of the view (so turning the
 * view with the right stick is aiming), with a marker over it; nothing in view: straight ahead, as before.
 * Creatures: actors whose profile (+0x90) has kind 2 at +0x16 (boars WDBA / WDRD, birds TBRD, bandits, ...;
 * signals, crossings and scenery are kind 8), except the Spirit Train itself (TRSP) and SPID (never seen, never
 * moves); rabbits (RB1T) always, and first; within 36 units of the camera. Measured on a Forest Realm ride: the cannon's ball (CNBL) flies to the tapped spot. */
static const float TR_NEAR = 6.0f;   /* (px of the view a unit of distance counts as) */
static int cannonball_out(void) {   /* a cannonball (CNBL) still flying: the cannon won't fire again until it's gone */
    u32 m = rd32(0x027E0CE4u);
    if (!in_ram(m)) return 0;
    u32 t = rd32(m), e = rd32(m + 4);
    if (!in_ram(t) || e < t || e - t > 4 * 1024) return 0;
    for (u32 q = t; q < e; q += 4) {
        u32 a = rd32(q), pr;
        if (!in_ram(a) || (rd32(a + 0x58) & 1) == 0 || !in_ram(pr = rd32(a + 0x90))) continue;
        if (rd32(pr + 0x20) == FCC('C','N','B','L')) return 1;
    }
    return 0;
}
static int train_target(void) {
    u32 m = rd32(0x027E0CE4u);
    g_tr.has_tgt = 0;
    if (!in_ram(m)) return 0;
    u32 t = rd32(m), e = rd32(m + 4);
    if (!in_ram(t) || e < t || e - t > 4 * 1024) return 0;
    /* the reach is measured from the camera, which rides just behind the train (the Spirit Train's own actor,
     * TRSP, keeps a fixed spot near the origin: not where the train is) */
    float best = 1e9f, c[12], pj[16];
    if (!st_camera(c, pj)) return 0;
    float hx = -(c[9] * c[0] + c[10] * c[1] + c[11] * c[2]), hz = -(c[9] * c[6] + c[10] * c[7] + c[11] * c[8]);
    for (u32 q = t; q < e; q += 4) {
        u32 a = rd32(q);
        if (!in_ram(a)) continue;
        u32 fl = rd32(a + 0x58), pr = rd32(a + 0x90);
        if ((fl & 3) != 3 || !in_ram(pr)) continue;
        u32 fc = rd32(pr + 0x20);
        int rabbit = fc == FCC('R','B','1','T');   /* (a rabbit; RBRT is the realm's rabbit manager, never seen) */
        if (!rabbit && (rd8(pr + 0x16) != 2 || fc == FCC('T','R','S','P') || fc == FCC('S','P','I','D'))) continue;   /* (SPID: unseen, never moves) */
        /* (the Goron Target Range's balloons, PCTG: type 2 (+0x6C) is a Goron's face, which costs points: never aimed at) */
        if (fc == FCC('P','C','T','G') && (rd32(a + 0x6C) & 0xFFFF) == 2) continue;
        /* (its signs, STTG, the same: type 2 is a Goron's face, -30 points; nightly 2 found 10 of a run's 15 penalties
         * there, each after shots at a type-2 sign; types 0 and 1 are the targets) */
        if (fc == FCC('S','T','T','G') && (rd32(a + 0x6C) & 0xFFFF) == 2) continue;
        /* (its standing boards, SPTG, turn round: +0x68 is the turn, 0 showing the target, 0x8000 a Goron's face; aimed at
         * only while the target side is the one turned to the train) */
        if (fc == FCC('S','P','T','G')) { s16 tn = (s16)rd16(a + 0x68); if (tn > 0x3000 || tn < -0x3000) continue; }
        { static char skip[64]; const char *sk = getenv("PH_TRSKIP"); if (sk) { snprintf(skip, sizeof skip, "%s", sk); char f4[5] = {(char)(fc >> 24), (char)(fc >> 16), (char)(fc >> 8), (char)fc, 0}; if (strstr(skip, f4)) continue; } }
        float x = q12(rd32(a + 4)), y = q12(rd32(a + 8)), z = q12(rd32(a + 12)), sx, sy;
        if (y < -1000 || (x - hx) * (x - hx) + (z - hz) * (z - hz) > 36.0f * 36.0f) continue;   /* (in the cannon's reach) */
        /* (the spot tapped: a creature 0.1 above its feet, as PH's sea cannon taps; if a DS button is drawn there, the
         * first other part of its body that is clear of every button; none: it can't be shot from here. The ball flies
         * to where the tap's line meets the ground, so a tap on the body (0.6 up, as before) sent it over the boars:
         * the Forest Realm ride, 7,000 frames, ended with 12 of 32 train quarter-hearts that way and 32 of 32 this way.
         * The Target Range's signs, boards and balloons stand up off their spot and keep 0.6: 1,100 points there
         * against 980) */
        static const float k_low[5] = {0.1f, 0.3f, 0.05f, 0.6f, 1.0f}, k_body[5] = {0.6f, 0.3f, 1.0f, 0.05f, 1.4f};
        int range = fc == FCC('S','T','T','G') || fc == FCC('S','P','T','G') || fc == FCC('P','C','T','G');
        const float *k_up = rabbit || range ? k_body : k_low;
        int ok = 0;
        for (int k = 0; k < 5 && !ok; k++) {
            if (!st_project(x, y + k_up[k], z, &sx, &sy)) continue;
            if (sx < 6 || sx > 250 || sy < 6 || sy > 186) continue;
            ok = !touch_sprite_at(sx, sy, 3);
        }
        if (!ok) continue;
        /* (nearest the middle of the view, and near the train: the ones attacking come first, as PH's sea cannon
         * does. Playtest 2026-12-21: "Canon aiming is a bit rough. Phantom Hourglass had a bit more consistency with
         * hitting hostile targets"; the middle alone chose a boar far up the line over one charging alongside) */
        float mx, my, bx = sx, by = sy;   /* (the marker stays over its body; the crosshair rests on its middle) */
        float mtop = st_project(x, y + 0.6f, z, &mx, &my) && my < sy ? my : sy;
        if (st_project(x, y + (rabbit ? 0.2f : 0.45f), z, &mx, &my)) { bx = mx; by = my; }
        float d;
        if (g_xh.on) {   /* (the crosshair: the creature whose body is nearest it, within reach) */
            float ex = bx - g_xh.x, ey = by - g_xh.y, ey2 = sy - g_xh.y;
            d = ex * ex + (ey * ey < ey2 * ey2 ? ey * ey : ey2 * ey2);
            if (d > XH_R * XH_R) continue;
            if (a == g_tr.tgt) d -= 40;
        } else {
            float dd = sqrtf((x - hx) * (x - hx) + (z - hz) * (z - hz)) * TR_NEAR;
            d = (sx - 128) * (sx - 128) + (sy - 80) * (sy - 80) + dd * dd - (rabbit ? 1e6f : 0);
            if (a == g_tr.tgt) d -= 900;   /* (keep the one marked, unless another is clearly nearer the middle) */
        }
        if (d < best) {
            best = d; g_tr.tgt = a; g_tr.tx = sx; g_tr.ty = sy; g_tr.rabbit = rabbit; g_tr.has_tgt = 1;
            g_tr.my = mtop; g_tr.bx = bx; g_tr.by = by;
        }
    }
    if (!g_tr.has_tgt) g_tr.tgt = 0;
    return g_tr.has_tgt;
}
static void train_frame(const AssistInput *in, const AssistInput *prev, u16 *keys, u16 dn, int *touch, int *tx, int *ty) {
    int up = (dn & 0x40) != 0, down = (dn & 0x80) != 0, left = (dn & 0x20) != 0, right = (dn & 0x10) != 0;
    /* the train's own keys and buttons (Settings > Controls > Train keys / Train buttons), when bound */
    up |= in->tr_fast && !prev->tr_fast; down |= in->tr_slow && !prev->tr_slow;
    left |= in->tr_left && !prev->tr_left; right |= in->tr_right && !prev->tr_right;
    static int sdir;
    int pad = dialogue_scheme() != DLG_KBM;   /* (a controller's prompts: the crosshair) */
    if (pad && !g_xh.on) { g_xh.on = 1; g_xh.x = 128; g_xh.y = 80; }
    if (!pad) g_xh.on = 0;
    if (g_xh.on) {   /* the left stick moves the crosshair (the D-pad is the lever and the switch) */
        extern int g_aim_speed; float k = g_aim_speed == 0 ? 0.6f : g_aim_speed == 2 ? 1.6f : 1.0f;
        float m = sqrtf(in->walk_x * in->walk_x + in->walk_y * in->walk_y);
        int over = train_target();
        if (m > 0.15f) {
            float t = (m - 0.15f) / 0.85f; if (t > 1) t = 1;
            float v = 4.2f * k * t * t * (over ? 0.5f : 1.0f);   /* (eased: fine aim with a light tilt; slower over a creature) */
            g_xh.x += in->walk_x / m * v; g_xh.y += in->walk_y / m * v;
        }
        if (over && m < 0.5f) {   /* (drawn onto the creature, and kept on it as it moves, while the stick rests) */
            float p = m < 0.15f ? 0.25f : 0.10f;
            g_xh.x += (g_tr.bx - g_xh.x) * p; g_xh.y += (g_tr.by - g_xh.y) * p;
        }
        if (g_xh.x < 8) g_xh.x = 8; if (g_xh.x > 248) g_xh.x = 248; if (g_xh.y < 8) g_xh.y = 8; if (g_xh.y > 176) g_xh.y = 176;
        sdir = 0;
    } else {
        int sd = in->walk_y < -0.6f ? 1 : in->walk_y > 0.6f ? 2 : in->walk_x < -0.6f ? 3 : in->walk_x > 0.6f ? 4 : 0;
        if (sd && sd != sdir) { up |= sd == 1; down |= sd == 2; left |= sd == 3; right |= sd == 4; }
        sdir = sd;
    }
    *keys |= 0xF0;   /* (the D-pad drives the train here) */
    g_lh = assist_st_left_handed();
    if (g_nscript) return;
    int n = train_notch();
    if ((up || down) && n >= 0) {   /* the lever: one notch */
        int to = n + (down ? 1 : -1);
        if (to >= 0 && to <= 3) {
            float y0 = k_notch_y[n] + 16.0f, y1 = k_notch_y[to] + 16.0f;
            float lx = MX(242);
            /* (the pen comes up first: looking round holds it down on the view, and a stroke that went on from there
             * was the camera's drag, never the lever. Playtest: "When the train goes into reverse, it gets stuck";
             * the right stick held to look back, even tilted 0.4, kept the lever where it was) */
            g_tr.look = 0; pen_up_first(); push(1, lx, y0, 3);
            for (int k = 1; k <= 8; k++) push(1, lx, y0 + (y1 - y0) * k / 8.0f, 1);
            push(1, lx, y1, 3); push(0, lx, y1, 3);
        }
        return;
    }
    int hx, hy;
    if ((left || right) && train_switch_up() && train_handle(&hx, &hy)) {   /* the switch: slide its handle that way */
        float d = left ? -44.0f : 44.0f;
        g_tr.look = 0; pen_up_first(); push(1, (float)hx, (float)hy, 3);
        for (int k = 1; k <= 8; k++) push(1, hx + d * k / 8.0f, (float)hy, 1);
        push(1, hx + d, (float)hy, 3); push(0, hx + d, (float)hy, 3);
        return;
    }
    if (in->roll || in->tr_whistle) {   /* the whistle: the cord pulled down while B (or the train's whistle key) is held */
        /* (pulled to y 100: the cord's pull, _38_58 +0x33C, is 8 of 8 from y 90; the old 66 gave 5, half a whistle) */
        if (!g_tr.whistle) { g_tr.whistle = 1; g_tr.look = 0; pen_up_first(); push(1, MX(237), 24, 2); for (int k = 1; k <= 6; k++) push(1, MX(237), 24 + k * 12.7f, 1); }
        else { *touch = 1; *tx = (int)MX(237); *ty = 100; }
        return;
    }
    if (g_tr.whistle) { g_tr.whistle = 0; script_clear(); push(0, MX(237), 100, 3); return; }
    /* (a press while a ball is still flying is kept, up to 50 frames, and fired the moment the cannon is ready: the DS
     * cannon takes no second shot while its ball flies, and every other press was lost) */
    /* (kept until a frame, not counted down here: this runs only while riding, so a count could outlast a station stop
     * or the rail map and fire minutes later; review 2026-12-21. Riding stopping clears it too) */
    if ((in->action && !prev->action) || (in->tr_cannon && !prev->tr_cannon)) g_tr.want = g_frames + 50;
    if (g_tr.want && g_frames > g_tr.want) g_tr.want = 0;
    if (g_tr.want && (!cannonball_out() || (train_target() && g_tr.rabbit))) {   /* the cannon (or the net): at the marked creature, else ahead */
        g_tr.want = 0;
        float rx, ry;   /* (a rabbit is small: tapped on its body, not where the marker points above it) */
        if (g_xh.on && !train_target()) {   /* (the crosshair over no creature: where it is, if that isn't one of the DS's buttons) */
            static const signed char k_off[9][2] = {{0, 0}, {0, -6}, {-6, 0}, {6, 0}, {0, 6}, {0, -12}, {-12, 0}, {12, 0}, {0, 12}};
            for (int k = 0; k < 9; k++) {
                float fx = g_xh.x + k_off[k][0], fy = g_xh.y + k_off[k][1];
                if (fx >= 6 && fx <= 250 && fy >= 6 && fy <= 186 && !touch_sprite_at(fx, fy, 3)) { tap(fx, fy); break; }
            }
            return;
        }
        if (train_target()) {
            u32 a = g_tr.tgt;
            if (g_tr.rabbit && st_project(q12(rd32(a + 4)), q12(rd32(a + 8)) + 0.2f, q12(rd32(a + 12)), &rx, &ry) && !touch_sprite_at(rx, ry, 3)) tap(rx, ry);
            else tap(g_tr.tx, g_tr.ty);
        } else tap(128, 80);
        return;
    }
    if (in->menu && !prev->menu) { tap(MX(225), 181); return; }      /* the Menu button */
    if ((in->item && !prev->item) || (in->tr_route && !prev->tr_route)) { tap(MX(15), 181); return; }   /* Route: the rail map, to draw a new route */
    float cm = sqrtf(in->cam_x * in->cam_x + in->cam_y * in->cam_y);
    if (cm > 0.25f) {   /* look round: a drag from the middle of the view */
        if (!g_tr.look) { g_tr.look = 1; g_tr.lx = 128; g_tr.ly = 96; script_clear(); push(1, 128, 96, 2); return; }
        g_tr.lx += in->cam_x * 3.0f; g_tr.ly += in->cam_y * 2.0f;
        {   float lo = g_lh ? 45 : 40, hi = g_lh ? 215 : 210;   /* (clear of the lever's side) */
            if (g_tr.lx < lo) g_tr.lx = lo; if (g_tr.lx > hi) g_tr.lx = hi; } if (g_tr.ly < 30) g_tr.ly = 30; if (g_tr.ly > 150) g_tr.ly = 150;
        *touch = 1; *tx = (int)g_tr.lx; *ty = (int)g_tr.ly;
        return;
    }
    if (g_tr.look) { g_tr.look = 0; script_clear(); push(0, g_tr.lx, g_tr.ly, 2); }
}


/* ------------------------------------------------------------- items
 * The item button (RB / E) uses the equipped item the way the stylus does, with DS R held
 * (R readies the item, as tapping its icon does):
 *  - a short press uses it ahead of Link at once;
 *  - held, it aims: a reticle starts ahead of him and the stick moves it (he stands still).
 *    The boomerang and the Sand Wand draw their path: the pen goes down on Link and follows
 *    the reticle, so the path is the way the reticle went; letting go sends it. The whip,
 *    the bow, bombs and the whirlwind are pointed: letting go taps where the reticle is.
 * The equipped item: ItemManager (*027E0CE0 +0x2C) +0 (decomp ItemFlag: 0 whirlwind,
 * 1 boomerang, 2 whip, 3 bow, 4 bombs, 5 Sand Wand). */
static struct { int on, frames, path, rhold, down, item, blow; float rx, ry; } g_aim;
static int st_equipped(void) {
    u32 m = rd32(ST_PLAYERS);
    if (!in_ram(m)) return -1;
    u32 im = rd32(m + 0x2C);
    return in_ram(im) ? (s32)rd32(im) : -1;
}
static int item_frame(const AssistInput *in, const AssistInput *prev, u16 *keys, int *touch, int *tx, int *ty) {
    if (g_aim.rhold > 0) { g_aim.rhold--; *keys &= (u16)~(1u << 8); }
    if (g_aim.blow > 0 && g_nscript == 0) { extern int g_assist_mic; g_aim.blow--; g_assist_mic = 1; }
    if (in->item && !prev->item && !g_aim.on && g_nscript == 0) {
        int it = st_equipped();
        if (it < 0 || it > 5) return 0;
        g_aim.on = 1; g_aim.frames = 0; g_aim.down = 0; g_aim.item = it;
        g_aim.path = it == 1 || it == 5;
        g_aim.rx = g_lsx + g_fx * 48; g_aim.ry = g_lsy + g_fy * 48;
    }
    if (!g_aim.on) return 0;
    *keys &= (u16)~(1u << 8);   /* R: the item is ready */
    if (in->item) {
        g_aim.frames++;
        float m = sqrtf(in->walk_x * in->walk_x + in->walk_y * in->walk_y);
        if (m > 0.2f) {   /* (Settings > Gameplay > Aim speed: slow 0.6, normal 1, fast 1.6 times) */
            extern int g_aim_speed; float k = g_aim_speed == 0 ? 0.6f : g_aim_speed == 2 ? 1.6f : 1.0f;
            g_aim.rx += in->walk_x * 3.0f * k; g_aim.ry += in->walk_y * 3.0f * k;
        }
        if (g_aim.rx < 4) g_aim.rx = 4; if (g_aim.rx > 251) g_aim.rx = 251; if (g_aim.ry < 4) g_aim.ry = 4; if (g_aim.ry > 187) g_aim.ry = 187;
        if (g_aim.path && g_aim.frames >= 12) {   /* the pen on Link, then along the reticle's way */
            /* (the boomerang's path starts on Link; the Sand Wand's sand rises where the pen goes, so its line
             * starts where the reticle does, ahead of him) */
            if (!g_aim.down) { g_aim.down = 1; *touch = 1; *tx = (int)(g_aim.item == 5 ? g_aim.rx : g_lsx); *ty = (int)(g_aim.item == 5 ? g_aim.ry : g_lsy); }
            else { *touch = 1; *tx = (int)g_aim.rx; *ty = (int)g_aim.ry; }
        }
        return 1;
    }
    /* let go */
    int quick = g_aim.frames < 12;
    g_aim.on = 0;
    script_clear();
    if (g_aim.item == 5 && quick) { push(1, g_aim.rx, g_aim.ry, 4); push(0, g_aim.rx, g_aim.ry, 3); }   /* (the Sand Wand: sand raised ahead) */
    else if (g_aim.path && quick) {   /* a straight path ahead */
        float x0 = g_lsx, y0 = g_lsy, x1 = g_lsx + g_fx * 64, y1 = g_lsy + g_fy * 64;
        push(1, x0, y0, 2);
        for (int k = 1; k <= 8; k++) push(1, x0 + (x1 - x0) * k / 8, y0 + (y1 - y0) * k / 8, 1);
        push(0, x1, y1, 3);
    } else if (g_aim.path) push(0, g_aim.rx, g_aim.ry, 3);   /* (the path is drawn: lift the pen) */
    else {
        /* (the bow is drawn while the pen is down and fires as it lifts: a 4-frame tap never fires; 10 does) */
        push(1, g_aim.rx, g_aim.ry, g_aim.item == 3 ? 10 : 4); push(0, g_aim.rx, g_aim.ry, 3);
    }
    g_aim.rhold = g_nscript + 4;
    if (g_aim.item == 0) { g_aim.rhold += 50; g_aim.blow = 50; }   /* the whirlwind: pointed, then a good long puff */
    *keys &= (u16)~(1u << 8);
    return 1;
}
int assist_st_aim_locked(void) { return g_xh.on && st_riding_now() && g_tr.has_tgt; }   /* (the crosshair is on a creature) */
int assist_st_aim(float *x, float *y, int *path) {
    if (g_xh.on && st_riding_now()) { *x = g_xh.x; *y = g_xh.y; *path = 0; return 1; }   /* (the train's crosshair) */
    if (!g_aim.on || g_aim.frames < 12) return 0;
    *x = g_aim.rx; *y = g_aim.ry; *path = g_aim.path;
    return 1;
}

/* ------------------------------------------------------------- per frame */
/* ------------------------------------------------------------- what Action does (field)
 * As in Phantom Hourglass (assist.c choose_target): one list of things Action acts on, the
 * best one in the direction the player steers (the stick, else the way Link faces), held while
 * it stays reasonable so the prompt doesn't flicker between neighbours. Action taps it (the
 * game walks Link over and talks / reads / lifts / opens, as for a tap with the stylus), and
 * a prompt ("[A] Speak") stands over it (single.c draw_prompt).
 *   people: actors built on ActorCharacter (its talk part at +0x12C has the vtable
 *     ActorCharacter_12C: Rev 0 021131e4, Rev 1 02113324), Zelda's spirit (ZLSL, when shown);
 *     the mailbox (POST) is checked;
 *   map objects (ID at profile +0x10, base ID +0x14): signs KNBN (read), stamp stations SPTB,
 *     rocks STNE and pots TSUB (lift; once set down they are actors NSTN / NTUB, and cuccos KOKO),
 *     treasure chests (base ID TRES / TRLS, states 2-3: closed). Carrying (an actor marked grabbed):
 *     "Throw" over Link, Action throws the way the stick points. */
#define ST_ACTOR_MGR  0x027E0CE4u   /* gpActorManager: +0 table, +4 its end */
#define ST_MAPOBJ_MGR 0x027E0CE8u   /* gpMapObjManager: +0 table, +4 its end */
enum { SV_NONE, SV_SPEAK, SV_READ, SV_LIFT, SV_OPEN, SV_CHECK, SV_STAMP, SV_THROW, SV_RIDE, SV_GRAB, SV_RING };
static const char *const k_sverb[] = {"", "Speak", "Read", "Lift", "Open", "Check", "Stamp", "Throw", "Ride", "Grab", "Grab"};
typedef struct { int verb; u32 ref; float x, y, z, head, tap_h; } SCand;
static SCand g_st_tgt; static int g_st_tgt_frames;
static float g_st_prompt_x, g_st_prompt_y; static const char *g_st_prompt_verb;
static float sverb_reach(int v) { return v == SV_SPEAK ? 3.2f : v == SV_READ || v == SV_STAMP || v == SV_GRAB || v == SV_RING ? 2.4f : v == SV_CHECK ? 2.6f : 2.0f; }
static u32 st_actor_char_vt(void) { return g_gen_rom_version ? 0x02113324u : 0x021131E4u; }
static int st_actor_verb(u32 a, float *head, float *tap_h) {
    u32 fl = rd32(a + 0x58), prof = rd32(a + 0x90);
    if ((fl & 3) != 3 || !in_ram(prof)) return SV_NONE;   /* (alive and shown) */
    u32 id = rd32(prof + 0x20);
    *head = 1.55f; *tap_h = 0.7f;
    if (fl & 0x100) return SV_NONE;   /* (grabbed: what Link carries) */
    if (id == FCC('P', 'O', 'S', 'T')) { *head = 1.2f; *tap_h = 0.5f; return SV_CHECK; }
    if (id == FCC('N', 'S', 'T', 'N') || id == FCC('N', 'T', 'U', 'B')) { *head = 1.0f; *tap_h = 0.4f; return SV_LIFT; }   /* (a rock / pot set down) */
    if (id == FCC('K', 'O', 'K', 'O')) { *head = 0.9f; *tap_h = 0.3f; return SV_LIFT; }   /* cuccos */
    if (id == FCC('Z', 'L', 'S', 'L')) { *head = 1.7f; *tap_h = 0.9f; return SV_SPEAK; }   /* (Zelda's spirit, beside Link) */
    if (id == FCC('P', 'S', 'B', 'K')) { *head = 1.3f; *tap_h = 0.5f; return SV_GRAB; }   /* blocks to push (1x1) */
    if (id == FCC('P', 'B', 'K', '2')) { *head = 2.3f; *tap_h = 1.0f; return SV_GRAB; }   /* (2x2) */
    if (rd32(a + 0x12C) == st_actor_char_vt()) return SV_SPEAK;
    return SV_NONE;
}
static int st_obj_verb(u32 o, float *head, float *tap_h) {
    u32 prof = rd32(o + 0x3C), fl = rd16(o + 0x1C);
    if (!(fl & 1) || !in_ram(prof)) return SV_NONE;
    u32 id = rd32(prof + 0x10), base = rd32(prof + 0x14);
    int st = (s16)rd16(o + 0x16);
    *tap_h = 0.4f;
    if (id == FCC('K', 'N', 'B', 'N')) { *head = 1.35f; return SV_READ; }
    if (id == FCC('S', 'P', 'T', 'B')) { *head = 1.35f; return SV_STAMP; }
    if (id == FCC('S', 'T', 'N', 'E') && st == 0) { *head = 1.0f; return SV_LIFT; }
    if (id == FCC('T', 'S', 'U', 'B') && st == 0) { *head = 0.9f; return SV_LIFT; }
    /* treasure chests (TRES and its kinds by their base ID; TRLS too): openable in states 2 and 3,
     * 8 is opened (MapObjectChestBase::func_ov031_021037d0) */
    /* Crested Doors (DOPA; Tower floor 10, the Ocean Temple): examined, they ask for a symbol to be drawn (touch UI 7);
     * its own state at +0x50 is 0 while closed (4 open; MapObjectUnkDOPA func_ov033_0211a1ac) */
    if (id == FCC('D', 'O', 'P', 'A') && rd32(o + 0x50) == 0) { *head = 2.4f; *tap_h = 1.2f; return SV_CHECK; }
    /* the Tower's two-ringed doors (DRTW, a half each; floor 1 by the stairs): on the DS a tap on a ring and Link takes hold
     * of it (+0x16: 0 free, 1 held); once Zelda holds the other half's (a line from her swirl to it) both push the door
     * open (2, 3). Measured with a player's save state (2026-12-15): a tap on the half's own spot 0.7 up reaches its ring */
    if (id == FCC('D', 'R', 'T', 'W') && st == 0) { *head = 1.25f; *tap_h = 0.7f; return SV_RING; }
    if ((id == FCC('T', 'R', 'E', 'S') || base == FCC('T', 'R', 'E', 'S') || id == FCC('T', 'R', 'L', 'S') || base == FCC('T', 'R', 'L', 'S')) &&
        (st == 2 || st == 3)) { *head = 1.15f; *tap_h = 0.5f; return SV_OPEN; }
    return SV_NONE;
}
/* ------------------------------------------------------------- pushing blocks
 * On the DS (dungeon 156): "Tap a block to grab it, then tap the arrow icon to push or pull it around." Link
 * walks to a tapped block (PSBK 1x1, PBK2 2x2 actors) and holds it; round octagonal arrow icons appear on the
 * touch screen on the sides it can go (up / down: push or pull along the way he faces; measured on Tower floor
 * 18, d_main room 17); a tap on one moves the block a square (held, it goes on); a tap anywhere else lets go.
 * Here: Action on a block ("Grab") taps it; while the arrows are up the stick taps the arrow the way it points
 * (again each time the arrows come back, so a held stick keeps the block going), Action / roll / the sword let
 * go: a tap on the ground just beside him (he takes a step there); the DS's B hides the arrows but leaves him
 * holding on, unable to walk.
 * The arrows: sprite groups on the touch screen, about 24-40 px square, within 110 px of Link, that were not
 * there before the grab. */
static struct { int on, x0, tool, line, drawing, ui; float x, y, lx, ly; } g_mp;   /* the map view's pen (and a Crested Door's) */
/* a Crested Door (DOPA) is waiting for its symbol: its own state 3 (5 checks the drawing, 7 opens, 0 closed) */
static int st_crest_waiting(void) {
    u32 m = rd32(0x027E0CE8u);
    if (!in_ram(m)) return 0;
    u32 t0 = rd32(m), t1 = rd32(m + 4);
    for (u32 q = t0; in_ram(q) && q < t1 && q < t0 + 4 * 1024; q += 4) {
        u32 o = rd32(q), pr = in_ram(o) ? rd32(o + 0x3C) : 0;
        if (in_ram(pr) && rd32(pr + 0x10) == FCC('D', 'O', 'P', 'A') && rd32(o + 0x50) == 3) return 1;
    }
    return 0;
}
int assist_st_pen(float *x, float *y, int *drawing, int *line, float *lx, float *ly) {
    if (!g_mp.on || g_nav == 0 || g_msg_box || (g_mp.ui == 7 && !st_crest_waiting())) return 0;   /* (not over a message, nor while the door opens) */
    *x = g_mp.x; *y = g_mp.y; *drawing = g_mp.drawing; *line = g_mp.line; *lx = g_mp.lx; *ly = g_mp.ly;
    return g_mp.ui == 7 ? 3 : 1;   /* (3: a surface to draw a symbol on, single.c draw_surface_pen) */
}
int assist_st_draw_scene(void) { return g_mp.on && g_mp.ui == 7 ? 1 : 0; }
static struct { int on, gone, seen, n, nb, cool, relb, rtry, rnext; u32 ref; float ax[6], ay[6]; u32 base[128]; } g_blk;
static void blk_snapshot(void) {   /* the touch screen's sprites before the grab (the arrows are the new ones) */
    int e = touch_engine(); g_blk.nb = 0;   /* (by place and tile: the game rebuilds the sprite list every frame) */
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) != 2) g_blk.base[g_blk.nb++] = (u32)o[0] | (u32)(o[2] | (o[3] & 1) << 8) << 8 | (u32)(o[4] | (o[5] & 3) << 8) << 17;
    }
}
static int blk_known(const u8 *o) {
    u32 k = (u32)o[0] | (u32)(o[2] | (o[3] & 1) << 8) << 8 | (u32)(o[4] | (o[5] & 3) << 8) << 17;
    for (int j = 0; j < g_blk.nb; j++) if (g_blk.base[j] == k) return 1;
    return 0;
}
static int blk_arrows(void) {
    int e = touch_engine(); Rect r[128]; int nr = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2 || blk_known(o)) continue;
        int x0, y0, x1, y1;
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        r[nr++] = (Rect){(s16)(x + x0), (s16)(y + y0), (s16)(x + x1), (s16)(y + y1)};
    }
    for (int again = 1; again; ) {   /* (pieces that touch are one icon) */
        again = 0;
        for (int i = 0; i < nr; i++) for (int j = i + 1; j < nr; j++)
            if (r[i].x0 <= r[j].x1 + 2 && r[j].x0 <= r[i].x1 + 2 && r[i].y0 <= r[j].y1 + 2 && r[j].y0 <= r[i].y1 + 2) {
                if (r[j].x0 < r[i].x0) r[i].x0 = r[j].x0; if (r[j].y0 < r[i].y0) r[i].y0 = r[j].y0;
                if (r[j].x1 > r[i].x1) r[i].x1 = r[j].x1; if (r[j].y1 > r[i].y1) r[i].y1 = r[j].y1;
                r[j] = r[--nr]; again = 1; j--;
            }
    }
    g_blk.n = 0;
    for (int i = 0; i < nr && g_blk.n < 6; i++) {
        int w = r[i].x1 - r[i].x0, h = r[i].y1 - r[i].y0;
        float cx = (r[i].x0 + r[i].x1) * 0.5f, cy = (r[i].y0 + r[i].y1) * 0.5f;
        if (w < 20 || h < 20 || w > 44 || h > 44) continue;
        if ((cx - g_lsx) * (cx - g_lsx) + (cy - g_lsy) * (cy - g_lsy) > 110.0f * 110.0f) continue;
        g_blk.ax[g_blk.n] = cx; g_blk.ay[g_blk.n] = cy; g_blk.n++;
    }
    return g_blk.n;
}
/* is the floor square around (x, z) taken by a fixed block (BLCK) or a pushable one (PSBK 1x1, PBK2 2x2; a touch on
 * one walks Link to it to grab it)? Measured on Tower floor 18: blocks sit on squares centred on .5 */
static int blk_square_taken(float x, float y, float z) {
    for (int k = 0; k < 2; k++) {
        u32 m = rd32(k ? ST_MAPOBJ_MGR : ST_ACTOR_MGR);
        if (!in_ram(m)) continue;
        u32 t0 = rd32(m), t1 = rd32(m + 4);
        for (u32 p = t0; in_ram(p) && p < t1 && p < t0 + 4096; p += 4) {
            u32 a = rd32(p), pr = in_ram(a) ? rd32(a + (k ? 0x3C : 0x90)) : 0;
            if (!in_ram(pr)) continue;
            u32 id = rd32(pr + (k ? 0x10 : 0x20));
            float h = id == FCC('P', 'B', 'K', '2') ? 1.0f : 0.5f;
            if (k ? id != FCC('B', 'L', 'C', 'K') : (id != FCC('P', 'S', 'B', 'K') && id != FCC('P', 'B', 'K', '2'))) continue;
            float bx = q12(rd32(a + 4)), by = q12(rd32(a + 8)), bz = q12(rd32(a + 12));
            if (fabsf(bx - x) < h && fabsf(bz - z) < h && fabsf(by - y) < 1.0f) return 1;
        }
    }
    return 0;
}
/* the k-th spot to let go from (k is moved past spots that can't be used). First the free squares beside Link's own:
 * the one away from the block, then those to either side (never the block's own way). Then, should none of those
 * let go (a wall of the room, a pit), spots round him on the screen, 32 px then 52, away from the block first. Never
 * within 20 px of an arrow or of the block, on one of the screen's buttons or off the screen. 0: none left */
static int blk_release_spot(int *k, float *x, float *y) {
    static const float turn[8] = {0, 90, -90, 45, -45, 135, -135, 180};
    float lx, ly, lz, la, mx = 0, my = 0, bx = 0, bz = 0;
    int lw = link_world(&lx, &ly, &lz, &la), hb = lw && in_ram(g_blk.ref);
    if (hb) { bx = q12(rd32(g_blk.ref + 4)); bz = q12(rd32(g_blk.ref + 12)); }
    if (hb && st_project(bx, ly + 0.5f, bz, &mx, &my)) ;
    else if (g_blk.n) { for (int i = 0; i < g_blk.n; i++) { mx += g_blk.ax[i]; my += g_blk.ay[i]; } mx /= g_blk.n; my /= g_blk.n; }
    else { mx = g_lsx + 30; my = g_lsy; }
    for (; *k < 19; (*k)++) {
        float sx, sy;
        if (*k < 3) {   /* the squares beside his */
            if (!hb) continue;
            float cx = floorf(lx) + 0.5f, cz = floorf(lz) + 0.5f, dx = cx - bx, dz = cz - bz, ax, az;
            if (fabsf(dx) >= fabsf(dz)) { ax = dx > 0 ? 1 : -1; az = 0; } else { ax = 0; az = dz > 0 ? 1 : -1; }
            float ux = *k == 0 ? ax : *k == 1 ? az : -az, uz = *k == 0 ? az : *k == 1 ? ax : -ax;
            if (blk_square_taken(cx + ux, ly, cz + uz) || !st_project(cx + ux, ly, cz + uz, &sx, &sy)) continue;
        } else {
            float bxs = g_lsx - mx, bys = g_lsy - my, a0 = bxs * bxs + bys * bys > 1 ? atan2f(bys, bxs) : 1.5708f;
            int j = *k - 3; float a = a0 + turn[j & 7] * 3.14159265f / 180, d = j < 8 ? 32 : 52;
            sx = g_lsx + cosf(a) * d; sy = g_lsy + 4 + sinf(a) * d;
        }
        if (sx < 8 || sx > 247 || sy < 8 || sy > 183 || touch_sprite_at(sx, sy, 2)) continue;
        int bad = (sx - mx) * (sx - mx) + (sy - my) * (sy - my) < 20 * 20;
        for (int i = 0; i < g_blk.n && !bad; i++) bad = (sx - g_blk.ax[i]) * (sx - g_blk.ax[i]) + (sy - g_blk.ay[i]) * (sy - g_blk.ay[i]) < 20 * 20;
        if (bad) continue;
        *x = sx; *y = sy; (*k)++;
        return 1;
    }
    return 0;
}
/* while holding a block: returns 1 when it took the input */
static int blk_frame(const AssistInput *in, const AssistInput *prev, u16 *keys, int *touch, int *tx, int *ty) {
    if (getenv("PH_BLKLOG") && (g_blk.on || g_blk.relb)) fprintf(stderr, "[blk] f%llu on %d relb %d seen %d n %d keys %04x\n", (unsigned long long)g_frames, g_blk.on, g_blk.relb, g_blk.seen, g_blk.n, *keys);
    if (!g_blk.on) return 0;
    if (g_blk.relb > 0) {   /* letting go: as on the DS, the stylus held on the ground beside him, so he steps off the
                             * block. Measured on a Tower floor 2 save (2026-12-15): 12 frames of touch 30-60 px below
                             * Link let go and he walked; a touch on a wall beside him (or anywhere he can't walk) leaves
                             * him holding, and one on an arrow moves the block (a playtest: "if the player presses B
                             * thinking they are releasing the block, Link will instead move the block again"). The DS's
                             * B only hides the arrows and leaves him unable to walk. So: spots round him away from the
                             * block and its arrows, tried in turn until the arrows are gone */
        int up = blk_arrows();
        /* (gone after a touch: he stepped off; gone without one: the block slides, and they come back unless it was the
         * last of the hold) */
        if (!up && ++g_blk.gone > ((g_blk.rtry && g_nscript == 0) ? 4 : 40)) { g_blk.on = 0; g_blk.relb = 0; return 1; }
        if (up) g_blk.gone = 0;
        if (++g_blk.relb > 240) { g_blk.on = 0; g_blk.relb = 0; return 1; }
        (void)keys;
        if (up && g_nscript == 0 && g_blk.relb >= g_blk.rnext) {   /* (not while the block slides: the arrows are gone then) */
            float x = -1, y = -1;
            if (blk_release_spot(&g_blk.rtry, &x, &y)) { pen_up_first(); push(1, x, y, 12); push(0, x, y, 3); }
            if (getenv("PH_BLKLOG")) fprintf(stderr, "[blk] let go: try %d at %.0f,%.0f (Link %.0f,%.0f, arrows %d)\n", g_blk.rtry, x, y, g_lsx, g_lsy, g_blk.n);
            g_blk.rnext = g_blk.relb + 20;
        }
        return 1;
    }
    if (blk_arrows()) { g_blk.seen = 1; g_blk.gone = 0; }
    else if (++g_blk.gone > (g_blk.seen ? 20 : 75)) { g_blk.on = 0; return 0; }   /* (let go, or the walk to it failed) */
    if (!g_blk.seen) return 0;   /* (still walking to it: the stick is his) */
    if ((in->action && !prev->action) || (in->roll && !prev->roll) || (in->slash && !prev->slash)) {
        g_blk.relb = 1; g_blk.gone = 0; g_blk.rtry = 0; g_blk.rnext = 0; g_blk.cool = 0; return 1;   /* let go */
    }
    float m = sqrtf(in->walk_x * in->walk_x + in->walk_y * in->walk_y);
    if (m > 0.45f && g_blk.n && g_nscript == 0) {
        float ux = in->walk_x / m, uy = in->walk_y / m, best = 0.6f; int k = -1;
        for (int i = 0; i < g_blk.n; i++) {
            float vx = g_blk.ax[i] - g_lsx, vy = g_blk.ay[i] - g_lsy, vm = sqrtf(vx * vx + vy * vy);
            float c = vm > 1 ? (vx * ux + vy * uy) / vm : 0;
            if (c > best) { best = c; k = i; }
        }
        /* a tap on that arrow moves the block a square; while the stick stays there, the next tap comes once
         * the arrows are back (they go while the block moves) */
        if (k >= 0 && g_blk.cool <= 0) { push(1, g_blk.ax[k], g_blk.ay[k], 5); push(0, g_blk.ax[k], g_blk.ay[k], 3); g_blk.cool = 14; }
    }
    if (g_blk.cool > 0 && g_blk.n) g_blk.cool--;
    return 1;
}
static int zelda_ride(float px, float py, float pz, SCand *c);
static void st_choose_target(float px, float py, float pz, float sdx, float sdy) {   /* sdx, sdy: the way on the touch screen */
    SCand best = {0}; float best_s = 1e9f;
    for (int k = 0; k < 2; k++) {
        u32 m = rd32(k ? ST_MAPOBJ_MGR : ST_ACTOR_MGR);
        if (!in_ram(m)) continue;
        u32 t0 = rd32(m), t1 = rd32(m + 4);
        for (u32 p = t0; in_ram(p) && p < t1 && p < t0 + 4 * 1024; p += 4) {
            u32 a = rd32(p);
            if (!in_ram(a)) continue;
            SCand c = {0}; c.ref = a;
            c.verb = k ? st_obj_verb(a, &c.head, &c.tap_h) : st_actor_verb(a, &c.head, &c.tap_h);
            if (!c.verb) continue;
            c.x = q12(rd32(a + 4)); c.y = q12(rd32(a + 8)); c.z = q12(rd32(a + 12));
            if (fabsf(c.y - py) > 2.0f) continue;   /* another floor */
            float ox = c.x - px, oz = c.z - pz, d = sqrtf(ox * ox + oz * oz);
            if (d > sverb_reach(c.verb)) continue;
            float sx, sy;   /* (the direction as the player sees it: on the screen, from Link) */
            if (!st_project(c.x, c.y + 0.45f, c.z, &sx, &sy)) continue;
            float vx = sx - g_lsx, vy = sy - g_lsy, vm = sqrtf(vx * vx + vy * vy);
            float cosang = vm > 2 ? (vx * sdx + vy * sdy) / vm : 1;
            if (cosang < 0.25f && d > 0.9f) continue;   /* behind / beside (unless touching) */
            float sc = d * (1.7f - cosang);
            if (!k && rd32(rd32(a + 0x90) + 0x20) == FCC('Z', 'L', 'S', 'L')) sc += 3.0f;   /* (Zelda walks at Link's side: anything else in reach first) */
            if (g_st_tgt.verb && g_st_tgt.ref == a) sc *= 0.7f;
            if (sc < best_s) { best_s = sc; best = c; }
        }
    }
    {   /* Zelda in a Phantom, below Link's ledge: tapping her shield jumps aboard (tower 34) */
        SCand c = {0};
        if (zelda_ride(px, py, pz, &c)) {
            float sx, sy;
            if (st_project(c.x, c.y + 1.0f, c.z, &sx, &sy)) {
                float vx = sx - g_lsx, vy = sy - g_lsy, vm = sqrtf(vx * vx + vy * vy);
                float cosang = vm > 2 ? (vx * sdx + vy * sdy) / vm : 1;
                float ox = c.x - px, oz = c.z - pz, d = sqrtf(ox * ox + oz * oz), sc = d * (1.7f - cosang);
                if (g_st_tgt.verb && g_st_tgt.ref == c.ref) sc *= 0.7f;
                if (cosang >= 0.25f || d <= 0.9f) if (sc < best_s) { best_s = sc; best = c; }
            }
        }
    }
    if (best.verb && g_st_tgt.ref == best.ref) g_st_tgt_frames++; else g_st_tgt_frames = 0;
    g_st_tgt = best;
}
/* Link isn't the player's to move (talk, a sign, a cutscene): no prompt. His touch control runs
 * its no-stylus branch every frame he can be moved (hle_st_no_touch); in a message it doesn't. */
static int st_talking(void) { return g_frames - g_ctl_frame > 4; }   /* (the game runs at 30 Hz: every other frame) */
/* Action on the prompt's thing: tapped now if Link stands; if the stick was walking him, he stops first and the tap
 * comes ACT_GAP frames later, aimed where the thing is on the screen then (the camera trails a running Link and
 * catches up as he stops: a spot worked out at the press missed the rock after a long run, every time) */
static void act_commit(float x, float y, float z) {
    g_act.on = 1; g_act.throw_ = 0; g_act.verb = g_st_tgt.verb; g_act.ref = g_st_tgt.ref; g_act.until = g_frames + 90 + ACT_GAP;
    g_act.x = x; g_act.y = y; g_act.z = z; g_act.wait = 0;
    float sx, sy;
    if (g_walk_frames_recent()) { script_clear(); g_act.wait = ACT_GAP; }
    else if (st_project(x, y, z, &sx, &sy)) tap(sx, sy);
}
/* a throw: the farther the tap, the farther it goes, up to the DS's own limit (measured on Aboda's rock: 1.22 units
 * for a 48 px tap sideways, 1.50 from 64 px on; 1.51 from 48 px upward, the camera's tilt), so 80 px the way (ux, uy),
 * stepped back toward Link while the spot is off the screen or on one of its buttons */
static void throw_tap(float ux, float uy) {
    float d = 80;
    while (d > 24 && (g_lsx + ux * d < 8 || g_lsx + ux * d > 247 || g_lsy + uy * d < 8 || g_lsy + uy * d > 183 ||
                      touch_sprite_at(g_lsx + ux * d, g_lsy + uy * d, 2))) d -= 8;
    tap(g_lsx + ux * d, g_lsy + uy * d);
}
static void act_throw(float ux, float uy) {   /* Action with "Throw": now, or after the stop if he was walking */
    g_act.on = 1; g_act.throw_ = 1; g_act.verb = 0; g_act.ref = 0; g_act.until = g_frames + 30 + ACT_GAP;
    g_act.x = ux; g_act.y = uy; g_act.wait = 0;
    if (g_walk_frames_recent()) { script_clear(); g_act.wait = ACT_GAP; }
    else throw_tap(ux, uy);
}
static void act_frame(void) {   /* each frame: the delayed tap */
    float sx, sy;
    if (!(g_act.wait > 0 && --g_act.wait == 0 && g_act.on)) return;
    if (g_act.throw_) throw_tap(g_act.x, g_act.y);
    else if (st_project(g_act.x, g_act.y, g_act.z, &sx, &sy)) tap(sx, sy);
}
static int act_holding(float stick, u32 carried) {   /* does the stick wait (Link is on his way to act)? */
    if (!g_act.on) return 0;
    /* (his own control pauses while the tap is down and he walks to the thing, so "he can't act" isn't an end;
     * nor is no prompt for a moment: a carried thing, a message, another prompt chosen are) */
    int other = g_st_tgt.verb != SV_NONE && (g_st_tgt.verb != g_act.verb || g_st_tgt.ref != g_act.ref);
    if (g_act.wait > 0) return 1;   /* (stopping for the tap) */
    if (g_act.throw_) other = 0, carried = !carried;   /* (a throw is done once nothing is carried) */
    if (stick <= 0.2f || g_frames > g_act.until || carried || g_msg_box || other) g_act.on = 0;
    return g_act.on;
}
/* what Link carries (an actor marked grabbed, ActorFlag 0x100, close to him), or 0 */
static u32 st_carried(float lx, float ly, float lz) {
    u32 m = rd32(ST_ACTOR_MGR);
    if (!in_ram(m)) return 0;
    u32 t0 = rd32(m), t1 = rd32(m + 4);
    for (u32 p = t0; in_ram(p) && p < t1 && p < t0 + 4 * 1024; p += 4) {
        u32 a = rd32(p);
        if (!in_ram(a) || (rd32(a + 0x58) & 0x101) != 0x101) continue;
        float dx = q12(rd32(a + 4)) - lx, dy = q12(rd32(a + 8)) - ly, dz = q12(rd32(a + 12)) - lz;
        if (dx * dx + dz * dz < 1.0f && dy > 0.3f && dy < 3.0f) return a;
    }
    return 0;
}
int assist_st_prompt(float *x, float *y, const char **verb) {
    if (!g_st_prompt_verb) return 0;
    *x = g_st_prompt_x; *y = g_st_prompt_y; *verb = g_st_prompt_verb;
    return 1;
}

/* ------------------------------------------------------------- Phantom Zelda
 * In the Tower of Spirits (and the castle before it) Zelda's spirit takes over a Phantom. On the DS the
 * player touches the swirl at her feet and draws a path with the stylus held; she walks it when the
 * stylus is lifted, striking enemies and pressing switches on the way. At the bottom left of the touch
 * screen a round icon turns the view to her and back (it shows the one the view will go to), and "Call"
 * slides in above it while she is away from Link, to bring her back.
 * Here, as a single-screen game with a partner would do it: the Zelda key hands the stick to her and
 * back. While she has it the view is hers (the game's own icon is tapped) and the stick walks her the way
 * it walks Link: she goes where it points the moment it is pushed and stops when it is let go. Holding the
 * key while "Call" is up calls her over.
 * How (build 16; build 15 drew a short path with the pen and rewrote it, which lagged and ran on): no
 * path is drawn. Her path is a list in her path record (P below): +0x880 the points {begin, end, room 100}
 * (VecFx32), +0xAE8 an offset for each (s16 x3, added to the point), +0xAF8 the point she walks to. Her
 * standing state (0) starts walking (state 6) by itself as soon as the list has points in it, and the
 * walk's step (ov093 0216b040; Rev 1 0216b1c0) heads for the current point at her speed, turning at her own
 * rate, and ends the walk at the last one (ov093 02169588 clears the list). So: a push puts a short list in
 * front of her; every step (hle_st_zelda_step, wrapped) her current point is put two units ahead of her the
 * way the stick points, so she never reaches it; let go, her own spot becomes the last point and the game
 * ends the walk where she stands, as at the end of a drawn path. The game still does everything else on
 * the way (walls, switches, enemies, her animation).
 * Where she is: the land player record (027E0478) +0x328, PlayerActorBase +0 position. That she is in a
 * Phantom: the round icon is up (the record exists all through the tower). */
#define ST_LAND 0x027E0478u
static struct { int hold, on_her, cool, mode, halt, called, gone, steps, warp, lwait, keep; u32 path, kind; Rect view, call; int has_view, has_call; } g_zl;
static struct { int push; float dx, dz, t; } g_zd;   /* (the stick for her, for the step: world direction, tilt) */
int g_zelda_drawn;   /* the setting (frontend_menu.inc, "zelda_movement") */
static struct { int on, n, back, tgt, arm, idle; float cx, cy, cz, lx, lz, tx, ty; } g_zp;   /* the path being drawn: the pen, the last point */
static int zelda_icons(void) {   /* the round view icon and "Call", bottom left of the touch screen */
    int e = touch_engine();
    /* (3D on both screens: on every other frame the touch screen is the last frame's capture, bitmap sprites only, as in the
     * Castle Town shop: then the icons are last frame's. Byrne's arena, 2026-12-30: they were "gone" on those frames, her
     * state was dropped each time, and a press of the Zelda key whose release fell on one did nothing; with Link held by
     * the gauntlet three presses in a row were lost) */
    if (capture_sheet(e) && !capture_sheet(1 - e)) return g_zl.has_view;
    Rect v = {999, 999, -999, -999}, c = {999, 999, -999, -999};
    int nv = 0, nc = 0, face = -1, ring = -2;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2) continue;   /* hidden */
        int x0, y0, x1, y1;
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        Rect q = {(s16)(x + x0), (s16)(y + y0), (s16)(x + x1), (s16)(y + y1)};
        if (q.x1 <= 6 || q.x0 >= 56 || q.y1 <= 112 || q.y0 >= 192) continue;
        if (q.y0 >= 144) {   /* (the view icon: a 32x32 face in a ring of arrows; the face is drawn in the ring's
                              * palette while it shows Link, i.e. while the view is on Zelda) */
            int pal = o[5] >> 4, shape = o[1] >> 6, size = o[3] >> 6;
            if (shape == 0 && size == 2) face = pal; else ring = pal;
        }
        Rect *u = q.y0 >= 144 ? &v : &c; int *n = q.y0 >= 144 ? &nv : &nc;
        if (q.x0 < u->x0) u->x0 = q.x0; if (q.y0 < u->y0) u->y0 = q.y0;
        if (q.x1 > u->x1) u->x1 = q.x1; if (q.y1 > u->y1) u->y1 = q.y1; (*n)++;
    }
    g_zl.has_view = nv && face >= 0 && ring >= 0 && v.x0 >= 0 && v.x1 <= 56 && v.x1 - v.x0 >= 20 && v.y1 - v.y0 >= 20;   /* (a face in a ring: not a message box) */
    g_zl.has_call = g_zl.has_view && nc && c.x0 >= 0 && c.x1 - c.x0 >= 20 && c.y1 - c.y0 >= 12;   /* (slid in, whole) */
    if (g_zl.has_view) { g_zl.view = v; g_zl.call = c; g_zl.on_her = face == ring; }
    return g_zl.has_view;
}
static int zelda_world(float *x, float *y, float *z) {
    u32 a = rd32(ST_LAND + 0x328);
    if (!in_ram(a)) return 0;
    *x = q12(rd32(a)); *y = q12(rd32(a + 4)); *z = q12(rd32(a + 8));
    return 1;
}
/* her path record: found by its shape (the two lists' storage follows the record: points at +0x3D0, offsets at
 * +0x890, room for 100 each), near her actor; the step's own argument confirms it */
static int zelda_path_ok(u32 p) {
    return in_ram(p) && rd32(p + 0x10) == ST_LAND && rd32(p + 0x888) == 100 && rd32(p + 0xAF0) == 100 &&
           rd32(p + 0x880) == p + 0x3D0 && rd32(p + 0xAE8) == p + 0x890;
}
static u32 zelda_path(void) {
    if (zelda_path_ok(g_zl.path)) return g_zl.path;
    u32 a = rd32(ST_LAND + 0x328); g_zl.path = 0;
    if (!in_ram(a)) return 0;
    for (u32 p = (a & ~3u) >= 0x02004000u ? (a & ~3u) - 0x2000 : (a & ~3u); p < a + 0x6000 && p < 0x023FF000u; p += 4)
        if (zelda_path_ok(p)) return g_zl.path = p;
    return 0;
}
static int zelda_npts(u32 p) { return (int)(rd32(p + 0x884) - rd32(p + 0x880)) / 12; }
static void zelda_point(u32 p, int i, float x, float y, float z) {
    u32 q = rd32(p + 0x880) + 12 * i, o = rd32(p + 0xAE8) + 6 * i;
    wr32(q, (u32)(s32)lrintf(x * 4096)); wr32(q + 4, (u32)(s32)lrintf(y * 4096)); wr32(q + 8, (u32)(s32)lrintf(z * 4096));
    wr16(o, 0); wr16(o + 2, 0); wr16(o + 4, 0);
}
/* the stick's way on the ground, through the camera (as Link's, hle_st_no_touch) */
static void zelda_stick(float sx, float sy, float *dx, float *dz) {
    float cm[12], pm[16];
    if (!st_camera(cm, pm)) { cm[0] = cm[4] = cm[8] = 1; cm[1] = cm[2] = cm[3] = cm[5] = cm[6] = cm[7] = 0; }
    float c0 = cm[0], c1 = cm[1], c6 = cm[6], c7 = cm[7];
    float det = c0 * c7 - c6 * c1, vx = sx, vy = -sy, x, z;
    if (fabsf(det) < 1e-4f) { x = sx; z = sy; }
    else { x = (vx * c7 - c6 * vy) / det; z = (c0 * vy - c1 * vx) / det; }
    float m = sqrtf(x * x + z * z); if (m < 1e-4f) { x = 0; z = 1; m = 1; }
    *dx = x / m; *dz = z / m;
}
/* her walk's step (ov093 0216b040 / Rev 1 0216b1c0): r0 her new angle (out), r1 her path record, r2 her
 * position, r3 her speed; on the stack the turn rate, her velocity (out), her angle, "moving" (out) */
void hle_st_zelda_step_orig(Cpu *c);
void hle_st_zelda_step(Cpu *c) {
    u32 p = c->r[1], pos = c->r[2];
    int hold = g_zp.on && pos == rd32(ST_LAND + 0x328) && in_ram(pos);
    u16 face = hold ? rd16(pos + 0x24) : 0;   /* (her facing: the actor's angle, 0x20 past its place) */
    if (hold) { wr16(p + 0xAF8, 0); c->r[3] = 0; }   /* (her path is being drawn: she waits, as she does on the DS, unturned) */
    if ((g_zl.mode || g_zl.halt) && !g_zl.warp && pos == rd32(ST_LAND + 0x328) && zelda_path_ok(p)) {
        if (!g_zl.mode) g_zd.push = 0;   /* (just handed back to Link: she stops where she is) */
        g_zl.halt = 0;
        int n = zelda_npts(p), i = rd16(p + 0xAF8);
        g_zl.path = p; g_zl.steps++;
        float x = q12(rd32(pos)), y = q12(rd32(pos + 4)), z = q12(rd32(pos + 8));
        if (n >= 2 && i < n) {
            if (g_zd.push) {   /* the point she heads for stays two units ahead, the way the stick points */
                if (i > n - 2) { i = n - 2; wr16(p + 0xAF8, (u16)i); }
                float lead = g_zl.kind == FCC('P', 'M', 'T', 'D') ? 6.0f : 2.0f;   /* (a Wrecker rolls: she slows down for a point close ahead) */
                zelda_point(p, i, x + g_zd.dx * lead, y, z + g_zd.dz * lead);
                if (g_zd.t < 0.55f) c->r[3] = (u32)((s32)c->r[3] / 2);   /* (a light tilt: half her pace) */
            } else {           /* let go: her own spot is the last point, and the game ends the walk there */
                wr16(p + 0xAF8, (u16)(n - 1)); zelda_point(p, n - 1, x, y, z);
            }
        }
    }
    hle_st_zelda_step_orig(c);
    if (hold) wr16(pos + 0x24, face);
}
/* The path the DS draws for her (a pink line on the floor to a diamond at its end, ov093 0216b5ec / Rev 1 0216b76c,
 * and the marker at its end, ov093 021691c0 / Rev 1 02169340; both found as the ov093 functions that run only while
 * she walks a path, call-trace build): the port fills her path itself while the stick has her (playtest: "the line
 * for her pathing is still drawn"), so nothing is drawn then. With the stylus's own drawing (the mouse) it shows. */
void hle_st_zelda_pathdraw_orig(Cpu *c);
void hle_st_zelda_pathdraw(Cpu *c) { if (!g_zl.mode) hle_st_zelda_pathdraw_orig(c); }
void hle_st_zelda_pathmark_orig(Cpu *c);
void hle_st_zelda_pathmark(Cpu *c) { if (!g_zl.mode) hle_st_zelda_pathmark_orig(c); }
static void zelda_tap_view(void) {
    if (!g_zl.has_view) return;   /* (no icon: Link rides her shield, the view takes them both) */
    tap((g_zl.view.x0 + g_zl.view.x1) * 0.5f, (g_zl.view.y0 + g_zl.view.y1) * 0.5f); g_zl.cool = 40;
}
/* Zelda's movement, Gameplay > Phantom Zelda (playtest: "some puzzles where Link and Zelda need to move
 * simultaneously"). Free move (0): the key hands the stick to her and back (above). Default move (1), the DS's way:
 * she walks a path drawn for her while the stick stays Link's. Hold the Zelda key and steer: a pen leaves her swirl
 * and lays the path where the stick takes it (camera-relative, as Link walks; a point every half unit, as the
 * DS's drawing; at most 99), written into her own path list as it grows, so the game draws its line as it does
 * for the stylus; she waits while it is drawn (the step wrap holds her pace at 0). Let go: she walks it, and the
 * stick is Link's again, so both move at once. A quick press turns the view to her and back; held still while
 * "Call" is up, it calls her. */
/* Which Phantom she is in (PHTM, PMTB Torch, PMTC Warp, PMTD Wrecker; tower floors 9, 13-17, 18-20 measured with the
 * room scan): the Phantom actor that is alive but not shown (ActorFlag 2 off; measured on floor 9: the possessed Torch
 * Phantom's flags 0x14019, the free ones' x3) */
/* Up or down a stair she comes along in it, but the new floor has no such actor (measured 2026-12-15 on floors 1 -> 2:
 * only her own object, whose byte +0x80 is 1 while she is in a Phantom: 0 before, 1 in each of the four kinds, and 0
 * for about 17 frames while the stair's room loads), so the kind she went in as is kept until that byte has been 0
 * for a second */
static u32 g_zkind; static long long g_zkind_off;
static u32 zelda_kind(float wx, float wz) {
    u32 z = rd32(0x027E0478u + 0x328), in = in_ram(z) && rd8(z + 0x80) == 1;
    if (in) g_zkind_off = 0;
    else if (!g_zkind_off) g_zkind_off = g_frames;
    else if (g_frames - g_zkind_off > 60) g_zkind = 0;
    in = g_zkind != 0;
    u32 mgr = rd32(0x027E0CE4u);
    if (!in_ram(mgr)) return in ? g_zkind : 0;
    u32 t = rd32(mgr), e = rd32(mgr + 4);
    for (u32 q = t; in_ram(q) && q < e && q < t + 4096; q += 4) {
        u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x90) : 0;
        if (!in_ram(pr)) continue;
        u32 id = rd32(pr + 0x20);
        if (id != FCC('P', 'H', 'T', 'M') && id != FCC('P', 'M', 'T', 'B') && id != FCC('P', 'M', 'T', 'C') && id != FCC('P', 'M', 'T', 'D')) continue;
        if ((rd32(a + 0x58) & 3) == 1) { g_zkind = id; return id; }   /* (alive, not shown: the one she is in; her own actor walks for it) */
    }
    (void)wx; (void)wz;
    return in ? g_zkind : 0;
}
/* Things her line is drawn to on the DS (the line ending on them, lifted there; the game decides what happens):
 * a Warp Phantom's eyes (PHEY, "Warp": tower 100) and a Torch Phantom's unlit torches (SKDI not in its state 1, lit:
 * the whirlwind's puff leaves state 2; measured on floor 9, a line from her swirl lifted on the torch lights it, her
 * walking into it doesn't). Each is (world x, y, z); n at most 32. */
typedef struct { float x, y, z; u32 a; const char *verb; } ZTarget;
static float K_ZTALK_H = 1.0f;   /* (how high on a Phantom her line ends to talk to it; PH_ZTALKH for tests) */
static int zelda_line_targets(u32 kind, ZTarget *o, const char **verb) {
    int n = 0; *verb = NULL;
    if (kind == FCC('P', 'M', 'T', 'C')) {
        u32 mgr = rd32(0x027E0CE4u);
        if (!in_ram(mgr)) return 0;
        u32 t = rd32(mgr), e = rd32(mgr + 4);
        for (u32 q = t; in_ram(q) && q < e && q < t + 4096 && n < 32; q += 4) {
            u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x90) : 0;
            if (!in_ram(pr) || rd32(pr + 0x20) != FCC('P', 'H', 'E', 'Y') || (rd32(a + 0x58) & 3) != 3) continue;
            o[n++] = (ZTarget){q12(rd32(a + 4)), q12(rd32(a + 8)) + 0.5f, q12(rd32(a + 12)), a, "Warp"};
        }
        *verb = "Warp";
    } else if (kind == FCC('P', 'M', 'T', 'B')) {
        u32 mgr = rd32(ST_MAPOBJ_MGR);
        if (!in_ram(mgr)) return 0;
        u32 t = rd32(mgr), e = rd32(mgr + 4);
        for (u32 q = t; in_ram(q) && q < e && q < t + 4096 && n < 32; q += 4) {
            u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x3C) : 0;
            if (!in_ram(pr) || rd32(pr + 0x10) != FCC('S', 'K', 'D', 'I') || (s16)rd16(a + 0x16) == 1 || !(rd16(a + 0x1C) & 1)) continue;
            o[n++] = (ZTarget){q12(rd32(a + 4)), q12(rd32(a + 8)) + 0.6f, q12(rd32(a + 12)), a, "Light"};
        }
        *verb = "Light";
    }
    if (n == 0) {   /* the Tower's two-ringed doors: a free ring (DRTW in state 0; Link holds the other, or will) */
        u32 mgr = rd32(ST_MAPOBJ_MGR);
        if (!in_ram(mgr)) return 0;
        u32 t = rd32(mgr), e = rd32(mgr + 4);
        for (u32 q = t; in_ram(q) && q < e && q < t + 4096 && n < 32; q += 4) {
            u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x3C) : 0;
            if (!in_ram(pr) || rd32(pr + 0x10) != FCC('D', 'R', 'T', 'W') || (s16)rd16(a + 0x16) != 0 || !(rd16(a + 0x1C) & 1)) continue;
            o[n++] = (ZTarget){q12(rd32(a + 4)), q12(rd32(a + 8)) + 0.7f, q12(rd32(a + 12)), a, "Grab"};
        }
        if (n) *verb = "Grab";
    }
    u32 zo0 = rd32(ST_LAND + 0x328);
    if (kind == FCC('P', 'H', 'T', 'M') || kind == FCC('P', 'M', 'T', 'B') || kind == FCC('P', 'M', 'T', 'C') ||
        (kind == 0 && in_ram(zo0) && rd8(zo0 + 0x80) == 1)) {
        /* crystal switches (SWHT: +0x16 0 not struck, 1 struck): on the DS a path drawn from her swirl and ended on one puts
         * an X over it, and she walks there and strikes it. Measured on floor 2 (a playtest save, 2026-12-15): a line ended
         * on the switch's base (0.3 up) and she struck it (0 -> 1). Offered in any Phantom with a sword, and when her
         * Phantom's kind isn't known (after a save state's load or a stair the floor has no actor for it: a playtest slot,
         * 2026-12-19, floor 1, no "Hit" by the switch); not in a Wrecker, which has none */
        u32 mgr = rd32(ST_MAPOBJ_MGR);
        if (!in_ram(mgr)) return n;
        u32 t = rd32(mgr), e = rd32(mgr + 4);
        for (u32 q = t; in_ram(q) && q < e && q < t + 4096 && n < 32; q += 4) {
            u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x3C) : 0;
            if (!in_ram(pr) || rd32(pr + 0x10) != FCC('S', 'W', 'H', 'T') || (s16)rd16(a + 0x16) != 0 || !(rd16(a + 0x1C) & 1)) continue;
            o[n++] = (ZTarget){q12(rd32(a + 4)), q12(rd32(a + 8)) + 0.3f, q12(rd32(a + 12)), a, "Hit"};
        }
        if (n && !*verb) *verb = "Hit";
    }
    /* (her kind can be unknown while she is in one: after a stair, or after a save state's load, the floor has no actor
     * for the Phantom she is in; her own object's byte +0x80 still says she is in a Phantom) */
    u32 zo = rd32(ST_LAND + 0x328);
    int in_ph = kind != 0 || (in_ram(zo) && rd8(zo + 0x80) == 1);
    if (in_ph) {
        /* Byrne's gauntlet (BDGA, the Tower's top, b_deago): a swing that misses sticks in the floor (its state +0x4C is 5
         * for about 310 frames, then 6 as he pulls it back; measured 2026-12-30). On the DS her line is drawn to it and she
         * grabs it, pulling him down; a path that only passes by or stops short of it does nothing */
        u32 mgr = rd32(ST_ACTOR_MGR);
        if (in_ram(mgr)) {
            u32 t = rd32(mgr), e = rd32(mgr + 4);
            for (u32 q = t; in_ram(q) && q < e && q < t + 4096 && n < 32; q += 4) {
                u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x90) : 0;
                if (!in_ram(pr) || rd32(pr + 0x20) != FCC('B', 'D', 'G', 'A') || (s16)rd16(a + 0x4C) != 5) continue;
                o[n++] = (ZTarget){q12(rd32(a + 4)), q12(rd32(a + 8)) + 0.3f, q12(rd32(a + 12)), a, "Grab"};
                if (!*verb) *verb = "Grab";
            }
        }
    }
    if (in_ph && kind != FCC('P', 'M', 'T', 'D')) {
        /* the other Phantoms: in a Phantom's armour she can talk to them (they take her for one of their own: she distracts
         * them while Link slips by, and some give hints). On the DS her line is drawn from her swirl to the Phantom (playtest:
         * "Pressing A while playing as Zelda should be how Zelda speaks to them"). A Wrecker can't talk: it rolls into them.
         * Any Phantom that is shown (the one she is in is alive but not shown) */
        u32 mgr = rd32(ST_ACTOR_MGR);
        if (!in_ram(mgr)) return n;
        u32 t = rd32(mgr), e = rd32(mgr + 4);
        for (u32 q = t; in_ram(q) && q < e && q < t + 4096 && n < 32; q += 4) {
            u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x90) : 0;
            if (!in_ram(pr) || (rd32(a + 0x58) & 3) != 3) continue;
            u32 id = rd32(pr + 0x20);
            if (id != FCC('P', 'H', 'T', 'M') && id != FCC('P', 'M', 'T', 'B') && id != FCC('P', 'M', 'T', 'C') && id != FCC('P', 'M', 'T', 'D')) continue;
            o[n++] = (ZTarget){q12(rd32(a + 4)), q12(rd32(a + 8)) + K_ZTALK_H, q12(rd32(a + 12)), a, "Talk"};
        }
        if (n && !*verb) *verb = "Talk";
    }
    return n;
}
/* the line itself, as the stylus draws it: from the swirl at her feet to the thing, lifted on it */
static void zelda_line_to(float zx, float zy, float bx, float by) {
    script_clear(); push(0, zx, zy, 2); push(1, zx, zy + 2, 4);
    for (int i = 1; i <= 16; i++) push(1, zx + (bx - zx) * i / 16, zy + 2 + (by - zy - 2) * i / 16, 1);
    push(1, bx, by, 4); push(0, bx, by, 3);
}
/* where a point of her path is on the screen. With the view on her the camera st_project has can still be Link's
 * (the game's own camera before build 22's room-matrix camera): then she is off the screen in it, and since the view
 * follows her as it does him, the point is put as far from Link as it is from her. When she is on the screen the
 * camera is the view's (the offset then pushed the pen off the screen after 3 points) */
static int zelda_pen_seen(float x, float y, float z, float hx, float hz) {
    float sx, sy, lx, ly, lz, la;
    if (g_zl.on_her && !(st_project(hx, y, hz, &sx, &sy) && sx >= 0 && sx <= 256 && sy >= 0 && sy <= 192)) {
        if (!link_world(&lx, &ly, &lz, &la)) return 1;
        x += lx - hx; z += lz - hz;
    }
    return st_project(x, y, z, &sx, &sy) && sx >= 10 && sx <= 246 && sy >= 10 && sy <= 182;
}
/* she and Byrne's stuck gauntlet are both on the touch screen in the view as it is (free move: the key then leaves the view
 * on Link, below; in her view the gauntlet across the arena is off the screen). Only there: elsewhere the view goes with
 * the stick, as the playtests asked. Her swirl, where the line starts, must be clear of the screen's corners: the game's
 * own buttons are there (the item at the top right, the view and "Call" at the bottom left, Menu at the bottom right;
 * measured in Byrne's arena, her swirl at (217, 28) was under the item button, so a line from it would open the item) */
static int zelda_line_seen(float wx, float wy, float wz) {
    ZTarget tg[32]; const char *verb; float sx, sy;
    int nt = zelda_line_targets(zelda_kind(wx, wz), tg, &verb);
    if (!nt || !st_project(wx, wy, wz, &sx, &sy) || sx < 48 || sx > 208 || sy < 44 || sy > 150) return 0;
    for (int i = 0; i < nt; i++) {
        u32 pr = in_ram(tg[i].a) ? rd32(tg[i].a + 0x90) : 0;
        if (!in_ram(pr) || rd32(pr + 0x20) != FCC('B', 'D', 'G', 'A')) continue;
        if (st_project(tg[i].x, tg[i].y, tg[i].z, &sx, &sy) && sx >= 4 && sx <= 252 && sy >= 4 && sy <= 188) return 1;
    }
    return 0;
}
/* a line to a thing (zelda_line_targets: a Warp Phantom's eyes, a Torch Phantom's unlit torches, a door's free ring): with
 * one in view, Action draws that line, from the swirl at her feet to the one nearest the way the stick points, else nearest
 * the middle of the view; the marker ("Warp", "Light", "Grab", "Hit") shows which. 1: drawn */
static int zelda_line_action(const AssistInput *in, const AssistInput *prev, float m, float wx, float wy, float wz) {
    ZTarget tg[32]; const char *verb; float zx, zy, bx = 0, by = 0, bs = 1e9f; int best = -1;
    int nt = zelda_line_targets(zelda_kind(wx, wz), tg, &verb);
    int her = nt && st_project(wx, wy, wz, &zx, &zy);
    for (int i = 0; her && i < nt; i++) {
        float sx, sy;
        if (!st_project(tg[i].x, tg[i].y, tg[i].z, &sx, &sy) || sx < 4 || sx > 252 || sy < 4 || sy > 188) continue;
        float vx = sx - zx, vy = sy - zy, vm = sqrtf(vx * vx + vy * vy), sc = (sx - 128) * (sx - 128) + (sy - 96) * (sy - 96);
        if (m > 0.3f && vm > 1) sc = vm * (1.8f - (vx * in->walk_x + vy * in->walk_y) / (vm * m)) * 40;
        if (sc < bs) { bs = sc; best = i; bx = sx; by = sy; }
    }
    if (best >= 0 && g_nscript == 0) {
        g_st_prompt_x = bx; g_st_prompt_y = by - 12; g_st_prompt_verb = tg[best].verb ? tg[best].verb : verb;
        if (in->action && !prev->action) { zelda_line_to(zx, zy, bx, by); return 1; }
    }
    return 0;
}
/* Default move by one input at a time (2026-12-15, a playtest: "anytime link tries to control her with the stick, it breaks
 * away from zelda and control is returned to link"). On a pad the Zelda key is D-pad up, under the same thumb as the
 * stick, so "hold the key and steer" can't be done there; a press only turned the view to her, and the stick then walked
 * Link and took the view back. Now a press arms her path: the stick draws it from her feet (Link stands), and letting go of
 * the stick ends it: she walks it and the stick is Link's again. Another press before steering puts it away. Holding the
 * key and steering still draws (keyboards); holding it while "Call" is up still calls her. */
static void zelda_pen_down(u32 p, float wx, float wy, float wz) {   /* the pen goes down on her swirl */
    g_zp.on = 1; g_zp.n = 1; g_zp.cx = g_zp.lx = wx; g_zp.cy = wy; g_zp.cz = g_zp.lz = wz; g_zp.tgt = -1; g_zp.idle = 0;
    zelda_point(p, 0, wx, wy, wz);
    wr16(p + 0xAF8, 0); wr32(p + 0x884, rd32(p + 0x880) + 12); wr32(p + 0xAEC, rd32(p + 0xAE8) + 6);
    /* (off the screen, the view goes to her while it is drawn, and back after) */
    if (!g_zl.on_her && !g_zl.cool && !zelda_pen_seen(wx, wy, wz, wx, wz))
        { zelda_tap_view(); g_zp.back = 1; }
}
static void zelda_pen_move(const AssistInput *in, float m, u32 p, float wx, float wz) {
    if (m > 0.3f) {
        float dx, dz, t = (m - 0.3f) / 0.7f;
        zelda_stick(in->walk_x / m, in->walk_y / m, &dx, &dz);
        float step = 0.03f + 0.09f * t * t;   /* (about 7 units a second at full tilt) */
        /* the pen stays on the screen, as the stylus does: a way off it is kept only along the edge */
        for (int k = 0; k < 3; k++) {
            float nx = g_zp.cx + (k != 2 ? dx * step : 0), nz = g_zp.cz + (k != 1 ? dz * step : 0);
            if (zelda_pen_seen(nx, g_zp.cy, nz, wx, wz)) { g_zp.cx = nx; g_zp.cz = nz; break; }
        }
        float ex = g_zp.cx - g_zp.lx, ez = g_zp.cz - g_zp.lz;
        if (ex * ex + ez * ez >= 0.25f && g_zp.n < 99) {
            zelda_point(p, g_zp.n, g_zp.cx, g_zp.cy, g_zp.cz); g_zp.n++;
            g_zp.lx = g_zp.cx; g_zp.lz = g_zp.cz;
            wr16(p + 0xAF8, 0); wr32(p + 0x884, rd32(p + 0x880) + 12 * g_zp.n); wr32(p + 0xAEC, rd32(p + 0xAE8) + 6 * g_zp.n);
        }
    }
    {   /* the pen on a thing her line can be drawn to: its marker, and letting go draws the line to it */
        ZTarget tg[32]; const char *verb; int nt = zelda_line_targets(zelda_kind(wx, wz), tg, &verb);
        g_zp.tgt = -1;
        for (int i = 0; i < nt; i++) {
            float dx = tg[i].x - g_zp.cx, dz = tg[i].z - g_zp.cz, sx, sy;
            if (dx * dx + dz * dz < 1.2f * 1.2f && st_project(tg[i].x, tg[i].y, tg[i].z, &sx, &sy)) {
                g_zp.tgt = i; g_zp.tx = sx; g_zp.ty = sy; g_st_prompt_x = sx; g_st_prompt_y = sy - 12;
                g_st_prompt_verb = tg[i].verb ? tg[i].verb : verb; break;
            }
        }
    }
}
static void zelda_pen_up(float wx, float wy, float wz) {   /* let go: she walks what was drawn */
    g_zp.on = 0;
    float zx, zy;
    if (g_zp.tgt >= 0 && st_project(wx, wy, wz, &zx, &zy)) {   /* (ending on a thing: the line, as the stylus draws it) */
        u32 p0 = zelda_path(); if (p0) { wr32(p0 + 0x884, rd32(p0 + 0x880)); wr32(p0 + 0xAEC, rd32(p0 + 0xAE8)); }
        zelda_line_to(zx, zy, g_zp.tx, g_zp.ty); g_zp.tgt = -1;
    }
}
static int zelda_drawn(const AssistInput *in, const AssistInput *prev, int *touch, float m, float wx, float wy, float wz) {
    g_zl.mode = 0; g_zd.push = 0;
    u32 p = zelda_path();
    if (in->partner) {
        g_zl.hold++;
        if (!g_zp.on && m > 0.3f && p && !g_zl.called && g_nscript == 0) { zelda_pen_down(p, wx, wy, wz); g_zp.arm = 0; }
        if (g_zp.on && p) { zelda_pen_move(in, m, p, wx, wz); return 1; }   /* (the stick is the pen: Link stands) */
        if (g_zl.hold == 20 && g_zl.has_call && !g_zl.on_her && g_nscript == 0) {
            tap((g_zl.call.x0 + g_zl.call.x1) * 0.5f, (g_zl.call.y0 + g_zl.call.y1) * 0.5f); g_zl.called = 1; g_zp.arm = 0;
        }
        return 1;
    }
    if (prev->partner) {
        int drew = g_zp.on;
        if (drew) zelda_pen_up(wx, wy, wz);
        else if (!g_zl.called && g_zl.hold < 20 && g_nscript == 0) {   /* a press: her path is armed (again: put away) */
            g_zp.arm ^= 1;
            if (!g_zp.arm && g_zp.back && g_zl.on_her && !g_zl.cool) { g_zp.back = 0; zelda_tap_view(); }
            else if (g_zp.arm && !g_zl.on_her && !g_zl.cool && !zelda_pen_seen(wx, wy, wz, wx, wz)) { zelda_tap_view(); g_zp.back = 1; }
        }
        g_zl.hold = 0; g_zl.called = 0;
        if (!drew) return 1;
    }
    if (g_zp.arm) {   /* armed: the stick draws her path, and letting go of it ends the path */
        if (!g_zp.on && zelda_line_action(in, prev, m, wx, wy, wz)) { g_zp.arm = 0; return 1; }   /* (or Action draws her line to a thing) */
        if ((in->action && !prev->action) || (in->slash && !prev->slash) || (in->roll && !prev->roll) || *touch || !p) {
            g_zp.arm = 0; if (g_zp.on) zelda_pen_up(wx, wy, wz);   /* (another move: put away) */
        } else {
            if (!g_zp.on && m > 0.3f && g_nscript == 0) zelda_pen_down(p, wx, wy, wz);
            if (g_zp.on) {
                zelda_pen_move(in, m, p, wx, wz);
                /* (6 frames at rest end it: the stick passes through the middle when it turns sharply) */
                g_zp.idle = m > 0.3f ? 0 : g_zp.idle + 1;
                if (g_zp.idle >= 6) { zelda_pen_up(wx, wy, wz); g_zp.arm = 0; g_zl.cool = 0; }
            }
            return 1;   /* (Link stands while it is armed) */
        }
    }
    if (g_zp.back && g_zl.on_her && !g_zl.cool && g_nscript == 0 && !*touch) { g_zp.back = 0; zelda_tap_view(); return 1; }   /* (then back to Link) */
    if (g_zp.back && !g_zl.on_her) g_zp.back = 0;
    if (g_zl.on_her && !g_zl.cool && g_nscript == 0 && !*touch &&
        (m > 0.3f || (in->action && !prev->action) || (in->slash && !prev->slash) || (in->roll && !prev->roll)))
        { zelda_tap_view(); return 1; }   /* (Link moved while the view was hers: it comes back to him first) */
    return 0;
}
/* Link riding her shield (tower 34: tapped from a ledge, he jumps aboard; dungeon 78: "If you want to get off, tap twice
 * where you want to hop down"): he stands on her, 0.9-3 above her (measured on floor 4: 1.6 above, over the lava; the
 * game hides her icons meanwhile) */
static int zelda_riding(float wx, float wy, float wz) {
    float lx, ly, lz, la;
    if (!link_world(&lx, &ly, &lz, &la)) return 0;
    float dx = lx - wx, dz = lz - wz, dy = ly - wy;
    return dx * dx + dz * dz < 0.9f * 0.9f && dy > 0.9f && dy < 3.0f;
}
static int g_zl_riding;   /* (this frame) */
static int g_ride_retry;
/* hopping off: the DS's double tap where he should land, about 1.5 units from her (measured: 40 px from him lands
 * nowhere, 53 px on the ledge; on lava the game itself won't jump) */
static int g_hop_wait, g_hop_still; static float g_hop_x, g_hop_z;   /* (a hop is being watched: no jump means she is too far from land) */
void single_toast(const char *msg);
static void zelda_hop_off(float sx, float sy) {
    float m = sqrtf(sx * sx + sy * sy), la, ly;
    if (link_world(&g_hop_x, &ly, &g_hop_z, &la)) g_hop_wait = 90;
    g_hop_still = 40;   /* (she stands still for the jump: walking on, she carried him past the spot and he stayed aboard) */
    if (m < 0.3f) { sx = g_fx; sy = g_fy; m = sqrtf(sx * sx + sy * sy); if (m < 0.1f) { sx = 0; sy = -1; m = 1; } }
    sx /= m; sy /= m;
    float px = fminf(fmaxf(g_lsx + sx * 56, 6), 249), py = fminf(fmaxf(g_lsy + sy * 56, 6), 185);
    pen_up_first(); push(0, g_lsx, g_lsy, 2); push(1, px, py, 3); push(0, px, py, 3); push(1, px, py, 3); push(0, px, py, 4);
}
static int zelda_frame(const AssistInput *in, const AssistInput *prev, u16 *keys, int *touch, int *tx, int *ty) {
    float wx, wy, wz;
    (void)touch; (void)tx; (void)ty;
    int icons = zelda_icons();
    /* (the game hides its icons for a moment while the view pans: she is given up only once they have been
     * gone a while) */
    g_zl.gone = icons ? 0 : g_zl.gone + 1;
    int up = (icons || ((g_zl.mode || g_zp.on || g_zp.back) && g_zl.gone < 90)) && zelda_world(&wx, &wy, &wz);
    if (g_hop_wait > 0) {   /* a hop asked for: he jumps (the stick is his again), or he stays aboard: the game jumps only from
                             * her side right at the ledge (measured: from 0.3 units further back no spot works); say so
                             * rather than do nothing, and she keeps the stick if she had it */
        float lx, ly, lz, la, hx, hy, hz;
        int on = link_world(&lx, &ly, &lz, &la) && zelda_world(&hx, &hy, &hz) && zelda_riding(hx, hy, hz);
        if (!on) { g_hop_wait = 0; g_zl.mode = 0; g_zd.push = 0; }
        else if (--g_hop_wait == 0 && fabsf(lx - g_hop_x) + fabsf(lz - g_hop_z) < 0.3f)
            single_toast("No jump from here: bring Zelda right up to a ledge");
    }
    g_zl_riding = 0;
    if (!up && zelda_world(&wx, &wy, &wz) && zelda_riding(wx, wy, wz)) up = g_zl_riding = 1;   /* (aboard: no icons, she still moves) */
    else if (up) g_zl_riding = zelda_riding(wx, wy, wz);
    if (!up) { memset(&g_zl, 0, sizeof g_zl); g_zd.push = 0; g_zp.on = 0; g_zp.arm = 0; return 0; }
    if (in->partner) *keys |= 1u << 6;   /* (on a controller the key shares D-pad up) */
    if (g_zl.cool > 0) g_zl.cool--;
    if (g_zl.halt > 0) g_zl.halt--;
    float m = sqrtf(in->walk_x * in->walk_x + in->walk_y * in->walk_y);
    g_zl.kind = zelda_kind(wx, wz);
    if (g_zl_riding && in->roll && !prev->roll && g_nscript == 0 && !in->partner) {   /* aboard: roll hops off, the way the stick points */
        zelda_hop_off(in->walk_x, in->walk_y); g_zd.push = 0; g_zl.halt = 8; return 1;
    }
    if (g_hop_still > 0) { g_hop_still--; if (g_zl_riding) { g_zd.push = 0; return 1; } }
    if (g_zelda_drawn) return zelda_drawn(in, prev, touch, m, wx, wy, wz);
    /* the key: a press hands the stick over (Zelda <-> Link); held while "Call" is up, it calls her */
    if (in->partner) {
        g_zl.hold++;
        if (g_zl.hold == 20 && !g_zl.mode && g_zl.has_call && !g_zl.on_her && g_nscript == 0) {
            tap((g_zl.call.x0 + g_zl.call.x1) * 0.5f, (g_zl.call.y0 + g_zl.call.y1) * 0.5f); g_zl.called = 1;
        }
    } else if (prev->partner) {
        if (!g_zl.called && g_zl.hold < 20) {
            g_zl.mode ^= 1; g_zd.push = 0; g_zl.halt = g_zl.mode ? 0 : 8;   /* (handing back: she stops where she is, at her next step) */
            /* the view goes with the stick; but not while she and a thing for her line are both in Link's view (Byrne's
             * gauntlet stuck in the floor across the arena: in her view it was off the screen, so "Grab" never came; on
             * the DS her line is drawn in Link's view) */
            g_zl.keep = g_zl.mode && !g_zl.on_her && zelda_line_seen(wx, wy, wz);
            if (g_zl.mode != g_zl.on_her && g_nscript == 0 && !g_zl.keep) zelda_tap_view();
        }
        g_zl.hold = 0; g_zl.called = 0;
    }
    if (!g_zl.mode) {
        g_zd.push = 0;
        if (g_zl.on_her && !g_zl.cool && g_nscript == 0 && !*touch &&
            (m > 0.3f || (in->action && !prev->action) || (in->slash && !prev->slash) || (in->roll && !prev->roll)))
            { zelda_tap_view(); return 1; }   /* (Link moved while the view was hers: it comes back to him first) */
        return in->partner;
    }
    /* Zelda has the stick */
    if (g_zl.keep && (g_zl.on_her || !zelda_line_seen(wx, wy, wz))) g_zl.keep = 0;   /* (the thing gone: the view goes to her) */
    if (!g_zl.on_her && !g_zl.cool && g_nscript == 0 && !g_zl.keep) zelda_tap_view();
    if (g_zl.warp > 0) {   /* (a line to a thing is being drawn and followed: hands off while she walks the game's own path to
                            * it, so she does what she came for at its end; the stick takes her back at once) */
        u32 p = zelda_path();
        if (--g_zl.warp == 0 && p && zelda_npts(p) > 0 && m <= 0.3f && g_zl.lwait < 600) { g_zl.warp = 1; g_zl.lwait++; }
        if (g_zl.warp > 0 && !(m > 0.3f && g_zl.lwait > 0)) { g_zd.push = 0; return 1; }
        g_zl.warp = 0;
    }
    g_zl.lwait = 0;
    if (zelda_line_action(in, prev, m, wx, wy, wz)) { g_zl.warp = 90; g_zd.push = 0; return 1; }
    g_zd.push = m > 0.3f;
    if (g_zd.push) {
        zelda_stick(in->walk_x / m, in->walk_y / m, &g_zd.dx, &g_zd.dz); g_zd.t = m;
        u32 p = zelda_path();
        if (p && zelda_npts(p) == 0) {   /* standing: a short path ahead of her starts a walk (her standing state
                                          * walks any path it finds, as after a draw) */
            for (int k = 0; k < 3; k++) zelda_point(p, k, wx + g_zd.dx * 0.5f * (k + 1), wy, wz + g_zd.dz * 0.5f * (k + 1));
            wr16(p + 0xAF8, 0);
            wr32(p + 0x884, rd32(p + 0x880) + 3 * 12); wr32(p + 0xAEC, rd32(p + 0xAE8) + 3 * 6);
        }
    }
    if (getenv("PH_ZLLOG") && (g_zd.push || (g_frames & 15) == 0)) {
        u32 p = g_zl.path; fprintf(stderr, "[zelda] f%llu her %.2f,%.2f push %d dir %.2f,%.2f path %08x n %d i %d steps %d view %d\n",
            (unsigned long long)g_frames, wx, wz, g_zd.push, g_zd.dx, g_zd.dz, p, p ? zelda_npts(p) : -1, p ? rd16(p + 0xAF8) : -1, g_zl.steps, g_zl.on_her);
    }
    return 1;
}
/* is the screen spot (sx, sy) on Zelda while she is in a Phantom (her armour from its feet to 2.4 up, about two
 * thirds as wide as tall on the screen, with a margin)? */
static int zelda_at(float sx, float sy) {
    float x, y, z, fx, fy, hx, hy;
    if (!zelda_world(&x, &y, &z) || !zelda_kind(x, z)) return 0;
    if (!st_project(x, y, z, &fx, &fy) || !st_project(x, y + 2.4f, z, &hx, &hy)) return 0;
    float h = fabsf(fy - hy), w = h * 0.3f + 8;   /* (the game's own area for her is a little wider than her picture:
                                                  * a tap 11 px below her feet still went to her) */
    return sx > fx - w && sx < fx + w && sy > hy - 6 && sy < fy + 16;
}
static int zelda_ride(float px, float py, float pz, SCand *c) {
    float x, y, z;
    if (!g_zl.has_view || !zelda_world(&x, &y, &z)) return 0;
    float ox = x - px, oz = z - pz;
    if (py - y < 0.6f || py - y > 6.0f || ox * ox + oz * oz > 3.0f * 3.0f) return 0;   /* (on a ledge above her, close: the Tower's
                                                                                         * lava lies 4.9 below its floors, measured on floor 4) */
    c->ref = rd32(ST_LAND + 0x328); c->verb = SV_RIDE; c->x = x; c->y = y; c->z = z; c->head = 2.4f; c->tap_h = 1.5f;
    return 1;
}
/* for the HUD (single.c): the game's two icons, so the port's key can be shown beside them */
/* aboard her shield (no icons): what the keys do, for the HUD (single.c): 1 the stick is Link's, 2 hers, 3 default move */
int assist_st_riding(void) { return g_zl_riding && !g_zl.has_view ? (g_zelda_drawn ? 3 : g_zl.mode ? 2 : 1) : 0; }
int assist_st_zelda(int *vx0, int *vy0, int *vx1, int *vy1, int *call, int *callx1, int *steering, int *viewed) {
    if (!g_zl.has_view || g_zl.view.x0 > 255) return 0;
    *vx0 = g_zl.view.x0; *vy0 = g_zl.view.y0; *vx1 = g_zl.view.x1; *vy1 = g_zl.view.y1;
    *call = g_zl.has_call ? (g_zl.call.y0 + g_zl.call.y1) / 2 : -1; *callx1 = g_zl.call.x1;
    *steering = g_zelda_drawn ? (g_zp.on ? (g_zp.arm ? 5 : 3) : g_zp.arm ? 4 : 2) : g_zl.mode; *viewed = g_zl.on_her;   /* (0 Link, 1 Zelda, 2 default move, 3 drawing (key held), 4 armed, 5 drawing (armed)) */
    return 1;
}

static AssistInput g_prev;
/* The Tears of Light and the small keys (2026-12-15, a playtest: "Put the tears of light under the hearts on the main screen,
 * keys as well"). The DS draws them on the map screen (UICounterManager, ov024): the three Tears slots at its top right
 * (16x16 each, about 15 px apart, filled up to the count), one key icon per small key at its bottom right (about 11 px
 * apart). In the corner map they are smudges; single.c draws the same sprites in a row under the hearts and the map
 * screen's copies are hidden while it does. Counts: the item manager, *(*027E0CE0 + 0x2C), +0x16 tears, +0x17 keys
 * (Inventory). Only what the game itself shows is drawn, so outside the Tower and dungeons nothing appears. */
int g_st_cnt_e = -1, g_st_tears[3], g_st_ntears, g_st_keys[8], g_st_nkeys, g_st_cnt_drawn = -100, g_st_hearts_bottom = 16;
static struct { int slot; u8 attr[6]; } g_st_cnt_hid[11];   /* (the hidden slots and their sprite words when hidden) */
static int g_st_cnt_nhid;
static void st_counters(void) {
    g_st_ntears = g_st_nkeys = 0;
    u32 b = rd32(0x027E0CE0u); if (!in_ram(b)) return;
    u32 im = rd32(b + 0x2C); if (!in_ram(im)) return;
    int keys = rd8(im + 0x17);
    int e = touch_engine() ^ 1;   /* (the map screen) */
    int ti[3], nt = 0, ki[8], nk = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2 || (o[1] & 1) || (o[0] >> 6) != 0 || (o[3] >> 6) != 1) continue;   /* (shown, plain, 16x16) */
        int y = o[0]; if (y >= 192) y -= 256;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        if (y >= -4 && y < 12 && x >= 168 && nt < 3) ti[nt++] = i;
        else if (y >= 160 && y < 184 && x >= 168 && nk < 8) ki[nk++] = i;
    }
    /* (left to right, as the DS has them) */
    for (int a = 0; a < nt; a++) for (int c = a + 1; c < nt; c++) if ((g_oam[(e ? 0x400 : 0) + ti[c] * 8 + 2] | (g_oam[(e ? 0x400 : 0) + ti[c] * 8 + 3] & 1) << 8) < (g_oam[(e ? 0x400 : 0) + ti[a] * 8 + 2] | (g_oam[(e ? 0x400 : 0) + ti[a] * 8 + 3] & 1) << 8)) { int t = ti[a]; ti[a] = ti[c]; ti[c] = t; }
    for (int a = 0; a < nk; a++) for (int c = a + 1; c < nk; c++) if ((g_oam[(e ? 0x400 : 0) + ki[c] * 8 + 2] | (g_oam[(e ? 0x400 : 0) + ki[c] * 8 + 3] & 1) << 8) < (g_oam[(e ? 0x400 : 0) + ki[a] * 8 + 2] | (g_oam[(e ? 0x400 : 0) + ki[a] * 8 + 3] & 1) << 8)) { int t = ki[a]; ki[a] = ki[c]; ki[c] = t; }
    if (nt == 3) { memcpy(g_st_tears, ti, sizeof ti); g_st_ntears = 3; }   /* (the whole row of slots, or it isn't the counter) */
    if (keys > 0 && nk > 0 && nk <= keys) { memcpy(g_st_keys, ki, sizeof(int) * (size_t)nk); g_st_nkeys = nk; }
    g_st_cnt_e = e;
    {   /* where the hearts end (the touch screen's top left), for the row under them */
        int te = touch_engine(), bot = 0;
        for (int i = 0; i < 128; i++) {
            const u8 *o = &g_oam[(te ? 0x400 : 0) + i * 8];
            if ((o[1] & 3) == 2) continue;
            int y = o[0]; if (y >= 192) y -= 256;
            int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
            int x0, y0, x1, y1;
            if (y < -16 || y > 24 || x > 120 || !gpu2d_obj_tight(te, i, &x0, &y0, &x1, &y1)) continue;
            if (y + y1 > bot) bot = y + y1;
        }
        g_st_hearts_bottom = bot > 0 && bot < 40 ? bot : 16;
    }
    g_st_cnt_nhid = 0;
    if ((int)g_frames - g_st_cnt_drawn <= 2) {   /* (drawn under the hearts: not again on the map screen) */
        extern u32 g_obj_hide[2][4];
        for (int k = 0; k < g_st_ntears + g_st_nkeys; k++) {
            int slot = k < g_st_ntears ? g_st_tears[k] : g_st_keys[k - g_st_ntears];
            g_obj_hide[e][slot >> 5] |= 1u << (slot & 31);
            g_st_cnt_hid[g_st_cnt_nhid].slot = slot;
            memcpy(g_st_cnt_hid[g_st_cnt_nhid].attr, &g_oam[(e ? 0x400 : 0) + slot * 8], 6);
            g_st_cnt_nhid++;
        }
    }
}
/* The map screen's tears and keys are hidden by sprite slot, but the hiding is decided from the sprite table the game
 * copied in during the last VBlank and applied to the next frame's (PH twin item 131): when the game moves its sprites to
 * other slots (a map marker coming or going shifts every sprite after it), the wrong sprite was hidden for a frame and a
 * tear showed in the corner map. Right before the frame is drawn (assist_icons_refresh, frontend_headless.c), each hidden
 * slot's sprite words are checked against the table as it is then; a moved one is followed, a gone one let be. */
void assist_st_counters_refresh(void) {
    extern u32 g_obj_hide[2][4];
    int e = g_st_cnt_e; if (e < 0 || !g_st_cnt_nhid) return;
    const u8 *base = &g_oam[e ? 0x400 : 0];
    static int lg = -1; if (lg < 0) lg = getenv("PH_CNTLOG") != NULL;
    /* (two passes: every moved one's old slot shown first, then every one hidden where it is now. In one pass a sprite
     * moved into the next one's old slot was shown again when that next one was looked at; review 2026-12-21) */
    int moved = 0;
    for (int k = 0; k < g_st_cnt_nhid; k++) {
        int s = g_st_cnt_hid[k].slot;
        if (s < 0 || !memcmp(base + s * 8, g_st_cnt_hid[k].attr, 6)) continue;
        g_obj_hide[e][s >> 5] &= ~(1u << (s & 31));   /* (another sprite there now: shown) */
        int j = 0;
        for (; j < 128; j++) if (!memcmp(base + j * 8, g_st_cnt_hid[k].attr, 6)) break;
        if (lg) fprintf(stderr, "[counters] f%llu slot %d moved -> %d\n", (unsigned long long)g_frames, s, j < 128 ? j : -1);
        if (j < 128) g_st_cnt_hid[k].slot = j;
        moved = 1;
    }
    if (moved)
        for (int k = 0; k < g_st_cnt_nhid; k++) {
            int j = g_st_cnt_hid[k].slot;
            if (j >= 0 && j < 128 && !memcmp(base + j * 8, g_st_cnt_hid[k].attr, 6)) g_obj_hide[e][j >> 5] |= 1u << (j & 31);
        }
}

static const char *g_hint;
static int g_frames_nav;
static u16 g_pkeys = 0x3FF;

/* Widescreen: the camera's side planes (twin-notes 112). The camera decides which actors are drawn (people, grass, signs,
 * trees) by testing each one's sphere against four planes it builds from its field of view
 * (func_ov000_020764c0, Rev 0 020764a0, Rev 1 020764d4; the test is itcm:01ffd640). The side pair is the top / bottom
 * pair widened by 1 / k, where k is a 4.12 value the function writes once into a table (0xC00 = 3/4 = 192 / 256, the
 * DS's shape) with its square, each guarded by a "done" bit; the table's and the bits' places are the words at +0x1CC
 * and +0x1C8 of the function (its literal pool). So in widescreen things outside the DS's 4:3 were left out of the
 * wide picture (they popped in at its sides). Each frame, before the camera runs, k is set to the drawn 3D picture's
 * own 192 / width and the bits are set, so the game's sums cover the whole picture; with widescreen off, the DS's
 * own 3/4. (The value and the place were first found by the phantom-tracks port; checked here against the code.) */
/* Sun shadows (gl3d.c): where the world's origin is in clip space now, through the camera the game draws with, so the
 * shadow map's texel grid moves with the world (playtest: "the shadows are very jittery and flickering", the Tower by the
 * train) */
static int st_sun_anchor(float clip[3]) {
    float c[12], p[16];
    if (!st_camera(c, p)) return 0;
    float v[3] = {c[9], c[10], c[11]};   /* (the origin in the camera's space: the camera's own offset) */
    clip[0] = v[0] * p[0] + v[1] * p[4] + v[2] * p[8] + p[12];
    clip[1] = v[0] * p[1] + v[1] * p[5] + v[2] * p[9] + p[13];
    clip[2] = v[0] * p[3] + v[1] * p[7] + v[2] * p[11] + p[15];   /* (w) */
    return 1;
}
/* The sun's way, kept in the world (gl3d.c g_sun_dir). It was a fixed way across the picture, so when the camera turned
 * (the Tower of Spirits' hall turns it as Link walks round the train) every shadow swung round with it and changed
 * shape from frame to frame (playtest video: "the shadows looking weird"). The way in the world is the one the old
 * fixed way meant with Spirit Tracks' usual camera on land (no turn, tipped 43 degrees, measured in the Tower,
 * Aboda and a field: the same in all three), so where the camera does not turn the shadows are as they were; it is
 * turned into clip space with the game's camera each frame. PH_SUNWORLD=x,y,z for tests; PH_SUNSCREEN gives the old way */
static int st_sun_dir(float clip[3]) {
    static float w[3] = {2, 0, 0}; static int off = -1;
    if (off < 0) off = getenv("PH_SUNSCREEN") != NULL;
    if (off) return 0;
    if (w[0] > 1) { float a = 0.1185f, b = -0.3565f, c = -0.2829f; const char *e = getenv("PH_SUNWORLD");
                    if (e) sscanf(e, "%f,%f,%f", &a, &b, &c);
                    w[0] = a; w[1] = b; w[2] = c; }
    float c[12], p[16];
    if (!st_camera(c, p)) return 0;
    float v[3];
    for (int j = 0; j < 3; j++) v[j] = w[0] * c[j] + w[1] * c[3 + j] + w[2] * c[6 + j];   /* (into the camera's space: no move) */
    clip[0] = v[0] * p[0] + v[1] * p[4] + v[2] * p[8];
    clip[1] = v[0] * p[1] + v[1] * p[5] + v[2] * p[9];
    clip[2] = v[0] * p[3] + v[1] * p[7] + v[2] * p[11];   /* (w) */
    return 1;
}
static void st_camera_planes(void) {
    u32 fn = g_gen_rom_version == 1 ? 0x020764D4u : 0x020764A0u;
    if (rd32(fn) != 0xE92D4FF8u || rd32(fn + 4) != 0xE1A04000u || rd32(fn + 8) != 0xE59410ACu) return;   /* (not loaded) */
    u32 guards = rd32(fn + 0x1C8), table = rd32(fn + 0x1CC);
    if (guards - 0x02000000u >= 0x400000u || table - 0x02000000u >= 0x400000u) return;
    int wide3d_ext(void); int e = wide3d_ext(); if (e < 0) e = 0;
    /* (with sun shadows on, things up to a fifth of the picture's width past each side are drawn too: off the picture
     * the 3D drops them, but their shadows fall into it, and they came and went at the sides as the camera moved,
     * playtest 2026-12-19 in Castle Town; gl3d.c keeps their polygons for the shadow map) */
    extern int g_sun_shadows; if (g_sun_shadows) e += (256 + 2 * e) / 5;
    u32 w = 256u + 2u * (u32)e, k = (4096u * 192u + w / 2) / w;
    if (rd32(table + 4) != k || !(rd32(guards + 12) & 1) || !(rd32(guards + 8) & 1)) {
        wr32(table + 4, k); wr32(table, (k * k + 0x800u) >> 12);
        wr32(guards + 12, rd32(guards + 12) | 1u); wr32(guards + 8, rd32(guards + 8) | 1u);
    }
}

/* Train speed (Settings > Gameplay, an enhancement, off by default; the PH port has Sailing speed). The train takes its
 * target speed and acceleration for each lever notch from a speed preset, a table of six (TrainSpeedPreset in the
 * decomp: reverse, stop, slow, fast, each {speed, acceleration}, then +0x24 the slow-down), handed out by
 * func_ov026_02102924 (Rev 0 02102904, Rev 1 02102a24; three instructions and the table's address as their literal).
 * The game reads the preset it holds every frame, so the Default preset (the overworld's; index 0) is scaled in the
 * table while ov026 is loaded: reverse, slow and fast and their accelerations, and the slow-down, by the setting.
 * The Dark Realm's and the demon train fight's presets are left alone (their timing is the game's puzzle). Values
 * are written only over the DS's own (or this setting's last), so anything unexpected is left as it is. */
int g_train_speed = 100;
static void st_train_speed(void) {
    static const s32 k_ds[10] = {-143, 50, 0, 0, 115, 50, 193, 20, 0, 12};   /* the Default preset as the game has it */
    static const u8 k_scaled[10] = {1, 1, 0, 0, 1, 1, 1, 1, 0, 1};
    static int last = 100;
    u32 fn = g_gen_rom_version == 1 ? 0x02102A24u : 0x02102904u;
    if (rd32(fn) != 0xE59F1004u || rd32(fn + 4) != 0xE0810300u || rd32(fn + 8) != 0xE12FFF1Eu) return;   /* (ov026 not loaded) */
    u32 t = rd32(fn + 12);
    if (t - 0x02000000u >= 0x400000u) return;
    int want = g_train_speed < 100 ? 100 : g_train_speed > 300 ? 300 : g_train_speed;
    int ds = 1, ours = 1, same = 1;
    for (int i = 0; i < 10; i++) {
        s32 v = (s32)rd32(t + 4 * (u32)i);
        s32 o = k_scaled[i] ? (s32)((int64_t)k_ds[i] * last / 100) : k_ds[i];
        s32 w = k_scaled[i] ? (s32)((int64_t)k_ds[i] * want / 100) : k_ds[i];
        if (v != k_ds[i]) ds = 0;
        if (v != o) ours = 0;
        if (v != w) same = 0;
    }
    if (same || !(ds || ours)) return;
    for (int i = 0; i < 10; i++) if (k_scaled[i]) wr32(t + 4 * (u32)i, (u32)(s32)((int64_t)k_ds[i] * want / 100));
    last = want;
}

/* No dizziness (Settings > Gameplay, off by default; the Phantom Hourglass port's item 124 for Spirit Tracks). Link's
 * dizziness meter is a halfword at +0x30 of the object `*0x027E066C` (beside PlayerLinkActor; +4 the land record
 * 027E0478, +8 Link 027E05CC: checked before writing, so another revision's layout is left alone). Each roll adds 2,
 * +0x32 waits 15 frames before it drops by 1 a frame, and seven rolls in a row left Link standing dazed with stars for
 * about 3 s (measured in Aboda: the meter read 0, 2, 2, 4, 4, 6 over five quick rolls). With the setting on it is held
 * at 0 every frame. Found by diffing memory between rolls. */
static void st_no_dizzy(void) {
    extern int g_no_dizzy;
    static int env = -1; if (env == -1) { const char *e = getenv("PH_NODIZZY"); env = e ? atoi(e) != 0 : -2; }   /* (tests: 0 / 1) */
    if (env >= 0) g_no_dizzy = env;
    if (!g_no_dizzy || gs_mode() != GS_ADVENTURE) return;
    u32 o = rd32(0x027E066Cu);
    if (o < 0x02000000u || o >= 0x02400000u || rd32(o + 4) != 0x027E0478u || rd32(o + 8) != 0x027E05CCu) return;
    if ((s16)rd16(o + 0x30) > 0) wr16(o + 0x30, 0);
}
static int tb_where(void); static void tb_step(const AssistInput *in, const AssistInput *pv, u16 dn);   /* (the train boards, below) */
/* Sun shadows: cast and received only up to a reach from the camera (gl3d.c g_sun_reach_own, clip w). The sky is real
 * geometry in this game (a backdrop and cloud polygons, 80 to 200 from the camera in the opening), and it took the long
 * shadows of near things: dark wedges across it (playtest 2026-12-21 18:57, the opening on his card: "shadows are being
 * caused by geometry in the background casting a shadow that doesn't need one, such as skybox elements"). Measured: the
 * opening's train under 10, its scenery 20 to 60, the sky, clouds and far mountains 80 to 200; Aboda all within 40. On
 * the train 40 (the train, the track, what attacks and the scenery beside it; the cannon reaches 36), elsewhere 60. */
static void st_sun_reach(void) {
    extern float g_sun_reach_own;
    g_sun_reach_own = gs_mode() == GS_ADVENTURE && gs_is_train() ? 40.0f : 60.0f;
}
static void assist_st_apply_live(u16 *keys, u16 *ext, int *touch, int *tx, int *ty);
void assist_st_apply(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {   /* (clips.c: a clip records what this did; a replay puts that in instead) */
    int clips_assist(int phase, u16 *, u16 *, int *, int *, int *);
    if (clips_assist(0, keys, ext, touch, tx, ty)) return;
    assist_st_apply_live(keys, ext, touch, tx, ty);
    clips_assist(1, keys, ext, touch, tx, ty);
}
static void shop_prices_away(void);
static void assist_st_apply_live(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    st_sun_reach();
    shop_prices_away();
    { extern int g_text_speed, g_text_speed_pick; g_text_speed = g_text_speed_pick; }   /* (the menu's text speed; PH's
                                                                                * page-start pause is in assist.c) */
    {   /* sprites the port hides this frame: Zelda's remark box once the port shows her line (assist.c) */
        extern u32 g_obj_hide[2][4]; void assist_remark_box_hide(void);
        memset(g_obj_hide, 0, sizeof g_obj_hide);
        assist_remark_box_hide();
    }
    if (!getenv("PH_NOPLANES")) st_camera_planes();
    { extern int (*g_sun_anchor)(float clip[3]); g_sun_anchor = st_sun_anchor; }
    { extern int (*g_sun_dir)(float clip[3]); g_sun_dir = st_sun_dir; }
    st_train_speed();
    st_no_dizzy();
    { static int e = -1; if (e < 0) { const char *v = getenv("PH_FLX0"); e = 1; if (v) K_FL_X0 = atoi(v); v = getenv("PH_ZTALKH"); if (v) K_ZTALK_H = (float)atof(v); } }
    /* (the flute's pen and its legend belong to the flute's screen: put away, they go too. They were cleared only
     * where the touch-screen buttons are worked out, which stops once play is back, so the legend stayed: playtest) */
    if (!(gs_mode() == GS_ADVENTURE && gs_ui_mode() == 9)) fon = 0;
    { extern void (*g_tf_ctx_cb)(Cpu *c); void assist_st_shop_ctx(Cpu *c); g_tf_ctx_cb = assist_st_shop_ctx; }   /* (the shop's prices: textfont.c) */
    AssistInput in = g_assist, prev = g_prev;
    { extern int g_assist_mic; g_assist_mic = in.blow ? 1 : 0; }   /* Blow (L3 / B key): blowing into the microphone */
    g_prev = in;
    int mode = gs_mode(), ui = gs_ui_mode();
    if (g_train_board && tb_where() && !*touch) {   /* a train board: its own keys; the game's screens are the port's taps */
        u16 tdn = (u16)(g_pkeys & ~*keys); g_pkeys = *keys;
        if (!gs_ui_changing()) tb_step(&in, &prev, tdn);   /* (on the way in or out: shown, not worked) */
        *keys |= 0x03FF; *ext |= 3;
        g_nav = 0; g_focus = -1; g_focus_ok = 0; g_nchoice = 0; g_hint = NULL;
        goto tb_feed;
    }
    int assist_paused(void);
    int paused = assist_paused();
    int field = mode == GS_ADVENTURE && ui == 1 && !gs_ui_changing() && !paused;   /* (the pause screen: the DS's own buttons) */
    (void)ui;
    locate_link();
    if (field) st_counters(); else g_st_ntears = g_st_nkeys = 0;
    g_walk_m = 0;
    if (*touch) { script_clear(); g_focus = -1; g_focus_ok = 0; g_act.on = g_act.wait = 0; }   /* the mouse / pointer has the screen */
    if (!(mode == GS_FILESELECT)) g_name_on = 0;

    /* menus and the other touch-screen UIs: focus targets */
    /* (not on the rail map: no answers are asked there, and a station's 8x8 marker with the flags of its row of
     * stations beside it once passed for an answer's tail and bubble, hiding GO! / CANCEL after a route to
     * Rabbitland Rescue; nor on the rail map seen from the menu bar, UI 8: three places there passed for an answer, so
     * the ring held that one box and roll "picked" it, opening a place's map, and roll there came back: no way out) */
    if ((mode == GS_ADVENTURE && !gs_ui_changing() && ui != 3 && ui != 8) || mode == GS_FILESELECT) find_choices(); else g_nchoice = 0;
    {   /* (with 3D on both screens the game's two 2D engines trade screens every frame, and the touch screen's sprites are
         * read from the other engine on every second one: Tower of Spirits' lobby, "Do you want to go back to the
         * entrance?" lost its answers every other frame, so the focus came and went and the ring was drawn in the wrong
         * place. Answers just seen are kept through such a frame, as item 42's banner test does) */
        static Rect keep[4]; static int nkeep; static u64 kept_at;
        if (g_nchoice) { memcpy(keep, g_choice, sizeof keep); nkeep = g_nchoice; kept_at = g_frames; }
        else if (nkeep && g_frames - kept_at <= 2 && mode == GS_ADVENTURE && !gs_ui_changing() && ui != 3 && ui != 8 && !*touch)
            { memcpy(g_choice, keep, sizeof keep); g_nchoice = nkeep; }
        else nkeep = 0;
    }
    {   /* Answers up: Action held or pressed again and again from the text before them is not an answer. Mashing
         * Action through a conversation picked the first answer about a second after it showed, while the player was
         * still mashing (on the DS the answers want a touch, so a mashed button never answers; Phantom Tracks guards
         * the same). In play, the answers take Action only once it has been left alone for a quarter of a second
         * after they came up; a player who stops to read and then presses chooses at once. */
        static int had, armed; static u64 since, last_held;
        int held = in.action;
        if (g_nchoice && !had) { since = g_frames; armed = 0; }
        had = g_nchoice != 0;
        if (g_nchoice && !armed && g_frames - since >= 15 && g_frames - last_held >= 15) armed = 1;
        if (g_nchoice && mode == GS_ADVENTURE && !armed) in.action = 0;
        if (held) last_held = g_frames;
    }
    /* catching a rabbit (UI 17: the train stops, a rabbit hops about a field on the touch screen for a few seconds;
     * on the DS a tap throws the net there): no buttons to choose (the frame's corners and the clock are drawn
     * ones); Action throws at the rabbit ("Catch" over it) */
    int rabbit_ui = mode == GS_ADVENTURE && ui == 17 && !gs_ui_changing() && !paused;
    if (!(mode == GS_ADVENTURE && ui == 3)) g_nvia = 0;   /* (the waypoints belong to one visit of the rail map) */
    int nav = !*touch && !rabbit_ui && (g_nchoice || mode == GS_FILESELECT || (mode == GS_ADVENTURE && ui != 1 && ui > 0 && !gs_ui_changing()) || paused);   /* (the pause screen's two buttons: the gold ring) */
    if (nav != g_nav) { g_focus = -1; g_focus_ok = 0; g_frames_nav = 0; }
    g_nav = nav;
    u16 dn = (u16)(g_pkeys & ~*keys); g_pkeys = *keys;   /* D-pad presses this frame (the player's) */
    if (nav) {
        if (g_nchoice) {   /* answers: just them (B picks the last, as in Phantom Hourglass) */
            g_ntg = g_nchoice; memcpy(g_tg, g_choice, sizeof(Rect) * (size_t)g_nchoice);
        } else {
            find_targets();
            int on = name_screen();
            if (on && !g_name_on) { g_caps = g_shift = 0; g_typen = 0; g_focus = -1; }
            g_name_on = on;
            g_name_steady = on ? g_name_steady + 1 : 0;
            if (on) {   /* the keys, in reading order with the rest */
                name_targets();
                for (int i = 1; i < g_ntg; i++) for (int j = i; j > 0; j--) {
                    Rect a = g_tg[j - 1], b = g_tg[j];
                    int ay = (a.y0 + a.y1) / 2, by = (b.y0 + b.y1) / 2;
                    if (ay > by + 6 || (abs(ay - by) <= 6 && a.x0 > b.x0)) { g_tg[j - 1] = b; g_tg[j] = a; } else break;
                }
            } else g_typen = 0;
        }
        g_frames_nav++;
        /* The focus follows the thing, not its place in the list: buttons animate, flash and
         * are briefly missing (a pressed GO! is redrawn), so a focused button that vanishes is
         * remembered for a moment. A new screen (another UI, answers coming or going) starts on
         * its first button; a pop-up that appears over a settled screen (the rail map's GO! /
         * CANCEL) takes the focus. */
        {
            static Rect last[MAX_TG]; static int nlast, lost, lui = -99, lmode = -1, lch = -1, popped = -1000;
            int same = -1, newbtn = -1;
            for (int i = 0; i < g_ntg; i++) {
                if (g_focus_ok && abs(g_tg[i].x0 - g_focus_rect.x0) <= 4 && abs(g_tg[i].y0 - g_focus_rect.y0) <= 4 &&
                    abs(g_tg[i].x1 - g_focus_rect.x1) <= 6) same = i;
                int seen = 0;
                for (int j = 0; j < nlast && !seen; j++)
                    seen = abs(g_tg[i].x0 - last[j].x0) <= 4 && abs(g_tg[i].y0 - last[j].y0) <= 4 && abs(g_tg[i].x1 - last[j].x1) <= 4;
                int back = g_tg[i].x0 <= 8 && g_tg[i].y1 >= 176 && g_tg[i].x1 <= 48;   /* (the back arrow sliding in is no pop-up) */
                if (!seen && !back && newbtn < 0 && nlast && g_frames_nav > 20 && ui == 3 && g_tg[i].x1 - g_tg[i].x0 >= 40 && g_tg[i].x1 - g_tg[i].x0 <= 120 &&
                    g_tg[i].y1 - g_tg[i].y0 >= 20 && g_tg[i].y1 - g_tg[i].y0 <= 48) newbtn = i;   /* (a button: the place's name above them is no button) */
            }
            /* (or most of the buttons replaced, for a few frames running: the file screens keep one UI) */
            static Rect settled[MAX_TG]; static int nsettled, changed;
            int fresh = 0;
            for (int i = 0; i < g_ntg; i++) {
                int seen = 0;
                for (int j = 0; j < nsettled && !seen; j++)
                    seen = abs(g_tg[i].x0 - settled[j].x0) <= 4 && abs(g_tg[i].y0 - settled[j].y0) <= 4;
                fresh += !seen;
            }
            changed = g_ntg >= 2 && fresh * 2 > g_ntg ? changed + 1 : 0;
            int newscreen = g_frames_nav <= 1 || ui != lui || mode != lmode || g_nchoice != lch || changed >= 6;
            if (newscreen || !nsettled) { nsettled = g_ntg; memcpy(settled, g_tg, sizeof(Rect) * (size_t)g_ntg); changed = 0; }
            lui = ui; lmode = mode; lch = g_nchoice;
            if (newscreen) {
                g_focus = g_ntg ? 0 : -1;
                /* (a file screen's own file row at the top, with buttons under it: tapping it goes back) */
                if (mode == GS_FILESELECT && !g_nchoice && g_ntg > 1 && g_tg[0].x1 - g_tg[0].x0 >= 180 && g_tg[0].y0 < 40 && g_tg[1].y0 > g_tg[0].y0 + 20 && g_tg[1].x1 - g_tg[1].x0 < 180) g_focus = 1;
                if (mode == GS_ADVENTURE && ui == 6) {   /* the menu bar: start on its first item (the tab above it only folds it) */
                    int best = -1;
                    for (int i = 0; i < g_ntg; i++)
                        if (g_tg[i].y1 - g_tg[i].y0 <= 34 && g_tg[i].x1 - g_tg[i].x0 <= 34 && (best < 0 || g_tg[i].y0 > g_tg[best].y0 + 6 ||
                            (abs(g_tg[i].y0 - g_tg[best].y0) <= 6 && g_tg[i].x0 < g_tg[best].x0)) && i != back_target()) {
                            if (best < 0 || g_tg[i].y0 < 150) best = i;
                        }
                    if (best >= 0) g_focus = best;
                }
                if (mode == GS_ADVENTURE && ui == 16) {   /* the shop with a ware chosen (Buy beside Quit): start on Buy */
                    int nb = 0, right = -1;
                    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 140 && g_tg[i].x1 - g_tg[i].x0 >= 40) { nb++; if (right < 0 || g_tg[i].x0 > g_tg[right].x0) right = i; }
                    if (nb == 2) g_focus = right;
                }
                if (mode == GS_ADVENTURE && ui == 5)   /* a list (letters, ...): start on its first row, not the scroll arrow */
                    for (int i = 0; i < g_ntg; i++) if (g_tg[i].x1 - g_tg[i].x0 >= 150 && g_tg[i].y1 - g_tg[i].y0 <= 40) { g_focus = i; break; }
                if (mode == GS_ADVENTURE && ui == 5 && g_sheet_pal >= 0)   /* a letter: start on its page arrow (beside the page) */
                    for (int i = 0; i < g_ntg; i++) {
                        int cy = (g_tg[i].y0 + g_tg[i].y1) / 2;
                        if (cy > 50 && cy < 130 && (g_tg[i].x0 >= 200 || g_tg[i].x1 <= 56)) { g_focus = i; break; }
                    }
                lost = 0;
            } else if (newbtn >= 0 && (g_frames_nav - popped > 40 ||   /* (once per pop-up; its buttons come in a frame apart: the first in reading order) */
                       (g_focus_ok && abs(g_tg[newbtn].y0 - g_focus_rect.y0) <= 8 && g_tg[newbtn].x0 < g_focus_rect.x0))) {
                g_focus = newbtn; lost = 0; popped = g_frames_nav;
            }
            else if (same >= 0) { g_focus = same; lost = 0; }
            else if (g_focus_ok && ++lost < 20) g_focus = -2;   /* (remembered: g_focus_rect) */
            else { g_focus = g_ntg ? 0 : -1; lost = 0; }
            if (g_ntg) { nlast = g_ntg; memcpy(last, g_tg, sizeof(Rect) * (size_t)g_ntg); }
        }
        if (g_focus >= g_ntg) g_focus = -1;
        if (mode == GS_ADVENTURE && ui == 16 && shop_btn_st(0) >= 0 && (g_focus < 0 || g_focus >= g_ntg || g_tg[g_focus].y0 < 140))
            g_focus = shop_btn_st(0);   /* (a ware picked: the ring stays on Buy or Quit; Action on another ware there picked it in the
                                         * port's mind but not the game's) */
        if (mode == GS_ADVENTURE && ui == 16) {   /* the shop: a ware chosen, Buy comes in beside Quit: the ring goes to Buy */
            static int lastb; int nb = 0, right = -1;
            for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 140 && g_tg[i].x1 - g_tg[i].x0 >= 40) { nb++; if (right < 0 || g_tg[i].x0 > g_tg[right].x0) right = i; }
            if (nb == 2 && lastb == 1 && right >= 0) g_focus = right;
            /* (put back: the ring goes back to the ware that was put down, not the first) */
            if (nb == 1 && lastb == 2 && g_sv_pick >= 0 && ware_target(g_sv_pick) >= 0) g_focus = ware_target(g_sv_pick);
            if (nb) lastb = nb;
        }
        if (mode == GS_ADVENTURE && ui == 3) {   /* the rail map's GO! / CANCEL: whenever they are up, the focus is on one */
            int go = -1, onpair = 0;
            for (int i = 0; i < g_ntg; i++) {
                int w = g_tg[i].x1 - g_tg[i].x0, h = g_tg[i].y1 - g_tg[i].y0;
                if (w < 50 || w > 90 || h < 24 || h > 50 || g_tg[i].y0 < 80 || g_tg[i].y0 > 130) continue;
                if (g_tg[i].x0 < 120 && go < 0) go = i;
                if (i == g_focus) onpair = 1;
            }
            if (go >= 0 && !onpair) g_focus = go;
            /* (when the pair comes up, the ring starts on GO!: the pop-up rule above can't always tell, as a GO! button
             * touching Link's train icon under it is read taller than a button: 74x50 on htw 7-1's route to the Snow
             * Sanctuary, so CANCEL took the ring and Action dropped the route) */
            static int pair_up; int up = go >= 0 && g_ntg >= 2;
            if (up && !pair_up) g_focus = go;
            pair_up = up;
        }
        int dx = 0, dy = 0;
        static int sdir;   /* the stick as a D-pad: one step per push */
        int s = in.walk_x > 0.6f ? 1 : in.walk_x < -0.6f ? 2 : in.walk_y > 0.6f ? 3 : in.walk_y < -0.6f ? 4 : 0;
        if (s && s != sdir) { dx = s == 1 ? 1 : s == 2 ? -1 : 0; dy = s == 3 ? 1 : s == 4 ? -1 : 0; }
        sdir = s;
        if (dn & 0x10) dx = 1; if (dn & 0x20) dx = -1; if (dn & 0x40) dy = -1; if (dn & 0x80) dy = 1;
        /* the shop board (single.c's ledger): the stick and D-pad go down and up its list of wares; its clicks */
        { extern int g_shop_ledger;
          if (mode == GS_ADVENTURE && ui == 16 && g_shop_ledger && dy && shop_btn_st(0) < 0 && g_sw_n) {   /* (no ware picked: Quit alone) */
              int at = -1; for (int i = 0; i < g_sw_n; i++) if (ware_target(i) == g_focus && g_focus >= 0) at = i;
              int to = at < 0 ? (dy < 0 ? g_sw_n - 1 : 0) : at + dy;   /* (from Leave: up to the last) */
              if (to >= 0 && to < g_sw_n && ware_target(to) >= 0) g_focus = ware_target(to);
              else if (to >= g_sw_n && shop_btn_st(1) >= 0) g_focus = shop_btn_st(1);   /* (below the last: Leave) */
              dx = dy = 0;
          }
          if (mode == GS_ADVENTURE && ui == 16 && g_shop_click && g_nscript == 0 && !*touch) {
              int w = g_shop_click - 1, b = -1; g_shop_click = 0;
              if (w == 102) g_shop_a = 6;   /* (Continue: the DS's A turns the shopkeeper's page) */
              else if (w >= 100) b = shop_btn_st(w == 101);
              else if (w < g_sw_n) { b = ware_target(w); g_sv_pick = w; }
              if (b >= 0 && b < g_ntg) { g_focus = b; g_focus_rect = g_tg[b]; tap((g_tg[b].x0 + g_tg[b].x1) * 0.5f, (g_tg[b].y0 + g_tg[b].y1) * 0.5f); }
          } }
        if (g_shop_a > 0) { g_shop_a--; *keys &= (u16)~1u; }
        if ((dx || dy) && g_ntg && !(mode == GS_ADVENTURE && ui == 9)) g_focus = step_focus(g_focus >= 0 ? g_focus : 0, dx, dy);
        if (g_ntg) *keys |= 0xF0;   /* (the D-pad moves the focus, not the game's) */
        if (mode == GS_ADVENTURE && ui == 9 && !g_nchoice) {   /* the Spirit Flute */
            /* On the DS the pipes are slid along under the mouthpiece with the stylus HELD (the
             * pipe stays chosen only while the stylus is down) and the player blows into the
             * microphone. Here each pipe has a button, as the ocarina in Ocarina of Time 3D (playtest):
             * left to right LB, X, Y, A, B, RB; holding one slides that pipe under the mouthpiece and
             * blows. The stick / D-pad also slide (37 px a pipe, the pipes' spacing) with Blow to
             * blow, as before. Menu puts the flute away (the back arrow). Pipes 0..5, the third
             * (2) is under the mouthpiece when the flute comes up. */
            /* a message box on the touch screen (the duets' lessons): Action or roll turns its page with a tap on it, the pen
             * lifted first (the pen held for the pipes is no tap); the pipes wait while it is up */
            { int mb[4]; static int mb_wait;
              if (assist_st_touch_msgbox(mb)) {
                  if (((in.action && !prev.action) || (in.roll && !prev.roll)) && !mb_wait) {
                      int cx = (mb[0] + mb[2]) / 2, cy = (mb[1] + mb[3]) / 2;
                      script_clear(); push(0, 0, 0, 6); push(1, cx, cy, 4); push(0, 0, 0, 6); mb_wait = 16;
                  }
                  if (mb_wait > 0) mb_wait--;
                  *keys |= 0x200 | 0x100 | 3;
                  in.action = prev.action = in.roll = prev.roll = 0;
                  g_focus = -1; g_focus_ok = 0;
                  goto flute_done;
              }
              mb_wait = 0; }
            int note = -1;
            if (*keys & 0x200 ? 0 : 1) note = 0;   /* LB (DS L) */
            if (in.slash) note = 1;
            if (in.spin) note = 2;
            if (in.action) note = 3;
            if (in.roll) note = 4;
            if (in.item) note = 5;
            /* A tap plays its whole note (nightly 11): the game counts a note once the pipe stands under the mouthpiece (the row
             * slides there in about 4 frames) and it has heard about 6 frames of blowing, so a tap shorter than about 10 frames
             * was lost and the duets went "Don't get distracted" for a player who tapped in time. A new press is kept for
             * FL_TAP frames of blowing (or FL_TAP_MAX frames in all); a longer hold plays on as before. */
            enum { FL_TAP = 10, FL_TAP_MAX = 30 };
            static int lat_note = -1, lat_left, lat_blown, last_held = -1;
            if (note >= 0 && note != last_held) { lat_note = note; lat_left = FL_TAP_MAX; lat_blown = 0; }
            last_held = note;
            if (note < 0 && lat_note >= 0 && lat_left > 0 && lat_blown < FL_TAP) note = lat_note;
            if (lat_left > 0) lat_left--; else lat_note = -1;
            *keys |= 0x200 | 0x100 | 3;   /* (the note buttons are notes here) */
            /* The pen stays down while the flute is up (a pen put down later, for a note, wasn't always taken: the row stayed
             * at rest), and the row follows its moves. Where the row is held from the pen is measured from the upper
             * screen's sprites (pipe 3's middle less the pen's x: 19 px off when the pen went down while the row still slid
             * in), and the pen is put where the chosen pipe's middle is under the line. It was put 37 px a pipe from where it
             * went down, which left the line on a pipe's edge, where a note could slip to its neighbour (playtest) */
            static int grab = 4, last_m3 = -9999, same, ok_seen, pen_still;
            if (!fon) { fon = 1; foff = 0; fx = 128; g_fl_sel = 2; grab = 4; last_m3 = -9999; same = 0; ok_seen = 0; pen_still = 0; lat_note = -1; lat_left = 0; }
            if (note >= 0) g_fl_sel = note;
            else {
                if (dx < 0 && g_fl_sel > 0) g_fl_sel--;
                if (dx > 0 && g_fl_sel < 5) g_fl_sel++;
            }
            int play = note >= 0 || in.blow;
            float want = (float)(K_FL_X0 - 37 * g_fl_sel - grab);
            if (want < 2) want = 2; if (want > 253) want = 253;
            foff = (int)want - 128;
            { float step = note >= 0 ? 64.0f : 8.0f, was = fx; fx += (want - fx) > step ? step : (want - fx) < -step ? -step : (want - fx);
              pen_still = fx == was ? pen_still + 1 : 0; }
            g_fl_blow = play;
            /* the row as the upper screen's sprites show it (with 3D on both screens engine A shows them every other frame) */
            int fo = 99, m3 = -9999, on = flute_on_pipe(&fo, &m3);
            if (m3 != -9999) {
                same = m3 == last_m3 ? same + 1 : 0; last_m3 = m3;
                /* (the row eases to the pen and swings past it before it settles, moving every other frame: only a row that has
                 * stood for a while, under a pen that has stood longer, is measured) */
                if (same >= 6 && pen_still >= 24) { int g = m3 - (int)lrintf(fx); if (abs(g) < 200) grab = g; }
                /* A pen too far from the row to bring the chosen pipe under the line (nightly 14, Rael's duet): each of the
                 * Lokomo's turns puts the row back at rest while the pen stays down, and a pen left at the far right by a
                 * last note on LB then held the row 89 px from it; the first pipes were out of the pen's reach (the pen can
                 * only go to x 253), so a song starting on LB failed every turn. The pen is lifted and put down again
                 * where the row stands (as when the flute comes up), which gives the row a reach to every pipe again. */
                float need = (float)(K_FL_X0 - 37 * g_fl_sel - grab);
                if ((need > 253 || need < 2) && same >= 2 && g_nscript == 0) {
                    int nx = m3 + 14; if (nx < 2) nx = 2; if (nx > 253) nx = 253;
                    script_clear(); push(0, 0, 0, 2); push(1, nx, 120, 2);
                    fx = (float)nx; grab = m3 - nx; pen_still = 0; same = 0;
                }
            }
            if (on >= 0) ok_seen = on == g_fl_sel && abs(fo) <= 8;
            { static int lg = -1; if (lg < 0) lg = getenv("PH_FLLOG") != NULL;
              if (lg) fprintf(stderr, "[flute] f%llu note %d sel %d fx %.0f want %.0f m3 %d same %d grab %d on %d fo %d\n", (unsigned long long)g_frames, note, g_fl_sel, fx, want, m3, same, grab, on, fo); }
            /* blown only once the row stands with the line on that pipe (the row trails the pen; blown on the way, the pipes
             * it passed sounded first) */
            if (note >= 0 && fabsf(want - fx) < 1 && ok_seen) { extern int g_assist_mic; g_assist_mic = 1; if (note == lat_note) lat_blown++; }
            static int leaving;
            if (in.menu && !prev.menu) {   /* put it away: lift the pen (the back arrow only shows with the
                                            * pen up, sliding in), then tap the arrow */
                leaving = 90; script_clear(); push(0, 0, 0, 24); push(1, 16, 176, 6); push(0, 16, 176, 3);
            } else if (leaving > 0) leaving--;
            else if (g_nscript == 0 && !*touch) { *touch = 1; *tx = (int)lrintf(fx); *ty = 120; }
            in.action = prev.action = in.roll = prev.roll = 0;
            g_focus = -1; g_focus_ok = 0;   /* (no ring: the pipes are the thing) */
            flute_done:;
        } else fon = 0;
        /* the map view (UI 2, from the menu bar's Map): notes. As Phantom Hourglass's map pen: the stick moves a pen
         * cursor (slow near the middle of the stick for detail, fast at the rim), Action held is the pen on the paper
         * (it also presses the buttons under it), Slash switches Memo / Erase (the left column's two tools), Spin
         * draws a straight line (first press marks the start, the second draws to the cursor), roll cancels a line,
         * else goes back (the arrow at the bottom left). */
        /* The Crested Doors' panel (UI 7, "draw the symbol that sleeps in this room") is drawn the same way: the pen,
         * the straight line, roll to cancel a line (the door has no tools) */
        if (mode == GS_ADVENTURE && (ui == 2 || ui == 7) && !g_nchoice && !g_msg_box && !*touch) {
            if (!g_mp.on || g_mp.ui != ui) { g_mp.on = 1; g_mp.x = 128; g_mp.y = 96; g_mp.line = 0; g_mp.ui = ui; }
            float wx = in.walk_x, wy = in.walk_y, wm = sqrtf(wx * wx + wy * wy);
            if (wm > 0.12f) {
                float mm = wm > 1 ? 1 : wm, sp = 0.35f + 4.2f * powf(mm, 2.2f);   /* DS px a frame */
                g_mp.x = fminf(fmaxf(g_mp.x + wx / wm * sp, 1), 254); g_mp.y = fminf(fmaxf(g_mp.y + wy / wm * sp, 1), 190);
            }
            if (ui == 7 && in.spin && !prev.spin) {
                /* a symbol is judged when the pen lifts, so straight lines here make one stroke: the first press
                 * puts the pen down at the cursor, each press after draws straight to the cursor, the pen staying
                 * down at the corner in between; roll (or Action let go) lifts it */
                if (!g_mp.line) { g_mp.line = 1; g_mp.lx = g_mp.x; g_mp.ly = g_mp.y; pen_up_first(); push(1, g_mp.x, g_mp.y, 3); }
                else {
                    float dx = g_mp.x - g_mp.lx, dy = g_mp.y - g_mp.ly;
                    int n = (int)(sqrtf(dx * dx + dy * dy) / 4) + 2; if (n > 80) n = 80;
                    for (int i = 1; i <= n; i++) push(1, g_mp.lx + dx * i / n, g_mp.ly + dy * i / n, 1);
                    push(1, g_mp.x, g_mp.y, 2);
                    g_mp.lx = g_mp.x; g_mp.ly = g_mp.y;
                }
            } else if (ui == 7 && g_mp.line && in.roll && !prev.roll) {
                push(1, g_mp.lx, g_mp.ly, 1); push(0, g_mp.lx, g_mp.ly, 3); g_mp.line = 0;   /* (the stroke ends: the door judges it) */
            } else if (g_nscript == 0) {   /* (a symbol's straight lines above go on while one is still being drawn: they queue) */
                if (in.slash && !prev.slash && ui == 2) {   /* the left column's two tools: tap the one not pressed last */
                    int a = -1, b = -1;
                    for (int i = 0; i < g_ntg; i++) {
                        if (g_tg[i].x1 > 48 || g_tg[i].y0 > 120 || g_tg[i].x1 - g_tg[i].x0 < 10) continue;
                        if (a < 0 || g_tg[i].y0 < g_tg[a].y0) { b = a; a = i; }
                        else if (b < 0 || g_tg[i].y0 < g_tg[b].y0) b = i;
                    }
                    g_mp.tool ^= 1;
                    if (a >= 0 && b >= 0) { const Rect *t = &g_tg[g_mp.tool ? b : a]; push(1, (t->x0 + t->x1) * 0.5f, (t->y0 + t->y1) * 0.5f, 4); push(0, 0, 0, 3); }
                    else { push(1, 14, g_mp.tool ? 85 : 40, 4); push(0, 0, 0, 3); }
                } else if (ui == 7 && g_mp.line) {
                    /* the pen rests on the last corner; Action held draws on from there (the cursor's way) */
                    *touch = 1;
                    if (in.action) { *tx = (int)lroundf(g_mp.x); *ty = (int)lroundf(g_mp.y); g_mp.lx = g_mp.x; g_mp.ly = g_mp.y; }
                    else { *tx = (int)lroundf(g_mp.lx); *ty = (int)lroundf(g_mp.ly); }
                } else if (in.spin && !prev.spin) {
                    if (!g_mp.line) { g_mp.line = 1; g_mp.lx = g_mp.x; g_mp.ly = g_mp.y; }
                    else {   /* the stroke, at about 3 px a frame */
                        float dx = g_mp.x - g_mp.lx, dy = g_mp.y - g_mp.ly;
                        int n = (int)(sqrtf(dx * dx + dy * dy) / 3) + 2; if (n > 80) n = 80;
                        push(0, 0, 0, 2); push(1, g_mp.lx, g_mp.ly, 3);
                        for (int i = 0; i <= n; i++) push(1, g_mp.lx + dx * i / n, g_mp.ly + dy * i / n, 1);
                        push(1, g_mp.x, g_mp.y, 2); push(0, 0, 0, 2);
                        g_mp.line = 0;
                    }
                } else if (in.roll && !prev.roll) {
                    if (g_mp.line) g_mp.line = 0;
                    else { int b = back_target(); if (b >= 0) tap((g_tg[b].x0 + g_tg[b].x1) * 0.5f, (g_tg[b].y0 + g_tg[b].y1) * 0.5f); else tap(14, 178); }
                } else if (in.action) { *touch = 1; *tx = (int)lroundf(g_mp.x); *ty = (int)lroundf(g_mp.y); }
            }
            g_mp.drawing = in.action && g_nscript == 0;
            in.action = prev.action = in.roll = prev.roll = 0;
            g_focus = -1; g_focus_ok = 0;   /* (no ring: the pen is the thing) */
        } else g_mp.on = 0;
        /* the rail map's first lessons ("There's something strangely powerful about the rail map ...": a message box of
         * sprites on the touch screen, over the map; playtest 2026-12-19: "it overlaps with the rail map where the player
         * has control already but can't exit the dialogue"): while it is up the map's ring and its route controls stand
         * down, and Action or roll turn its page with a tap on it, the pen lifted first, as the duets' lessons */
        { int mb[4]; static int mb_wait;
          if (mode == GS_ADVENTURE && ui == 3 && assist_st_touch_msgbox(mb)) {
              if (((in.action && !prev.action) || (in.roll && !prev.roll)) && !mb_wait && g_nscript == 0) {
                  int cx = (mb[0] + mb[2]) / 2, cy = (mb[1] + mb[3]) / 2;
                  script_clear(); push(0, 0, 0, 6); push(1, cx, cy, 4); push(0, 0, 0, 6); mb_wait = 16;
              }
              if (mb_wait > 0) mb_wait--;
              in.action = prev.action = in.roll = prev.roll = in.spin = prev.spin = 0;
              g_focus = -1; g_focus_ok = 0; g_rail_lesson = g_frames;
          } else mb_wait = 0; }
        if (g_msg_box && !g_nchoice && !g_name_on) {   /* a message: Action / B turn the page, nothing else is live */
            if (in.action) *keys &= (u16)~1u;
            if (in.roll) *keys &= (u16)~2u;
            in.action = prev.action = in.roll = prev.roll = 0;
        }
        if (in.action && !prev.action && (g_focus >= 0 || g_focus == -2) && g_nscript == 0) {
            if (mode == GS_ADVENTURE && ui == 16) for (int i = 0; i < g_sw_n; i++) if (g_focus >= 0 && ware_target(i) == g_focus) g_sv_pick = i;   /* (the ware picked) */
            const Rect *t = g_focus >= 0 ? &g_tg[g_focus] : &g_focus_rect;
            float cx = (t->x0 + t->x1) * 0.5f, cy = (t->y0 + t->y1) * 0.5f, trx, try_;
            /* the rail map: a station (not the train, not a button) gets a route drawn to it */
            int jn = mode == GS_ADVENTURE && ui == 3 && g_focus >= 0 ? junc_at(t) : -1;
            if (jn >= 0) via_toggle(cx, cy);   /* a fork: a waypoint (again: not) */
            else {
                int routed = mode == GS_ADVENTURE && ui == 3 && !g_nchoice && g_focus >= 0 && back_target() != g_focus && rail_train(&trx, &try_) &&
                             (fabsf(cx - trx) > 12 || fabsf(cy - try_) > 12) && t->y1 - t->y0 <= 36 && t->x1 - t->x0 <= 36 && rail_route(trx, try_, cx, cy);   /* (stations are icons; GO! and CANCEL are wider) */
                if (!routed) press_at(cx, cy);
            }
        }
        if (mode == GS_ADVENTURE && ui == 3 && g_nscript == 0 && in.spin && !prev.spin && g_focus >= 0) {   /* Spin on a station: a waypoint */
            const Rect *t = &g_tg[g_focus]; float trx, try_;
            if (junc_at(t) < 0 && back_target() != g_focus && t->y1 - t->y0 <= 36 && t->x1 - t->x0 <= 36 && rail_train(&trx, &try_))
                via_toggle((t->x0 + t->x1) * 0.5f, (t->y0 + t->y1) * 0.5f);
        }
        if (mode == GS_ADVENTURE && ui == 3 && g_nscript == 0 && in.roll && !prev.roll && g_nvia) {   /* roll: the waypoints go first, then back */
            g_nvia = 0; in.roll = prev.roll = 0;
        }
        if (g_name_on && g_nscript == 0) {   /* the keyboard: typed letters, B deletes, Start is OK */
            if (g_typen && g_name_steady >= 30) { char c = g_typeq[0]; memmove(g_typeq, g_typeq + 1, (size_t)--g_typen); script_clear(); name_type(c); }
            else if (in.roll && !prev.roll) { script_clear(); name_type('\b'); in.roll = 0; }
            else if (dn & 8) { script_clear(); name_type('\n'); *keys |= 8; }
        }
        if (in.roll && !prev.roll && g_nscript == 0 && g_nchoice) { const Rect *t = &g_tg[g_nchoice - 1]; tap((t->x0 + t->x1) * 0.5f, (t->y0 + t->y1) * 0.5f); }
        else if (in.roll && !prev.roll && g_nscript == 0) {
            int b = back_target();
            if (b >= 0) tap((g_tg[b].x0 + g_tg[b].x1) * 0.5f, (g_tg[b].y0 + g_tg[b].y1) * 0.5f);
            else if (mode == GS_ADVENTURE && ui == 6) *ext &= (u16)~2u;   /* (the menu bar: the DS's Y folds it, as it opened it; B would open the map) */
            else *keys &= (u16)~2u;   /* no arrow: the DS's B */
        }
        /* the menu bar: Menu folds it away again, as it opened it (a PC menu key toggles) */
        else if (in.menu && !prev.menu && g_nscript == 0 && mode == GS_ADVENTURE && ui == 6) {
            int b = back_target();
            if (b >= 0) tap((g_tg[b].x0 + g_tg[b].x1) * 0.5f, (g_tg[b].y0 + g_tg[b].y1) * 0.5f);
            else *ext &= (u16)~2u;
        }
        if (g_focus >= 0) { g_focus_rect = g_tg[g_focus]; g_focus_ok = 1; }
        else if (g_focus == -1) g_focus_ok = 0;
        /* nothing to choose (a message waiting for a press: "File created.", a warning): the DS's A / B */
        if (!g_ntg && !g_name_on && !g_msg_box) { if (in.action) *keys &= (u16)~1u; if (in.roll) *keys &= (u16)~2u; }
        g_hint = "choose";
    }

    int riding = field && !nav && !*touch && gs_is_train();
    if (riding) g_riding_at = g_frames;
    {   /* (st-native.log: on the train and its rail map, each Action press and each push of the look stick, with what
         * the port made of it, up to 150 a session. Playtest 2026-12-21: after the Collection the right stick, Action
         * and choosing a station sometimes did nothing, and the harness's runs don't show it) */
        static int lines; static int was_look;
        int look = in.cam_x * in.cam_x + in.cam_y * in.cam_y > 0.0625f;
        int ontrain = mode == GS_ADVENTURE && (gs_is_train() || ui == 3);
        if (ontrain && lines < 150 && ((in.action && !prev.action) || (look && !was_look) || (in.item && !prev.item))) {
            lines++;
            fprintf(stderr, "[train-input] f%llu %s: ui %d%s field %d nav %d touch %d script %d riding %d focus %d/%d choices %d look %d whistle %d paused %d\n",
                    (unsigned long long)g_frames, in.action && !prev.action ? "Action" : look && !was_look ? "look" : "Route",
                    ui, gs_ui_changing() ? " (changing)" : "", field, nav, *touch, g_nscript, riding, g_focus, g_ntg, g_nchoice,
                    g_tr.look, g_tr.whistle, paused);
        }
        was_look = look;
        /* (and each push of the lever, up or down, by the D-pad or either stick, with the lever's notch then and 30 frames
         * later. Playtest 2026-12-21 18:19, an Xbox controller's left stick: "When the train goes into reverse, it gets
         * stuck"; the harness's stick and D-pad shift out of reverse everywhere tried) */
        static int sdir, after, from, lv;
        int sd = in.walk_y < -0.6f ? 1 : in.walk_y > 0.6f ? 2 : 0;
        int push = (sd && sd != sdir) || (dn & 0xC0) || (in.tr_fast && !prev.tr_fast) || (in.tr_slow && !prev.tr_slow);
        sdir = sd;
        if (ontrain && push && lv < 200) {
            lv++; from = train_notch(); after = 30;
            fprintf(stderr, "[train-lever] f%llu %s (%s): notch %d, ui %d%s field %d nav %d touch %d script %d riding %d look %d "
                    "whistle %d stick %.2f,%.2f cam %.2f,%.2f\n", (unsigned long long)g_frames,
                    sd == 1 || (dn & 0x40) || in.tr_fast ? "up" : "down", sd ? "stick" : (dn & 0xC0) ? "D-pad" : "train key",
                    from, ui, gs_ui_changing() ? " (changing)" : "", field, nav, *touch, g_nscript, riding, g_tr.look,
                    g_tr.whistle, in.walk_x, in.walk_y, in.cam_x, in.cam_y);
        } else if (after > 0 && --after == 0)
            fprintf(stderr, "[train-lever] f%llu   30 frames on: notch %d (was %d), riding %d script %d\n", (unsigned long long)g_frames,
                    train_notch(), from, riding, g_nscript);
    }
    if (riding) { train_frame(&in, &prev, keys, dn, touch, tx, ty); g_hint = "train"; }
    else { g_tr.whistle = g_tr.look = 0; g_tr.want = 0; g_xh.on = 0; }
    /* the field: walking, the action button, the sword */
    /* Item button (Settings > Gameplay): Toggle: a press readies the item and aims as holding it does, the next
     * press uses it (two quick presses: used at once, ahead). For players who can't hold a button down. */
    AssistInput iin = in, iprev = prev;
    {   extern int g_item_toggle; static int tog, tog_prev;
        if (g_item_toggle) {
            if (in.item && !prev.item) tog = !tog;
            if (!field || nav || riding) tog = 0;
            iprev.item = tog_prev; iin.item = tog; tog_prev = tog;
        } else tog = tog_prev = 0;
    }
    int aiming = field && !nav && !riding && (!*touch || g_aim.on) && item_frame(&iin, &iprev, keys, touch, tx, ty);
    if (!field || nav || riding) { g_aim.on = 0; }
    g_st_prompt_verb = NULL;
    if (rabbit_ui && !*touch && g_nscript == 0) {
        static float px, py; static int seen;
        float fx_, fy_;
        if (train_target() && g_tr.rabbit) {
            /* (the net lands where the tap meets the ground: aim at its feet, not the marker's spot above it) */
            u32 a = g_tr.tgt;
            if (st_project(q12(rd32(a + 4)), q12(rd32(a + 8)), q12(rd32(a + 12)), &fx_, &fy_)) { g_tr.tx = fx_; g_tr.ty = fy_; }
            /* where it will be when the net comes down: it hops, so aim ahead along its way (K_NET_LEAD) */
            static float vx, vy;   /* (its way across the screen, per frame, smoothed over its hops) */
            if (seen) { vx = vx * 0.85f + (g_tr.tx - px) * 0.15f; vy = vy * 0.85f + (g_tr.ty - py) * 0.15f; } else vx = vy = 0;
            px = g_tr.tx; py = g_tr.ty; seen = 1;
            float ax = fminf(fmaxf(px + vx * K_NET_LEAD, 8), 248), ay = fminf(fmaxf(py + vy * K_NET_LEAD, 8), 184);
            g_st_prompt_x = px; g_st_prompt_y = py - 16; g_st_prompt_verb = "Catch";
            if (in.action && !prev.action) tap(ax, ay);
        } else {   /* (caught, or before it hops out: the message's page turns with the DS's A / B) */
            seen = 0;
            if (in.action) *keys &= (u16)~1u;
            if (in.roll) *keys &= (u16)~2u;
        }
        g_hint = "rabbit";
    }
    if (riding && !g_nscript && train_target()) { g_st_prompt_x = g_tr.tx; g_st_prompt_y = g_tr.my - 10; g_st_prompt_verb = g_tr.rabbit ? "Catch" : "Fire"; }
    int zelda = field && !nav && !riding && !aiming && !*touch && zelda_frame(&in, &prev, keys, touch, tx, ty);
    if (!field || nav || riding) { g_zl.hold = 0; g_zl.has_view = 0; g_zd.push = 0; if (g_zp.on) g_zp.on = 0; g_zp.arm = 0; }   /* (her mode is kept through a message or a menu) */
    if (zelda) g_hint = "zelda";
    int blk = field && !nav && !riding && !aiming && !zelda && blk_frame(&in, &prev, keys, touch, tx, ty);
    if (!field || nav || riding) g_blk.on = 0;
    if (blk) g_hint = "block";
    else if (field && !nav && !*touch && !riding && !aiming) {
        {   /* what Action acts on, and its prompt */
            float lx, ly, lz, la;
            u32 pm = rd32(ST_PLAYERS);
            int cut = in_ram(pm) && in_ram(rd32(pm + 0x3C));   /* (a cutscene's own positions) */
            float wm = sqrtf(in.walk_x * in.walk_x + in.walk_y * in.walk_y);
            float sdx = wm > 0.3f ? in.walk_x / wm : g_fx, sdy = wm > 0.3f ? in.walk_y / wm : g_fy;
            int free_ = !cut && g_link_ok && link_world(&lx, &ly, &lz, &la) && !st_talking();
            u32 held = free_ ? st_carried(lx, ly, lz) : 0;
            g_act_carry = held;
            /* (not while Zelda has the stick or her path is being drawn: Link's target tapped then hands the game back to
             * him. Playtest: "Pressing A still seems to switch back to Link when playing as phantom Zelda") */
            if (free_ && !held && !zelda) st_choose_target(lx, ly, lz, sdx, sdy);
            else { g_st_tgt.verb = SV_NONE; g_st_tgt_frames = 0; }
            float px, py;
            if (held && !zelda && g_nscript == 0 && st_project(lx, ly + 2.3f, lz, &px, &py)) {   /* carrying: Action throws (a tap ahead) */
                g_st_prompt_x = px; g_st_prompt_y = py; g_st_prompt_verb = k_sverb[SV_THROW];
            } else if (g_st_tgt.verb && g_st_tgt_frames >= 2 && g_nscript == 0 && st_project(g_st_tgt.x, g_st_tgt.y + g_st_tgt.head, g_st_tgt.z, &px, &py)) {
                g_st_prompt_x = px; g_st_prompt_y = py; g_st_prompt_verb = k_sverb[g_st_tgt.verb];
            }
        }
        /* a message while Link isn't the player's (his control hasn't run) or the camera is away from him: the
         * DS's A / B turn the page. (A tap "in front of Link" then lands wherever his off-screen place clamps to:
         * playtest, a guard's talk about a tunnel with the camera on the wall, the tap opened the menu bar and
         * the talk never went on.) */
        int away = st_talking() || g_lsx < 0 || g_lsx > 255 || g_lsy < 0 || g_lsy > 191;
        if (away && g_nscript == 0 && !g_st_tgt.verb && !g_st_prompt_verb) {
            if (!zelda || st_talking()) {   /* (Zelda has the stick: no DS buttons for Link) */
                if (in.action) *keys &= (u16)~1u;
                if (in.roll) *keys &= (u16)~2u;
            }
        }
        else if (g_nscript == 0 && !zelda) {   /* (Link's buttons: not while Zelda has the stick, where Action is hers) */
            float tx_, ty_;
            if ((in.slash && !prev.slash) || (in.spin && !prev.spin) || (in.roll && !prev.roll)) g_act.on = g_act.wait = 0;   /* (another move instead) */
            if (in.action && !prev.action && g_st_tgt.verb && st_project(g_st_tgt.x, g_st_tgt.y + g_st_tgt.tap_h, g_st_tgt.z, &tx_, &ty_)) {
                if (g_st_tgt.verb == SV_GRAB) { blk_snapshot(); g_blk.on = 1; g_blk.gone = 0; g_blk.seen = 0; g_blk.ref = g_st_tgt.ref; }
                if (g_st_tgt.verb == SV_RIDE) g_ride_retry = 45;   /* (from further back he only walks to the edge: a second tap jumps) */
                /* the thing the prompt is over: the game walks Link to it and acts, as for a stylus tap */
                act_commit(g_st_tgt.x, g_st_tgt.y + g_st_tgt.tap_h, g_st_tgt.z);
            }
            else if (in.action && !prev.action && g_st_prompt_verb == k_sverb[SV_THROW]) {   /* a throw: the way the stick points, else ahead */
                float wm2 = sqrtf(in.walk_x * in.walk_x + in.walk_y * in.walk_y);
                float ux = wm2 > 0.3f ? in.walk_x / wm2 : g_fx, uy = wm2 > 0.3f ? in.walk_y / wm2 : g_fy;
                act_throw(ux, uy);
            }
            else if (in.action && !prev.action && !zelda_at(g_lsx + g_fx * 32, g_lsy + g_fy * 32))
                tap(g_lsx + g_fx * 32, g_lsy + g_fy * 32);   /* just in front of Link (talk, check, open; moves dialogue on);
                                                * 32 px as the D-Pad Patch. Not on Zelda's Phantom: a touch on her hands
                                                * the game to her (playtest: "Whenever Link is next to Zelda, pressing A
                                                * will switch to Zelda"); the Zelda key does that */
            else if (g_ride_retry > 0 && --g_ride_retry == 0 && g_st_tgt.verb == SV_RIDE && !g_zl_riding &&
                     st_project(g_st_tgt.x, g_st_tgt.y + g_st_tgt.tap_h, g_st_tgt.z, &tx_, &ty_)) tap(tx_, ty_);
            else if (in.roll && !prev.roll && g_zl_riding) zelda_hop_off(in.walk_x, in.walk_y);   /* aboard: hop off there */
            else if (in.slash && !prev.slash) slash();
            else if (in.spin && !prev.spin) spin();
            else if (in.roll && !prev.roll) roll(in.walk_x, in.walk_y);
        }
        float m = sqrtf(in.walk_x * in.walk_x + in.walk_y * in.walk_y);
        if (g_nscript == 0 && m > 0.2f && !zelda && !act_holding(m, g_act_carry)) {   /* the stick walks him (hle_st_no_touch;
                                                    * not while it steers Zelda or draws her path) */
            g_walk_m = (m - 0.2f) / 0.8f; g_walk_x = in.walk_x / m; g_walk_y = in.walk_y / m;
        }
        g_hint = g_st_tgt.verb ? k_sverb[g_st_tgt.verb] : "ahead";
    } else if (!nav && !riding && !aiming) {   /* cutscenes, text over the field: the DS's own buttons */
        g_hint = NULL;
        if (in.action) *keys &= (u16)~1u;
        if (in.roll) *keys &= (u16)~2u;

    }
    if (in.menu && mode == GS_ADVENTURE && !nav && !riding) *ext &= (u16)~2u;   /* the menu: the DS's Y */
    /* the title ("Touch the screen!"): Action / Start taps */
    if (mode == GS_STARTUP && !*touch && g_nscript == 0 && ((in.action && !prev.action) || (dn & 8))) tap(128, 96);   /* (Action or Start) */

tb_feed:
    act_frame();
    if (g_pos < g_nscript && !*touch) {
        Step s = g_script[g_pos++];
        if (s.down) { *touch = 1; *tx = s.x; *ty = s.y; }
        else *touch = 0;
    }
    if (g_pos >= g_nscript) script_clear();
    if (g_name_on && *touch && !g_pen_was) {   /* Caps and Shift, whoever pressed them */
        const NameKey *k = name_key_at(*tx, *ty);
        if (k && k->c == NK_CAPS) g_caps ^= 1;
        else if (k && k->c == NK_SHIFT && g_nscript == 0) g_shift ^= 1;
    }
    g_pen_was = *touch;
}

/* (assist.c hands these over for Spirit Tracks) */
int assist_st_nav_active(void) { return g_nav; }
int assist_st_answers_up(void) { return g_nchoice; }
/* where the widescreen layout drew a target: the shift of the sprites at its middle (HUD pieces
 * move out to the screen's edges; the rest stay) */
static int target_dx(Rect t) {
    int e = touch_engine(), cx = (t.x0 + t.x1) / 2, cy = (t.y0 + t.y1) / 2, best = 0, found = 0;
    for (int i = 0; i < 128 && !found; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x0, y0, x1, y1;
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        if (x + x0 <= cx && cx < x + x1 && y + y0 <= cy && cy < y + y1) { best = gpu2d_obj_wide_dx(e, i); found = 1; }
    }
    return best;
}
int assist_st_focus(int *x0, int *y0, int *x1, int *y1, int *dx) {
    if (!g_nav || !g_focus_ok) return 0;
    *x0 = g_focus_rect.x0; *y0 = g_focus_rect.y0; *x1 = g_focus_rect.x1; *y1 = g_focus_rect.y1; *dx = target_dx(g_focus_rect);
    return 1;
}
void assist_st_link_screen(float *x, float *y) { *x = g_lsx; *y = g_lsy; }
/* frames since Link's own control last ran (he is the player's to move); ~0 never */
u64 assist_st_ctl_age(void) { return g_ctl_frame ? g_frames - g_ctl_frame : ~0ull; }
const char *assist_st_action_hint(void) { return g_hint; }
int assist_st_targets_text(char *out, int n) {
    int o = snprintf(out, (size_t)n, "ctl %lld tgt %s/%d prompt %s msg %d walk %d %08x sp %x ang %x nav %d focus %d link %.0f,%.0f ok %d face %.2f,%.2f ui %d mode %d eng %d dc %08x%s zl %d%d%d%d%d:",
        (long long)(g_frames - g_ctl_frame), k_sverb[g_st_tgt.verb], g_st_tgt_frames, g_st_prompt_verb ? g_st_prompt_verb : "-", g_msg_box, g_walk_frames, g_walk_self, g_walk_sp, g_walk_ang, g_nav, g_focus, g_lsx, g_lsy, g_link_ok, g_fx, g_fy, gs_ui_mode(), gs_mode(), touch_engine(), dcnt(), g_bgdbg, g_zl.has_view, g_zl.has_call, g_zd.push && g_zl.path && zelda_npts(g_zl.path) > 0, g_zelda_drawn ? (g_zp.on ? (g_zp.arm ? 5 : 3) : g_zp.arm ? 4 : 2) : g_zl.mode, g_zl.on_her);
    if (g_xh.on && o < n - 64) {   /* (tests: the crosshair, and the creature auto-aim would pick, as a player's eye would find it) */
        float ax = -1, ay = -1;
        __typeof__(g_tr) keep = g_tr; g_xh.on = 0;
        if (train_target()) { ax = g_tr.bx; ay = g_tr.by; }
        g_xh.on = 1; g_tr = keep;
        o += snprintf(out + o, (size_t)(n - o), " xh %.0f,%.0f near %.0f,%.0f", g_xh.x, g_xh.y, ax, ay);
    }
    for (int i = 0; i < g_ntg && o < n - 32; i++) o += snprintf(out + o, (size_t)(n - o), " [%d,%d %dx%d]", g_tg[i].x0, g_tg[i].y0, g_tg[i].x1 - g_tg[i].x0, g_tg[i].y1 - g_tg[i].y0);
    if (g_blk.on && o < n - 40) o += snprintf(out + o, (size_t)(n - o), " blk %d/%d/%d", g_blk.seen, g_blk.n, g_blk.gone);
    { float wx, wy, wz; if (o < n - 60 && zelda_world(&wx, &wy, &wz)) { ZTarget tg[32]; const char *vb; u32 k = zelda_kind(wx, wz); int nt = zelda_line_targets(k, tg, &vb);
        o += snprintf(out + o, (size_t)(n - o), " zk %c%c%c%c/%d", (int)(k >> 24 & 255) ? (int)(k >> 24) : '-', (int)(k >> 16 & 255) ? (int)(k >> 16 & 255) : '-', (int)(k >> 8 & 255) ? (int)(k >> 8 & 255) : '-', (int)(k & 255) ? (int)(k & 255) : '-', nt); } }
    if (o < n - 200) { o += snprintf(out + o, (size_t)(n - o), " cam %d/%d/%d p", g_cam_have, g_cam_seen, g_cam_tries);
        for (int i = 0; i < 16; i++) o += snprintf(out + o, (size_t)(n - o), "%s%d", i ? "," : "", (int)lrintf(g_cam_p[i] * 4096)); }
    if (g_mp.on && o < n - 40) o += snprintf(out + o, (size_t)(n - o), " mp %.1f,%.1f,%d", g_mp.x, g_mp.y, g_mp.drawing);
    if (g_zelda_drawn && o < n - 40) { u32 zp = zelda_path();   /* (default move: her path's points, the one she heads for) */
        float sx = -1, sy = -1; st_project(g_zp.cx, g_zp.cy, g_zp.cz, &sx, &sy);
        o += snprintf(out + o, (size_t)(n - o), " zp %d/%d/%d@%.0f,%.0f", zp ? zelda_npts(zp) : -1, zp ? rd16(zp + 0xAF8) : -1, g_zp.n, sx, sy); }
    if (g_tr.has_tgt && in_ram(g_tr.tgt) && o < n - 40) {   /* (the train's mark: what, where on the screen) */
        u32 pr = rd32(g_tr.tgt + 0x90), v = in_ram(pr) ? rd32(pr + 0x20) : 0;
        o += snprintf(out + o, (size_t)(n - o), " trtgt %c%c%c%c %.0f,%.0f @%08x", (int)(v >> 24 & 255), (int)(v >> 16 & 255), (int)(v >> 8 & 255), (int)(v & 255), g_tr.tx, g_tr.ty, (unsigned)g_tr.tgt);
    }
    if (o < n - 40) o += snprintf(out + o, (size_t)(n - o), " via %d/%d junc %d", g_nvia, g_via_last, g_njunc);
    return o;
}

/* ------------------------------------------------------------- what's near Link (harness "near R") */
static void fourcc(u32 v, char *s) { for (int i = 0; i < 4; i++) { char c = (char)(v >> (24 - 8 * i)); s[i] = c >= 32 && c < 127 ? c : '?'; } s[4] = 0; }
int assist_st_near(float r, char *out, int n) {
    float lx, ly, lz, la; int o = 0;
    if (!link_world(&lx, &ly, &lz, &la)) {   /* on the train: its actors, from the camera (it rides behind the train) */
        float c[12], pj[16];
        u32 m = rd32(0x027E0CE4u);
        if (!in_ram(m) || !st_camera(c, pj)) return snprintf(out, (size_t)n, "no link");
        float hx = -(c[9] * c[0] + c[10] * c[1] + c[11] * c[2]), hz = -(c[9] * c[6] + c[10] * c[7] + c[11] * c[8]);
        o += snprintf(out + o, (size_t)(n - o), "train cam %.2f %.2f |", hx, hz);
        u32 t = rd32(m), e = rd32(m + 4);
        for (u32 q = t; in_ram(q) && q < e && q < t + 4 * 1024 && o < n - 120; q += 4) {
            u32 a = rd32(q), pr;
            if (!in_ram(a) || !in_ram(pr = rd32(a + 0x90))) continue;
            float x = q12(rd32(a + 4)), y = q12(rd32(a + 8)), z = q12(rd32(a + 12)), d = sqrtf((x - hx) * (x - hx) + (z - hz) * (z - hz));
            if (d > r) continue;
            char id[5]; fourcc(rd32(pr + 0x20), id);
            o += snprintf(out + o, (size_t)(n - o), " act:%s %08x d%.2f (%.2f %.2f %.2f) st%d fl%x k%d p", id, a, d, x, y, z, (s16)rd16(a + 0x4C), rd32(a + 0x58), rd8(pr + 0x16));
            for (int b = 0x5C; b < 0x78; b += 4) o += snprintf(out + o, (size_t)(n - o), "%08x,", rd32(a + b));
            o += snprintf(out + o, (size_t)(n - o), " |");
        }
        return o;
    }
    o += snprintf(out + o, (size_t)(n - o), "link %.2f %.2f %.2f |", lx, ly, lz);
    for (int k = 1; k >= 0; k--) {
        u32 m = rd32(k ? ST_MAPOBJ_MGR : ST_ACTOR_MGR);
        if (!in_ram(m)) continue;
        u32 t0 = rd32(m), t1 = rd32(m + 4);
        for (u32 p = t0; in_ram(p) && p < t1 && p < t0 + 4 * 1024 && o < n - 120; p += 4) {
            u32 a = rd32(p);
            if (!in_ram(a)) continue;
            float x = q12(rd32(a + 4)), y = q12(rd32(a + 8)), z = q12(rd32(a + 12));
            float d = sqrtf((x - lx) * (x - lx) + (z - lz) * (z - lz));
            if (d > r || fabsf(y - ly) > 3) continue;
            u32 prof = rd32(a + (k ? 0x3C : 0x90));
            char id[5]; fourcc(in_ram(prof) ? rd32(prof + (k ? 0x10 : 0x20)) : 0, id);
            u32 fl = k ? rd16(a + 0x1C) : rd32(a + 0x58);
            o += snprintf(out + o, (size_t)(n - o), " %s:%s %08x d%.2f (%.2f %.2f %.2f) st%d fl%x p%04x,%04x,%04x,%04x pr", k ? "obj" : "act", id, a, d, x, y, z,
                          (s16)rd16(a + (k ? 0x16 : 0x4C)), fl, rd16(a + (k ? 0x20 : 0x6C)), rd16(a + (k ? 0x22 : 0x6E)), rd16(a + (k ? 0x24 : 0x70)), rd16(a + (k ? 0x26 : 0x72)));
            if (!k) o += snprintf(out + o, (size_t)(n - o), " c%08x,%08x,%08x,%08x,%04x v12c %08x", rd32(a + 0x34), rd32(a + 0x38), rd32(a + 0x3C), rd32(a + 0x40), rd16(a + 0x44), rd32(a + 0x12C));
            if (in_ram(prof)) for (int b = 0x14; b < (k ? 0x20 : 0x3A); b++) { if (b == 0x20 && !k) b = 0x28; o += snprintf(out + o, (size_t)(n - o), "%02x", rd8(prof + b)); }
            o += snprintf(out + o, (size_t)(n - o), " |");
        }
    }
    return o;
}

/* a save state was loaded (state.c): this file's memory isn't in states (runtime/link_order.mk), so whatever was
 * under way here belongs to the moment before the load and goes */
void assist_st_state_loaded(void) {
    g_hop_wait = g_hop_still = 0; g_nvia = 0;
    script_clear();
    memset(&g_zl, 0, sizeof g_zl); memset(&g_zd, 0, sizeof g_zd); memset(&g_zp, 0, sizeof g_zp); g_zkind = 0; g_zkind_off = 0;
    g_cam_have = 0;
    memset(&g_blk, 0, sizeof g_blk); memset(&g_mp, 0, sizeof g_mp);
    memset(&g_aim, 0, sizeof g_aim); memset(&g_tr, 0, sizeof g_tr);
    g_focus = -1; g_focus_ok = 0; g_ntg = 0; g_nav = 0;
    memset(&g_st_tgt, 0, sizeof g_st_tgt); g_st_tgt_frames = 0;
    g_walk_frames = 0; g_walk_last = 0; g_act.on = 0; g_msg_box = 0; g_nchoice = 0; g_sheet_pal = -1; g_typen = 0;
    void assist_st_shop_prices_forget(void); assist_st_shop_prices_forget();
}


/* ------------------------------------------------------------- the shop board (nightly 7)
 * The shop as the port's own board (single.c place_ledger, shared with Phantom Hourglass), built from the game's own
 * data rather than pieces of its screens (2026-12-18: \"pull actual sprites and data\"). What the board shows:
 *  - the wares: each SHIT actor on the counter (+0xE4 the item, the game's ItemId), in the counter's order;
 *  - their pictures: the item's own 3D model from the player's dump (Player/get/<model>.nsbmd), the model named by the
 *    game's item table (ov000, Rev 0 0x020af56c: one FourCC per ItemId; found by its first entries, any revision);
 *  - their names: the game's own words (collect.bmg's names; for the potions, bags and refills the word the shopkeeper's
 *    description of that item highlights in shop.bmg);
 *  - their prices: the game's own price function (ActorUnkSHIT, Rev 0 ov036 0x0211cdbc, Rev 1 0x0211cf00: r0 the ware,
 *    returns its price), called in the game's context (textfont.c's letter hook, which runs while the shopkeeper
 *    speaks). It takes the item's price for the shop (0x0211cecc / 0x0211d010) and, for Beedle's Air Shop (the ware's
 *    +0x72 == 5), takes off his club's discount by membership level (0x0211cddc: 10%, 20%, 30% or half). Nightly 11:
 *    the board had called the inner function, so at Beedle's it showed 300 where the game said and took 150;
 *  - the wallet: the item manager's Rupees (+0x10).
 * The game still runs the shop: picking, Buy and Quit are its own touches on its own buttons. */
static struct { u32 actor; int id, price; u64 at; } g_spr[16]; static int g_nspr;
/* the prices are the game's for this visit: forgotten away from the counter and after a state load (Beedle's discount
 * grows with his club level, and a later visit's wares can sit at the same addresses), and asked again now and then
 * while he speaks (a level gained at the counter) */
static void shop_prices_away(void) { if (gs_ui_mode() != 16) g_nspr = 0; }
void assist_st_shop_prices_forget(void) { g_nspr = 0; }
static int shop_price_of(u32 a, int id) { for (int i = 0; i < g_nspr; i++) if (g_spr[i].actor == a && g_spr[i].id == id) return g_spr[i].price; return -1; }
void assist_st_shop_ctx(Cpu *c) {   /* (from the game's context) */
    if (g_game_ph || gs_mode() != GS_ADVENTURE || gs_ui_mode() != 16) return;
    u32 fn = g_gen_rom_version == 1 ? 0x0211cf00u : 0x0211cdbcu;
    if (rd32(fn) != 0xe92d4008u || rd32(fn + 4) != 0xe1d017b2u || rd32(fn + 8) != 0xe3510005u) return;   /* (its first words: ov036 is loaded) */
    u32 m = rd32(0x027E0CE4u);
    if (!in_ram(m)) return;
    u32 t = rd32(m), e = rd32(m + 4);
    for (u32 q = t; in_ram(q) && q < e && q < t + 4096; q += 4) {   /* (every ware on the counter, seen or not) */
        u32 a = rd32(q), pr = in_ram(a) ? rd32(a + 0x90) : 0;
        if (!in_ram(pr) || rd32(pr + 0x20) != FCC('S','H','I','T')) continue;
        int id = (int)rd32(a + 0xE4), k = -1;
        for (int i = 0; i < g_nspr; i++) if (g_spr[i].actor == a && g_spr[i].id == id) k = i;
        if (k >= 0 && g_frames - g_spr[k].at < 30) continue;
        u32 save[16]; memcpy(save, c->r, sizeof save);
        c->r[13] = (c->r[13] - 0x40) & ~7u; c->r[0] = a;
        rt_call(c, fn);
        int price = (int)c->r[0];
        memcpy(c->r, save, sizeof save);
        if (price < 0 || price > 100000) continue;
        if (k >= 0) { g_spr[k].price = price; g_spr[k].at = g_frames; continue; }
        if (g_nspr == 16) { memmove(g_spr, g_spr + 1, sizeof g_spr[0] * 15); g_nspr = 15; }
        g_spr[g_nspr].actor = a; g_spr[g_nspr].id = id; g_spr[g_nspr].price = price; g_spr[g_nspr].at = g_frames; g_nspr++;
    }
}
/* the item's model: the game's own table of item-get models (one FourCC per ItemId) */
static u32 g_gi_table;
const char *assist_st_ware_model(int id, char out[8]) {
    if (!g_gi_table || rd32(g_gi_table + 4) != FCC('s','h','d','A')) {
        g_gi_table = 0;
        for (u32 a = 0x02070000u; a < 0x020C0000u; a += 4)
            if (rd32(a) == 0 && rd32(a + 4) == FCC('s','h','d','A') && rd32(a + 8) == FCC('s','w','d','A') && rd32(a + 12) == FCC('t','r','n','d')) { g_gi_table = a; break; }
        if (!g_gi_table) return NULL;
    }
    if (id <= 0 || id >= 0x80) return NULL;
    { const char *e = getenv("PH_WAREMODEL"); if (e && id == 1 && strlen(e) == 4) { memcpy(out, e, 5); return out; } }   /* (tests: another model on the first row) */
    u32 v = rd32(g_gi_table + 4 * (u32)id);
    if (!v) return NULL;
    for (int i = 0; i < 4; i++) { char ch = (char)(v >> (24 - 8 * i)); if (ch < 32 || ch > 126) return NULL; out[i] = ch; }
    out[4] = 0;
    return out;
}
/* a message from the player's dump as plain UTF-8 (codes dropped; the first highlighted word kept apart in `hl`) */
static int bmg_rom_text(const char *file, int msg, char *out, int max, char *hl, int hmax) {
    char path[64]; snprintf(path, sizeof path, "English/Message/%s.bmg", file);
    u32 n = 0; const u8 *d = romfs_file(path, &n);
    if (!d || n < 0x30 || memcmp(d, "MESGbmg1", 8)) return -1;
    u32 so = 0x20, inf = 0, dat = 0;
    for (int i = 0; i < 8 && so + 8 <= n; i++) {
        u32 mg = d[so] | d[so + 1] << 8 | d[so + 2] << 16 | (u32)d[so + 3] << 24, sz = d[so + 4] | d[so + 5] << 8 | d[so + 6] << 16 | (u32)d[so + 7] << 24;
        if (mg == 0x31464E49u) inf = so;
        if (mg == 0x31544144u) dat = so + 8;
        if (sz < 8) break;
        so += sz;
    }
    if (!inf || !dat) return -1;
    u32 cnt = d[inf + 8] | d[inf + 9] << 8, esz = d[inf + 10] | d[inf + 11] << 8;
    if ((u32)msg >= cnt || inf + 0x10 + (u32)msg * esz + 4 > n) return -1;
    u32 o = inf + 0x10 + (u32)msg * esz, off = (d[o] | d[o + 1] << 8 | d[o + 2] << 16 | (u32)d[o + 3] << 24) & ~1u, p = dat + off;
    int k = 0, h = 0, inhl = 0, hdone = 0;
    if (hl && hmax) hl[0] = 0;
    while (p + 1 < n && k < max - 4) {
        u16 ch = (u16)(d[p] | d[p + 1] << 8); p += 2;
        if (!ch) break;
        if (ch == 0x1A) {   /* a code: its size in bytes (with the 0x1A), then the group / type / parameters */
            int sz = d[p]; const u8 *cp = d + p;
            if (sz >= 6 && cp[1] == 0xFF && cp[2] == 0 && cp[3] == 0) {   /* (a colour: 1 the highlight, 0 back) */
                int col = sz >= 7 ? cp[4] | cp[5] << 8 : 0;
                if (col == 1 && !hdone) inhl = 1; else if (inhl) { inhl = 0; hdone = 1; }
            }
            p += sz > 2 ? (u32)sz - 2 : 0;
            continue;
        }
        char u[4]; int ul;
        if (ch < 0x80) { u[0] = (char)ch; ul = 1; }
        else if (ch < 0x800) { u[0] = (char)(0xC0 | ch >> 6); u[1] = (char)(0x80 | (ch & 63)); ul = 2; }
        else { u[0] = (char)(0xE0 | ch >> 12); u[1] = (char)(0x80 | ((ch >> 6) & 63)); u[2] = (char)(0x80 | (ch & 63)); ul = 3; }
        for (int i = 0; i < ul; i++) { out[k++] = u[i]; if (inhl && hl && h < hmax - 1) hl[h++] = u[i]; }
    }
    out[k] = 0; if (hl && hmax) hl[h < hmax ? h : hmax - 1] = 0;
    return k;
}
/* the ware's name in the game's own words (cached per item) */
const char *assist_st_ware_name(int id) {
    static char names[0x80][40]; static u8 done[0x80];
    if (id <= 0 || id >= 0x80) return "?";
    if (done[id]) return names[id];
    done[id] = 1;
    char t[512], hl[64] = "";
    int cm = -1, sm = -1;
    if (id == 0x01) cm = 80; else if (id == 0x59) cm = 93; else if (id == 0x42) cm = 92;
    else if (id >= 0x46 && id <= 0x55) cm = 126 + (id - 0x46);   /* (the treasures, in ItemId order) */
    else if (id == 0x43) sm = 58; else if (id == 0x44) sm = 63; else if (id == 0x45) sm = 68;
    else if (id == 0x28) sm = 48; else if (id == 0x29 || id == 0x5A) sm = 23; else if (id == 0x2A || id == 0x5B) sm = 33;
    else if (id == 0x56) sm = 28; else if (id == 0x57) sm = 38;
    if (cm >= 0 && bmg_rom_text("collect", cm, t, sizeof t, NULL, 0) > 0 && !strchr(t, '\n')) snprintf(names[id], sizeof names[id], "%s", t);
    else if (sm >= 0 && bmg_rom_text("shop", sm, t, sizeof t, hl, sizeof hl) > 0 && hl[0]) {
        /* (the shopkeeper's word for it, in title case: \"red potion\" -> \"Red Potion\") */
        int up = 1, k = 0;
        for (const char *q = hl; *q && k < 39; q++) { char ch = *q; if (ch == '\n') ch = ' '; if (up && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32); up = ch == ' '; names[id][k++] = ch; }
        while (k && names[id][k - 1] == ' ') k--;
        names[id][k] = 0;
    } else snprintf(names[id], sizeof names[id], "?");
    return names[id];
}
/* the page arrow of the shopkeeper's box (the top screen's sprites: palette 13 under a palette-14/15 box), as on the
 * touch screen's box (assist_st_touch_msgbox) */
static int shop_page_waiting(void) {
    /* the game's page arrow at the touch screen's bottom right (palette 13, 16x16). Found by its place, not its tile: the
     * tile is 552 in Castle Town's shop and 553 in Whittleton's (each room loads its sprites elsewhere), and with 3D on
     * both screens it is in one engine's sprites every other frame, so it is looked for in both and held for 3 frames
     * (Whittleton's "You got 10 prize postcards!" showed Buy / Put back instead of Continue: nightly 8) */
    static u64 seen; static int any;
    for (int e = 0; e < 2; e++) for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        if ((o[1] & 3) == 2 || (o[1] & 1)) continue;   /* (hidden; affine) */
        int x = o[2] | (o[3] & 1) << 8, y = o[0];
        if ((o[5] >> 4) == 13 && (o[1] >> 6) == 0 && (o[3] >> 6) == 1 && x >= 220 && x <= 250 && y >= 160 && y <= 188) { seen = g_frames; any = 1; }
    }
    return any && g_frames - seen <= 3;
}
/* (g_sv_pick: the ware last picked, its index in the list) */
static int shop_btn_st(int quit) {   /* the buttons along the bottom: Quit alone, or Quit (left) and Buy (right) */
    int b = -1, nb = 0;
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 140 && g_tg[i].x1 - g_tg[i].x0 >= 40) nb++;
    for (int i = 0; i < g_ntg; i++) {
        if (g_tg[i].y0 < 140 || g_tg[i].x1 - g_tg[i].x0 < 40) continue;
        if (nb < 2) { if (quit) b = i; continue; }
        if (b < 0 || (quit ? g_tg[i].x0 < g_tg[b].x0 : g_tg[i].x0 > g_tg[b].x0)) b = i;
    }
    return b;
}
/* the ware the game has picked: the one lifted off its place on the counter (it rises to the camera) */
static u32 g_home_a[8]; static float g_home_y[8]; static int g_nhome_st;
static int shop_picked_ware(void) {
    int picked = shop_btn_st(0) >= 0;
    if (!picked) {   /* (every ware at home: note where) */
        g_nhome_st = 0;
        for (int i = 0; i < g_sw_n && i < 8; i++) if (in_ram(g_sw_actor[i])) { g_home_a[g_nhome_st] = g_sw_actor[i]; g_home_y[g_nhome_st] = q12(rd32(g_sw_actor[i] + 8)); g_nhome_st++; }
        return -1;
    }
    int best = -1; float bd = 0.05f;
    for (int i = 0; i < g_sw_n && i < 8; i++) for (int k = 0; k < g_nhome_st; k++)
        if (g_home_a[k] == g_sw_actor[i] && in_ram(g_sw_actor[i])) { float d = fabsf(q12(rd32(g_sw_actor[i] + 8)) - g_home_y[k]); if (d > bd) { bd = d; best = i; } }
    return best;
}
static int ware_target(int w) {   /* the focus target on ware w */
    if (w < 0 || w >= g_sw_n) return -1;
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y1 <= 150 && g_sw_x[w] >= g_tg[i].x0 && g_sw_x[w] < g_tg[i].x1 && g_sw_y[w] >= g_tg[i].y0 && g_sw_y[w] < g_tg[i].y1) return i;
    return -1;
}
/* The game's rupee for the shop board (single.c rupee()): on the shop screen (UI 16) the wallet at the touch screen's top
 * left is a 16x16 sprite with a 16x8 one under it, one palette (the rupee), then the digits; measured in Castle Town's
 * shop (tiles 48 / 52, palette 6, at 0,5 and 0,21). Copied when seen on the touch screen's own frame and kept. */
u32 g_st_rupee_px[16 * 24]; int g_st_rupee_ok;
void st_rupee_icon(void) {
    int e = touch_engine();
    const u8 *oam = &g_oam[e ? 0x400 : 0];
    for (int i = 0; i < 128; i++) {
        const u8 *o = &oam[i * 8];
        if ((o[1] & 3) == 2 || (o[1] & 1) || ((o[1] >> 2) & 3) != 0 || (o[1] >> 6) != 0 || (o[3] >> 6) != 1) continue;   /* (shown, plain, normal, 16x16) */
        int y = o[0]; if (y >= 192) y -= 256;
        int x = o[2] | (o[3] & 1) << 8; if (x >= 256) x -= 512;
        if (x < -4 || x > 24 || y < -4 || y > 24) continue;
        int pal = o[5] >> 4;
        for (int j = 0; j < 128; j++) {
            const u8 *q = &oam[j * 8];
            if (j == i || (q[1] & 3) == 2 || (q[1] & 1) || (q[1] >> 6) != 1 || (q[3] >> 6) != 0 || (q[5] >> 4) != pal) continue;   /* (16x8) */
            int qy = q[0]; if (qy >= 192) qy -= 256;
            int qx = q[2] | (q[3] & 1) << 8; if (qx >= 256) qx -= 512;
            if (qx != x || qy != y + 16) continue;
            int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
            static u32 a[64 * 64], b[64 * 64]; int aw, ah, bw, bh;
            if (!gpu2d_obj_image(e, i, a, 64, 64, &aw, &ah) || !gpu2d_obj_image(e, j, b, 64, 64, &bw, &bh) || aw != 16 || ah != 16 || bw != 16 || bh != 8) continue;
            int green = 0, ink = 0;   /* (mostly green: the rupee, not a digit) */
            for (int k = 0; k < 256; k++) if (a[k] >> 24) { ink++; u32 c = a[k]; int r = (c >> 16) & 255, g = (c >> 8) & 255, bl = c & 255; if (g > r + 30 && g > bl + 30) green++; }
            if (ink < 20 || green * 3 < ink) continue;
            memcpy(g_st_rupee_px, a, 16 * 16 * 4); memcpy(g_st_rupee_px + 16 * 16, b, 16 * 8 * 4);
            g_st_rupee_ok = 1;
            return;
        }
    }
}

/* The counter coming: as the shopkeeper's talk ends the game turns its camera down onto the counter, and for about a
 * third of a second (measured: 19 frames) shows that view on the touch screen before its shop screen (UI 16) and the
 * wares' own actors are up. The board is shown from its first frame instead, its rows filling as the wares come
 * (playtest 2026-12-19: "a few frames when loaded where it seems to go into an overhead view ... only use our new
 * shop menu"). Known by: no screen of the game's own (UI -1), no message box, the shopkeeper's file spoken from
 * lately, and the game's camera looking down steeply (the counter's; the room's is tipped 43 degrees) */
static int g_shop_early;
int assist_st_shop_early(void) { return g_shop_early; }
static int shop_counter_coming(void) {
    static u64 seen;   /* (then held until the shop screen is up: the game draws the counter and the shopkeeper on
                        * alternate frames, and its camera is the counter's only on the counter's) */
    if (gs_ui_mode() != -1 || g_msg_box) { seen = 0; return 0; }
    if (seen && g_frames - seen <= 3) { seen = g_frames; return 1; }
    u64 dialogue_recent_frame(const char *file);
    u64 said = dialogue_recent_frame("st:shop");
    if (!said || g_frames - said > 120) return 0;
    float c[12], p[16];
    if (!st_camera(c, p)) return 0;
    if (fabsf(c[4]) >= 0.4f && c[4] < 0.9f) return 0;   /* (the counter's, or the shopkeeper's close-up that comes first,
                                                          * level; not the room's) */
    seen = g_frames; return 1;
}
static u64 g_shop_open, g_shop_last;   /* (the board's first frame this visit; its latest) */
u64 assist_st_shop_open_frame(void) { return g_shop_open; }
int assist_st_shop_view(ShopView *v) {
    g_shop_early = 0;
    if (gs_mode() != GS_ADVENTURE) return 0;
    int coming = gs_ui_mode() != 16 && shop_counter_coming();
    if (gs_ui_mode() != 16 && !coming) return 0;
    if (coming || (!g_sw_n && g_shop_last && g_frames - g_shop_last <= 3)) {
        /* (no wares yet: the board's frame, its rows to come; also on the shop screen's first frame, before the wares'
         * actors are up, so the game's own two screens never show between) */
        g_shop_early = 1; memset(v, 0, sizeof *v); v->pick = v->focus = v->focus_btn = -1;
        u32 im = rd32(rd32(0x027E0CE0u) + 0x2C); v->rupees = in_ram(im) ? rd16(im + 0x10) : -1;
        if (!g_shop_last || g_frames - g_shop_last > 3) g_shop_open = g_frames;
        g_shop_last = g_frames;
        return 1;
    }
    if (!g_sw_n || g_frames - g_sw_seen > 240) return 0;
    if (!g_shop_last || g_frames - g_shop_last > 3) g_shop_open = g_frames;
    g_shop_last = g_frames;
    memset(v, 0, sizeof *v);
    int nb = 0; for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 140 && g_tg[i].x1 - g_tg[i].x0 >= 40) nb++;
    v->picked = nb >= 2; v->pick = -1; v->focus = -1; v->focus_btn = -1;
    v->n = g_sw_n < 16 ? g_sw_n : 16;
    for (int i = 0; i < v->n; i++) {
        int id = g_sw_id[i];
        v->id[i] = id == 0x58 ? 1 : 0x100 + id;   /* (ST: 0x100 + the ItemId; 1 sold out, as the board reads it) */
        v->price[i] = shop_price_of(g_sw_actor[i], id);
        v->sx[i] = g_sw_x[i]; v->sy[i] = g_sw_y[i]; v->actor[i] = g_sw_actor[i];
        if (!v->picked && ware_target(i) == g_focus && g_focus >= 0) v->focus = i;
    }
    { int pw = shop_picked_ware(); if (pw >= 0) g_sv_pick = pw; }
    if (v->picked) {
        v->pick = g_sv_pick;
        int b0 = shop_btn_st(0), b1 = shop_btn_st(1);
        v->focus_btn = g_focus >= 0 && g_focus == b0 ? 0 : g_focus >= 0 && g_focus == b1 ? 1 : -1;
    }
    u32 im = rd32(rd32(0x027E0CE0u) + 0x2C);
    v->rupees = in_ram(im) ? rd16(im + 0x10) : -1;
    v->talking = shop_page_waiting();
    v->still = g_frames - g_sw_at <= 2;
    return 1;
}
/* (g_shop_click: a click on the board, single.c through assist_shop_click, done in the nav step) */
void assist_st_shop_click(int what) { g_shop_click = what + 1; }

/* ------------------------------------------------------------- the train boards (2026-12-20)
 * Alfonzo's Arrange Cars (Aboda, touch-screen UI 14) and Linebeck's Purchase Car (the Trading Post, UI 19) each as one
 * board (single.c place_trainboard; mockups A and B, chosen in playtest: "This Purchase car screen looks good, and this
 * Arrange cars screen looks good"). The game still runs them: the board's choices are the port's taps on the game's
 * own screens underneath (its kind icons, its list's tabs, scroll arrows and rows, OK, its answers, Buy / Quit), so
 * a car is bought and put on the train by the game itself. What the board shows is read from the game:
 *  - the train: *(*0x027E0CE0 + 0x34): +0x10 the style on the train per kind (u32: engine, cannon, passenger car,
 *    freight car), +0x30 the cars owned (bit style * 4 + kind);
 *  - the list: its row objects (vtable ov000 Rev 0 020b1eac, Rev 1 020b1eec): +0x14 x, y (120; 65 / 101 / 137 shown,
 *    the spare at 173; elsewhere while the list is put away), +0x44 the row's style;
 *  - Linebeck's prices: ov036 + 0x7e08 (Rev 0 02120da8, Rev 1 02120eec), 28 cars ((style - 1) * 4 + kind) of three
 *    (treasure, count) bytes; the treasures held: the treasure manager (*Rev 0 020b64f0, Rev 1 020b6538) +0x3C, s16 x 16;
 *  - the words: village.bmg's, the latest the game looked up (106-109 Linebeck's, 241-243 Alfonzo's); the names and
 *    descriptions collect.bmg's (engines 184.., cannons 152.., passenger cars 200.., freight cars 168.., each with
 *    its description 8 before; treasures 126..); the buttons' shop.bmg's.
 * Measured (harness, 2026-12-20): at Alfonzo's a tapped row puts that car on the train at once, and any number of
 * kinds may be changed in one visit; OK asks "Is this good?" (Go Back / OK!), OK! keeps them all; Back puts them all
 * back and leaves; a car not owned is a blank row that takes no tap. At Linebeck's a tapped row is only chosen; OK
 * shows its price (Quit / Buy), Buy takes the treasures and marks it owned, then "Now let's fit that new car to your
 * train!" (Later / Yes; Yes puts it on). Both lists scroll a row per tap of their arrows. */
int g_train_board;
static struct {
    int on, where, part, gpart, cur, goal, want, btn, click, ok_sent, buying;
    u64 last, tap_at, ok_at, buy_at;
    u32 rows[8]; int nrows; u64 scanned;
    int orig[4];
    char names[4][8][48], descs[4][8][200], tname[16][40], words[16][24];   /* (read once) */
    int named;
} g_tb;
static u32 tb_train(void) { u32 b = rd32(0x027E0CE0u); if (!in_ram(b)) return 0; u32 t = rd32(b + 0x34); return in_ram(t) ? t : 0; }
static u32 tb_row_vt(void) { return g_gen_rom_version == 1 ? 0x020b1eecu : 0x020b1eacu; }
static u32 tb_costs(void) {
    u32 a = g_gen_rom_version == 1 ? 0x02120eecu : 0x02120da8u;
    for (int i = 0; i < 28 * 3; i++) {   /* (ov036 loaded: every entry a treasure 0..15 with a count, or none; counts go to 12) */
        int t = rd8(a + i * 2), c = rd8(a + i * 2 + 1);
        if (c > 30 || (c && t > 15)) return 0;
    }
    return rd8(a + 1) ? a : 0;
}
static int tb_have(int t) { u32 m = rd32(g_gen_rom_version == 1 ? 0x020b6538u : 0x020b64f0u); return in_ram(m) ? (s16)rd16(m + 0x3C + t * 2) : -1; }
/* a message's text from the dump's file (codes left out; '\n' between lines) */
static int tb_text(const char *file, int msg, char *out, int max) {
    char path[64]; snprintf(path, sizeof path, "English/Message/%s.bmg", file);
    u32 n = 0; const u8 *d = romfs_file(path, &n); out[0] = 0;
    if (!d || n < 0x40 || memcmp(d, "MESGbmg1", 8)) return -1;
#define T16(o) ((o) + 1 < n ? (u32)(d[o] | d[(o) + 1] << 8) : 0u)
#define T32(o) (T16(o) | T16((o) + 2) << 16)
    u32 so = 0x20, inf = 0, dat = 0;
    for (int i = 0; i < 8 && so + 8 <= n; i++) {
        u32 mg = T32(so), sz = T32(so + 4);
        if (mg == 0x31464E49u) inf = so;
        if (mg == 0x31544144u) dat = so + 8;
        if (sz < 8) break;
        so += sz;
    }
    if (!inf || !dat || msg < 0 || (u32)msg >= T16(inf + 8)) return -1;
    u32 p = dat + (T32(inf + 0x10 + (u32)msg * T16(inf + 10)) & ~1u);
    int k = 0;
    for (int guard = 0; guard < 2000 && k < max - 4 && p + 1 < n; guard++) {
        u16 ch = (u16)T16(p); p += 2;
        if (!ch) break;
        if (ch == 0x1A) { int sz = d[p]; p += sz > 2 ? (u32)sz - 2 : 0; continue; }
        if (ch < 0x80) out[k++] = (char)ch;
        else if (ch < 0x800) { out[k++] = (char)(0xC0 | ch >> 6); out[k++] = (char)(0x80 | (ch & 63)); }
        else { out[k++] = (char)(0xE0 | ch >> 12); out[k++] = (char)(0x80 | ((ch >> 6) & 63)); out[k++] = (char)(0x80 | (ch & 63)); }
    }
#undef T16
#undef T32
    out[k] = 0;
    return k;
}
static void tb_name_all(void) {
    if (g_tb.named) return;
    static const int base[4] = {184, 152, 200, 168};
    for (int k = 0; k < 4; k++) for (int s = 0; s < 8; s++) {
        tb_text("collect", base[k] + s, g_tb.names[k][s], sizeof g_tb.names[k][s]);
        tb_text("collect", base[k] - 8 + s, g_tb.descs[k][s], sizeof g_tb.descs[k][s]);
        for (char *q = g_tb.descs[k][s]; *q; q++) if (*q == '\n') *q = ' ';
    }
    for (int t = 0; t < 16; t++) tb_text("collect", 126 + t, g_tb.tname[t], sizeof g_tb.tname[t]);
    for (int i = 0; i < 13; i++) tb_text("shop", i, g_tb.words[i], sizeof g_tb.words[i]);
    tb_text("maingame", 196, g_tb.words[13], sizeof g_tb.words[13]);   /* "???" */
    g_tb.named = 1;
}
/* the list's row objects: found once a visit by their vtable (and kept while they keep it) */
static void tb_find_rows(void) {
    int ok = g_tb.nrows > 0;
    for (int i = 0; i < g_tb.nrows && ok; i++) ok = rd32(g_tb.rows[i]) == tb_row_vt();
    if (ok || (g_tb.scanned && g_frames - g_tb.scanned < 20)) return;
    g_tb.scanned = g_frames; g_tb.nrows = 0;
    extern u8 *g_main;
    u32 vt = tb_row_vt();
    for (u32 off = 0; off + 0x60 < 0x3F0000 && g_tb.nrows < 8; off += 4) {
        if (g_main[off] != (vt & 0xFF) || rd32(0x02000000u + off) != vt) continue;
        u32 a = 0x02000000u + off; int sty = (int)rd32(a + 0x44);
        if (sty < 0 || sty > 7 || (s16)rd16(a + 0x14) != 120) continue;   /* (the code's literals are no rows) */
        g_tb.rows[g_tb.nrows++] = a;
    }
}
/* the styles on the shown rows, top to bottom (y 65 / 101 / 137); how many are shown */
static int tb_shown(int sty[3]) {
    int n = 0;
    for (int r = 0; r < 3; r++) {
        sty[r] = -1;
        for (int i = 0; i < g_tb.nrows; i++)
            if ((s16)rd16(g_tb.rows[i] + 0x14) == 120 && abs((s16)rd16(g_tb.rows[i] + 0x16) - (65 + 36 * r)) <= 2) { sty[r] = (int)rd32(g_tb.rows[i] + 0x44); n++; }
    }
    return n;
}
int dialogue_recent(const char *file, int max_age, char *out, int max);
u64 dialogue_recent_frame(const char *file);
static int tb_msg(u64 *at) {   /* village.bmg's latest message the game looked up, and when */
    char t[8]; int m = dialogue_recent("st:village", 1 << 30, t, sizeof t);
    *at = dialogue_recent_frame("st:village");
    return m;
}
/* a UI change under way: the screen it leaves and the one it goes to (-1 when none); 0 when none is under way (here, not
 * in gamestate.c: that file is in the fixed core, and a change there would stop save states loading) */
int gs_ui_change(int *from, int *to) {
    *from = *to = -1;
    if (g_game_ph) return 0;
    u32 ui = rd32(0x0204A068u);
    if (ui < 0x02000000u || ui >= 0x02400000u) return 0;
    *from = (int)rd32(ui + 4); *to = (int)rd32(ui + 8);
    return *from != -1 || *to != -1;
}
/* (also while the game changes to or from a board's screen and still shows its own two screens there: the board stays
 * up through those frames, 13 on the way in and ~30 on the way out, where the old menu showed: playtest 2026-12-21.
 * single.c says when the game's own screens are what would show, g_tb_hold) */
int g_tb_hold;
static int tb_where(void) {
    if (g_game_ph || gs_mode() != GS_ADVENTURE) return 0;
    int ui = gs_ui_mode();
    if (ui == 14 || ui == 19) return ui == 14 ? 1 : 2;
    int from, to;
    if (ui == -1 && g_tb_hold && gs_ui_change(&from, &to)) {
        if (to == 14 || to == 19) return to == 14 ? 1 : 2;
        if (from == 14 || from == 19) return from == 14 ? 1 : 2;
    }
    return 0;
}
static int tb_page(void) {
    int sty[3]; u64 at; int m = tb_msg(&at);
    int list = tb_shown(sty) > 0;
    if (g_tb.where == 1) return list ? (m == 242 && g_tb.ok_at && at >= g_tb.ok_at ? 2 : 1) : 0;
    if (list) return 1;
    if (m == 109 && g_tb.buy_at && at >= g_tb.buy_at) return 2;
    if (m == 107 && g_tb.ok_at && at >= g_tb.ok_at) return 3;
    return 0;
}
static int tb_owned(int s, int k) { u32 t = tb_train(); return t && (rd32(t + 0x30) >> (s * 4 + k) & 1); }
static int tb_equipped(int k) { u32 t = tb_train(); return t ? (int)rd32(t + 0x10 + k * 4) : -1; }
static int tb_nlist(int *list) { int n = 0; for (int s = g_tb.where == 2 ? 1 : 0; s < 8; s++) list[n++] = s; return n; }
static int tb_afford(int s, int k) {
    u32 c = tb_costs();
    if (!c || s < 1) return 0;
    for (int j = 0; j < 3; j++) {
        int t = rd8(c + ((s - 1) * 4 + k) * 6 + j * 2), n = rd8(c + ((s - 1) * 4 + k) * 6 + j * 2 + 1);
        if (n && tb_have(t) < n) return 0;
    }
    return 1;
}
int assist_train_view(TrainView *v) {
    int w = tb_where();
    if (!w) { g_tb.on = 0; return 0; }
    if (!g_tb.on || g_tb.where != w || g_frames - g_tb.last > 10) {   /* a new visit */
        memset(&g_tb.on, 0, (size_t)((char *)&g_tb.names - (char *)&g_tb.on));   /* (the words read once stay) */
        g_tb.on = 1; g_tb.where = w; g_tb.gpart = -1; g_tb.goal = -1;
        for (int k = 0; k < 4; k++) g_tb.orig[k] = tb_equipped(k);
        g_tb.cur = w == 1 ? g_tb.orig[0] : 1;
        if (g_tb.cur < 0 || g_tb.cur > 7) g_tb.cur = w == 1 ? 0 : 1;
    }
    g_tb.last = g_frames;
    tb_name_all(); tb_find_rows();
    { static int lg = -1; if (lg < 0) lg = getenv("PH_TRAINLOG") != NULL;
      if (lg && g_frames % 30 == 0) { int sty[3]; int ns = tb_shown(sty);
          fprintf(stderr, "[train] f%llu where %d page %d rows %d shown %d (%d %d %d) costs %08x have0 %d part %d/%d cur %d goal %d buying %d\n", (unsigned long long)g_frames,
                  w, tb_page(), g_tb.nrows, ns, sty[0], sty[1], sty[2], tb_costs(), tb_have(0), g_tb.part, g_tb.gpart, g_tb.cur, g_tb.goal, g_tb.buying); } }
    memset(v, 0, sizeof *v);
    v->where = w; v->page = tb_page(); v->part = g_tb.part; v->cur = g_tb.cur; v->btn = g_tb.btn;
    u32 t = tb_train();
    for (int k = 0; k < 4; k++) v->equipped[k] = t ? (int)rd32(t + 0x10 + k * 4) : -1;
    v->owned = t ? rd32(t + 0x30) : 0;
    v->nlist = tb_nlist(v->list);
    for (int i = 0; i < 16; i++) v->have[i] = tb_have(i);
    u32 c = tb_costs();
    if (w == 2 && c && g_tb.cur >= 1)
        for (int j = 0; j < 3; j++) {
            v->cost[j][0] = rd8(c + ((g_tb.cur - 1) * 4 + g_tb.part) * 6 + j * 2); v->cost[j][1] = rd8(c + ((g_tb.cur - 1) * 4 + g_tb.part) * 6 + j * 2 + 1);
            if (v->cost[j][1]) snprintf(v->treasure[j], sizeof v->treasure[j], "%s", g_tb.tname[v->cost[j][0] & 15]);
        }
    v->afford = w == 2 && tb_afford(g_tb.cur, g_tb.part) && !(v->owned >> (g_tb.cur * 4 + g_tb.part) & 1);
    v->busy = g_tb.goal >= 0 || g_tb.buying || g_tb.gpart != g_tb.part || g_nscript;
    snprintf(v->title, sizeof v->title, "%s", g_tb.words[w == 1 ? 0 : 2]);
    for (int s = 0; s < 8; s++) {
        int known = w == 2 || (v->owned >> (s * 4 + g_tb.part) & 1);
        snprintf(v->name[s], sizeof v->name[s], "%s", known ? g_tb.names[g_tb.part][s] : g_tb.words[13]);
    }
    for (int k = 0; k < 4; k++) if (v->equipped[k] >= 0 && v->equipped[k] < 8) snprintf(v->eqname[k], sizeof v->eqname[k], "%s", g_tb.names[k][v->equipped[k]]);
    if (w == 2 || (v->owned >> (g_tb.cur * 4 + g_tb.part) & 1)) snprintf(v->desc, sizeof v->desc, "%s", g_tb.descs[g_tb.part][g_tb.cur & 7]);
    {   char tx[400]; u64 at; int m = dialogue_recent("st:village", 1 << 30, tx, sizeof tx);
        at = dialogue_recent_frame("st:village");
        int mine = w == 1 ? (m >= 240 && m <= 243) : (m >= 106 && m <= 110);
        if (m >= 0 && mine) tb_text("village", m, v->say, sizeof v->say);
        (void)at;
    }
    if (w == 1) { snprintf(v->ask[0], sizeof v->ask[0], "%s", g_tb.words[4]); snprintf(v->ask[1], sizeof v->ask[1], "%s", g_tb.words[7]); snprintf(v->ok, sizeof v->ok, "%s", g_tb.words[9]); }
    else { snprintf(v->ask[0], sizeof v->ask[0], "%s", g_tb.words[5]); snprintf(v->ask[1], sizeof v->ask[1], "%s", g_tb.words[8]); snprintf(v->ok, sizeof v->ok, "%s", g_tb.words[6]); }
    snprintf(v->back, sizeof v->back, "%s", w == 2 ? g_tb.words[3] : "Back");   /* (Linebeck's: his Quit) */
    return 1;
}
void assist_train_click(int what) { int clips_event(int, int); if (clips_event(3, what)) return; g_tb.click = what + 1; }
/* the board's turn of a frame (from assist_st_apply while a board is on screen): the player's keys and clicks become
 * the board's choices, and the choices taps on the game's screens, one at a time as the game takes them */
static void tb_cursor(int s) {
    if (s < (g_tb.where == 2 ? 1 : 0) || s > 7) return;
    g_tb.cur = s;
    if (g_tb.where == 1 && tb_owned(s, g_tb.part) && tb_equipped(g_tb.part) != s) g_tb.goal = s;   /* (on the train at once, as the game does) */
    if (g_tb.where == 2) g_tb.goal = s;
}
static void tb_part(int k) {
    if (k < 0 || k > 3 || k == g_tb.part) return;
    g_tb.part = k; g_tb.goal = -1;
    g_tb.cur = g_tb.where == 1 ? tb_equipped(k) : 1;
    if (g_tb.cur < (g_tb.where == 2 ? 1 : 0) || g_tb.cur > 7) g_tb.cur = g_tb.where == 2 ? 1 : 0;
    if (g_tb.where == 2) g_tb.goal = g_tb.cur;
}
static void tb_step(const AssistInput *in, const AssistInput *pv, u16 dn) {
    TrainView v; if (!assist_train_view(&v)) return;
    int page = v.page;
    /* what the player asks for */
    int act = in->action && !pv->action, back = in->roll && !pv->roll;
    int dx = 0, dy = 0;
    {   static int sdir;
        int s = in->walk_x > 0.6f ? 1 : in->walk_x < -0.6f ? 2 : in->walk_y > 0.6f ? 3 : in->walk_y < -0.6f ? 4 : 0;
        if (s && s != sdir) { dx = s == 1 ? 1 : s == 2 ? -1 : 0; dy = s == 3 ? 1 : s == 4 ? -1 : 0; }
        sdir = s;
        if (dn & 0x10) dx = 1; if (dn & 0x20) dx = -1; if (dn & 0x40) dy = -1; if (dn & 0x80) dy = 1;
    }
    /* the kind: the item bar's and the item's buttons (pads' LB / RB; keys X / E), or DS L / R (Q / W) */
    int pk = (dn & 0x201) ? -1 : ((dn & 0x100) || (in->item && !pv->item)) ? 1 : 0;
    int click = g_tb.click - 1; g_tb.click = 0;
    if (page == 2) {   /* a question: its two answers */
        g_tb.buying = 0;
        if (dx) g_tb.btn = dx > 0;
        if (click == 22 || click == 23) { g_tb.btn = click == 23; act = 1; }
        if (back) { g_tb.btn = 0; act = 1; }
        if (act && g_nscript == 0) {
            if (g_tb.where == 1) tap(g_tb.btn ? 190 : 65, 96); else tap(g_tb.btn ? 190 : 62, 95);
            g_tb.tap_at = g_frames;
            if (g_tb.where == 1 && !g_tb.btn) g_tb.ok_at = 0;   /* (Go Back: the list again) */
        }
        return;
    }
    if (page == 3 && !g_tb.buying) {   /* Linebeck's price page left up (a Buy that didn't go): Quit */
        if (g_nscript == 0 && g_frames - g_tb.tap_at > 60) { tap(60, 170); g_tb.tap_at = g_frames; g_tb.ok_at = 0; }
        return;
    }
    if (click >= 0 && click <= 3) tb_part(click);
    else if (click >= 10 && click <= 17) tb_cursor(click - 10);
    else if (click == 20) act = 1;
    else if (click == 21) back = 1;
    if (pk) tb_part((g_tb.part + pk + 4) & 3);
    if (g_tb.where == 1 && dx) { int s = g_tb.cur + dx; tb_cursor(s); }
    if (g_tb.where == 2) { if (dy) tb_cursor(g_tb.cur + dy); if (dx) tb_part((g_tb.part + dx + 4) & 3); }
    if (back) { script_clear(); g_tb.goal = -1; g_tb.buying = 0; tap(16, 174); g_tb.tap_at = g_frames; return; }   /* (the game's back: puts back, leaves) */
    if (act && !g_tb.buying && g_tb.where == 1) {   /* (nothing changed: the game has no OK up, and OK means done: leave) */
        int same = 1; for (int k = 0; k < 4; k++) same &= tb_equipped(k) == g_tb.orig[k];
        if (same && g_tb.goal < 0) { act = 0; back = 1; }
    }
    if (back) { script_clear(); g_tb.goal = -1; g_tb.buying = 0; tap(16, 174); g_tb.tap_at = g_frames; return; }
    if (act && !g_tb.buying) {
        if (g_tb.where == 1) { g_tb.ok_sent = 1; }
        else if (v.afford) { g_tb.buying = 1; g_tb.goal = g_tb.cur; }
    }
    /* the taps, one at a time once the game has taken the last */
    if (g_nscript || g_frames - g_tb.tap_at < 10) return;
    if (page == 0) {   /* the kind page: straight on to the list (the board's first kind) */
        static const u8 kx[4] = {52, 86, 155, 205}, ky[4] = {81, 90, 90, 83};
        tap(kx[g_tb.part], ky[g_tb.part]); g_tb.gpart = g_tb.part; g_tb.tap_at = g_frames; return;
    }
    if (g_tb.gpart != g_tb.part) { static const u8 tx_[4] = {28, 64, 101, 135}; tap(tx_[g_tb.part], 21); g_tb.gpart = g_tb.part; g_tb.tap_at = g_frames; return; }
    if (g_tb.goal >= 0) {
        int sty[3]; tb_shown(sty); int lo = 99, hi = -1;
        for (int r = 0; r < 3; r++) if (sty[r] >= 0) { if (sty[r] == g_tb.goal) { tap(120, 65 + 36 * r); g_tb.goal = -1; g_tb.tap_at = g_frames; return; }
                                                      if (sty[r] < lo) lo = sty[r]; if (sty[r] > hi) hi = sty[r]; }
        if (hi < 0) return;
        tap(236, g_tb.goal < lo ? 51 : 153); g_tb.tap_at = g_frames; return;   /* (a row a tap) */
    }
    if (g_tb.where == 1 && g_tb.ok_sent) { g_tb.ok_sent = 0; tap(130, 172); g_tb.tap_at = g_tb.ok_at = g_frames; g_tb.btn = 1; return; }
    if (g_tb.where == 2 && g_tb.buying == 1) { tap(130, 172); g_tb.tap_at = g_tb.ok_at = g_frames; g_tb.buying = 2; return; }
    if (g_tb.where == 2 && g_tb.buying == 2) {   /* the price page: Buy once its buttons have slid in */
        static u64 seen;
        if (page != 3) { seen = 0; if (g_frames - g_tb.ok_at > 90) g_tb.buying = 0; return; }   /* (the price page never came) */
        if (!seen) seen = g_frames;
        if (g_frames - seen < 24) return;
        tap(200, 170); g_tb.tap_at = g_tb.buy_at = g_frames; g_tb.buying = 3; g_tb.btn = 1; seen = 0;
        return;
    }
    if (g_tb.where == 2 && g_tb.buying == 3) {   /* bought: "fit that new car to your train?" (else Buy again) */
        if (page == 2 || page == 1) g_tb.buying = 0;
        else if (g_frames - g_tb.buy_at > 60) g_tb.buying = 2;
        return;
    }
}
/* what the shopkeeper says now, from the game's own message (the shop's latest lookup in shop.bmg, dialogue.c) with
 * the game's variables filled in as it fills them: the price (codes FE 0D / FE 0E) of the ware picked and a treasure's
 * name (FE 08). '\n' between lines; "\x01" + '1' where the highlight starts, "\x01" + '0' where it ends */
int assist_st_shop_line(const char *file, int msg, char *out, int max) {
    /* (from the file as the game holds it, so the PC wording of rewritten pages is what shows; else the dump's) */
    char path[64]; snprintf(path, sizeof path, "English/Message/%s.bmg", file);
    u32 n = 0; const u8 *d = romfs_file(path, &n);
    if (!d || n < 0x40 || memcmp(d, "MESGbmg1", 8)) return -1;
    static u32 held; static char held_name[24];   /* (the file as the game holds it: its header in main RAM, the same first 64 bytes as the dump's) */
    if (strcmp(held_name, file)) { held = 0; snprintf(held_name, sizeof held_name, "%s", file); }
    int same = held && rd32(held) == 0x4753454Du;
    for (int b = 8; b < 64 && same; b += 4) same = rd32(held + b) == (u32)(d[b] | d[b + 1] << 8 | d[b + 2] << 16 | (u32)d[b + 3] << 24);
    if (!same) {
        held = 0;
        extern u8 *g_main;
        for (u32 off = 0; off + 64 < 0x3F0000 && !held; off += 4) {
            if (g_main[off] != 'M' || memcmp(g_main + off, "MESGbmg1", 8) || memcmp(g_main + off + 8, d + 8, 56)) continue;
            held = 0x02000000u + off;
        }
    }
    u32 hdr = held;
#define B8(o) (hdr ? (u32)rd8(hdr + (o)) : ((o) < n ? (u32)d[o] : 0u))
#define B16(o) (B8(o) | B8((o) + 1) << 8)
#define B32(o) (B16(o) | B16((o) + 2) << 16)
    u32 so = 0x20, inf = 0, dat = 0;
    for (int i = 0; i < 8; i++) {
        u32 mg = B32(so), sz = B32(so + 4);
        if (mg == 0x31464E49u) inf = so;
        if (mg == 0x31544144u) dat = so + 8;
        if (sz < 8) break;
        so += sz;
    }
    if (!inf || !dat) return -1;
    u32 cnt = B16(inf + 8), esz = B16(inf + 10);
    if (msg < 0 || (u32)msg >= cnt) return -1;
    u32 p = dat + (B32(inf + 0x10 + (u32)msg * esz) & ~1u);
    int k = 0, w = g_sv_pick >= 0 && g_sv_pick < g_sw_n ? g_sv_pick : -1;
    char tmp[48];
    for (int guard = 0; guard < 2000 && k < max - 48; guard++) {
        u16 ch = (u16)B16(p); p += 2;
        if (!ch) break;
        if (ch == 0x1A) {
            int sz = (int)B8(p); u32 c1 = B8(p + 1), c2 = B8(p + 2), c3 = B8(p + 3), c4 = B8(p + 4), c5 = B8(p + 5);
            if (sz >= 6 && c1 == 0xFF && c2 == 0 && c3 == 0) { out[k++] = 1; out[k++] = (sz >= 7 && (c4 | c5 << 8)) ? '1' : '0'; }
            else if (sz >= 4 && c1 == 0xFE && (c2 == 0x0D || c2 == 0x0E) && w >= 0) {
                int pr = shop_price_of(g_sw_actor[w], g_sw_id[w]);
                if (pr >= 0) { snprintf(tmp, sizeof tmp, "%d", pr); for (const char *q = tmp; *q; q++) out[k++] = *q; }
            } else if (sz >= 4 && c1 == 0xFE && c2 == 0x08 && w >= 0) {
                for (const char *q = assist_st_ware_name(g_sw_id[w]); *q && k < max - 8; q++) out[k++] = *q;
            }
            p += sz > 2 ? (u32)sz - 2 : 0;
            continue;
        }
        if (ch < 0x80) out[k++] = (char)ch;
        else if (ch < 0x800) { out[k++] = (char)(0xC0 | ch >> 6); out[k++] = (char)(0x80 | (ch & 63)); }
        else { out[k++] = (char)(0xE0 | ch >> 12); out[k++] = (char)(0x80 | ((ch >> 6) & 63)); out[k++] = (char)(0x80 | (ch & 63)); }
    }
#undef B8
#undef B16
#undef B32
    out[k] = 0;
    return k;
}
/* Lines that point at the top screen (a DS drawn with its top screen lit, message codes group 0 type 0x1E or 0x14:
 * Anjean's "Look, my dear. The closest one is here...", "South of the Forest Temple is a sanctuary ..."; playtest
 * 2026-12-19: "dialogue referencing the top screen"). 1 if the message the game looked up last has that code. Read from
 * the player's dump (the dialogue layer gives the file and message number; the code itself isn't kept in its text). */
int assist_st_top_look_msg(void) {
    const char *dialogue_st_recent_file(int k, int max_age);
    int dialogue_recent(const char *file, int max_age, char *out, int max);
    const char *f = dialogue_st_recent_file(0, 1 << 30);
    if (!f || strncmp(f, "st:", 3)) return 0;
    static char cf[32]; static int cm = -2, cres;
    char t[1024]; int m = dialogue_recent(f, 1 << 30, t, sizeof t);
    if (m < 0) return 0;
    if (m == cm && !strcmp(cf, f)) return cres;
    snprintf(cf, sizeof cf, "%s", f); cm = m; cres = 0;
    char path[64]; snprintf(path, sizeof path, "English/Message/%s.bmg", f + 3);
    u32 n = 0; const u8 *d = romfs_file(path, &n);
    if (!d || n < 0x30 || memcmp(d, "MESGbmg1", 8)) return 0;
    u32 so = 0x20, inf = 0, dat = 0;
    for (int i = 0; i < 8 && so + 8 <= n; i++) {
        u32 mg = d[so] | d[so + 1] << 8 | d[so + 2] << 16 | (u32)d[so + 3] << 24, sz = d[so + 4] | d[so + 5] << 8 | d[so + 6] << 16 | (u32)d[so + 7] << 24;
        if (mg == 0x31464E49u) inf = so;
        if (mg == 0x31544144u) dat = so + 8;
        if (sz < 8) break;
        so += sz;
    }
    if (!inf || !dat) return 0;
    u32 cnt = d[inf + 8] | d[inf + 9] << 8, esz = d[inf + 10] | d[inf + 11] << 8;
    if ((u32)m >= cnt) return 0;
    u32 o = inf + 0x10 + (u32)m * esz, p = dat + ((d[o] | d[o + 1] << 8 | d[o + 2] << 16 | (u32)d[o + 3] << 24) & ~1u);
    for (int guard = 0; guard < 2000 && p + 1 < n; guard++) {
        u16 ch = (u16)(d[p] | d[p + 1] << 8); p += 2;
        if (!ch) break;
        if (ch == 0x1A && p + 5 < n) {
            int sz = d[p];
            int ty = d[p + 2] | d[p + 3] << 8;
            if (sz >= 8 && d[p + 1] == 0 && (ty == 0x1E || ty == 0x14)) { cres = 1; break; }   /* (both put the DS icon in such lines:
                * 0x1E "Look, my dear. The closest one is here...", 0x14 "South of the Forest Temple ...", "This door will take you") */
            p += sz > 2 ? (u32)sz - 2 : 0;
        }
    }
    return cres;
}
