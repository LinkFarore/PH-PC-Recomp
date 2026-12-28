/* Playing without a pointer.
 *
 * Phantom Hourglass is played with the stylus: Link walks toward the stylus (the
 * further away, the faster), taps on people/objects/enemies talk to, pick up or
 * attack them, strokes are sword slashes, a circle around Link is a spin attack.
 * This module turns stick and button input into those stylus gestures, measured
 * against where Link really is on the screen:
 *
 *  - Link's screen position comes from the game itself: while the stylus is down the
 *    player controller stores the distance and angle from Link to the touch point.
 *  - The screen <-> ground mapping (for finding people and objects on the screen) is
 *    fitted continuously from the touch points and the ground points the game
 *    computes for them.
 *  - The action button looks for the nearest thing Link faces (actors with a hit
 *    cylinder), and taps it; with nothing there it is a sword slash.
 *
 * Gestures are short scripts of stylus positions, one per frame.
 */
#include <math.h>
#include "region.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "rt.h"
#include "gamestate.h"
#include "assist.h"
#include "itemicons.h"
#include "dialogue.h"
#include "romfs.h"
#include "single.h"

AssistInput g_assist;
int g_assist_mic;

#define G_GAME          0x027E0618u
#define G_MESSAGE       0x027E0C68u
#define G_PLAYER_POS    0x027E0F94u
#define G_PLAYER_ANGLE  0x027E0FACu
#define G_PLAYER_CTRL   0x027E0FB8u
#define G_ACTOR_MGR     0x027E0FE4u
#define G_PLAYER_LINK   0x027E0FC8u   /* PlayerLinkBase*: +0x3C the actor being carried (id, -1: none) */

static int in_ram(u32 a) { return a >= 0x02000000u && a < 0x02400000u; }
/* The game's touch-screen mode (DTCM 027E077C, UnkStruct_027e077c.mUnk_0): what the
 * lower screen is showing, from the game's own state rather than the picture.
 * Seen: 0 file screen, 1 play (field, sea, dungeons; the menu and item bars sit
 * on it), 4 the map, 13 drawing a bombchu's path, 21 Collection, 34 the Salvage
 * Arm, 44 the Sea Chart, 59 a panel over play (the Slate at sea). */
int game_ui_mode(void) { return gs_ui_mode(); }   /* gamestate.c */
/* a screen the game puts over play that has its own buttons (Back): not the field,
 * not a map (the pen), not a minigame with its own controls */
/* the game paused (Start: Continue / Save and Quit over the dimmed field): two flags
 * that change together only then (found by RAM diffs, pause vs play, menus, map) */
static int course_is(const char *name);
typedef struct { s16 x0, y0, x1, y1; s16 dx; } Target;   /* DS rect; dx: widescreen shift */
/* the pause screen's stripes: twelve 64x64 sprites of one tile over the whole screen
 * (every other line dark). Their indices on engine e go to idx (if given). */
static int pause_stripes(int e, int *idx) {
    const u8 *oam = &g_oam[e ? 0x400 : 0];
    int tile = -1, n = 0;
    for (int i = 0; i < 128; i++) {
        u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8), a2 = (u16)(oam[i * 8 + 4] | oam[i * 8 + 5] << 8);
        if ((a0 & 0x300) == 0x200 || (a0 >> 14) != 0 || (a1 >> 14) != 3) continue;   /* 64x64 only */
        int x = a1 & 0x1FF, y = a0 & 0xFF;
        if (x % 64 || y % 64 || x >= 256 || y >= 192) continue;
        if (tile < 0) tile = a2 & 0x3FF;
        if ((a2 & 0x3FF) != tile) continue;
        if (idx) idx[n] = i;
        n++;
    }
    return n >= 12 ? n : 0;
}
extern int g_screen_wide_ext;
/* the pause screen's buttons when they are sprites (the Salvage Arm's pause: only
 * Continue, in the stripes' palette), as rects; 0 when the buttons are backgrounds
 * (the field's pause) */
static int pause_sprite_buttons(Target *out, int max) {
    for (int e = 0; e < 2; e++) {
        int idx[128], n = pause_stripes(e, idx);
        if (!n) continue;
        const u8 *oam = &g_oam[e ? 0x400 : 0];
        int stripe_pal = oam[idx[0] * 8 + 5] >> 4, is_stripe[128] = {0};
        for (int k = 0; k < n; k++) is_stripe[idx[k]] = 1;
        int x0[128], y0[128], x1[128], y1[128], par[128], m = 0;
        for (int i = 0; i < 128; i++) {
            u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8);
            if (is_stripe[i] || (a0 & 0x300) == 0x200 || (oam[i * 8 + 5] >> 4) != stripe_pal) continue;
            int sh = a0 >> 14, sz = a1 >> 14; if (sh == 3) continue;
            static const u8 W[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, H[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
            int x = a1 & 0x1FF, y = a0 & 0xFF; if (x >= 256) x -= 512; if (y >= 192) y -= 256;
            x0[m] = x; y0[m] = y; x1[m] = x + W[sh][sz]; y1[m] = y + H[sh][sz]; par[m] = m; m++;
        }
        if (!m) return 0;
        for (int i = 0; i < m; i++) for (int j = i + 1; j < m; j++)
            if (x0[i] <= x1[j] && x0[j] <= x1[i] && y0[i] <= y1[j] && y0[j] <= y1[i]) {
                int a = i, b = j; while (par[a] != a) a = par[a]; while (par[b] != b) b = par[b]; if (a != b) par[b] = a;
            }
        int nt = 0;
        for (int i = 0; i < m && nt < max; i++) {
            int r = i; while (par[r] != r) r = par[r];
            if (r != i) continue;
            Target t = {(s16)x0[i], (s16)y0[i], (s16)x1[i], (s16)y1[i], (s16)g_screen_wide_ext};   /* (centred sprites: shifted with the picture) */
            for (int j = 0; j < m; j++) { int q = j; while (par[q] != q) q = par[q]; if (q != i) continue;
                if (x0[j] < t.x0) t.x0 = (s16)x0[j]; if (y0[j] < t.y0) t.y0 = (s16)y0[j]; if (x1[j] > t.x1) t.x1 = (s16)x1[j]; if (y1[j] > t.y1) t.y1 = (s16)y1[j]; }
            if (t.x1 - t.x0 >= 48 && t.y1 - t.y0 >= 16) out[nt++] = t;
        }
        for (int i = 1; i < nt; i++) for (int j = i; j > 0 && out[j - 1].y0 > out[j].y0; j--) { Target q = out[j]; out[j] = out[j - 1]; out[j - 1] = q; }   /* top first: Continue */
        return nt;
    }
    return 0;
}
/* the game paused (Start: Continue / Save and Quit over the dimmed field): in play, its
 * stripes up and 0x02058EFC 0. (A flag found first, 0x02060B9E = 1, stays 0 when Start
 * comes with the Menu bar open; both stay set on the title after Save and Quit.) */
static int paused(void) {
    return rd8(RGN(0x02058EFCu, 0x02058F5Cu, 0x02058BFCu, 0x020599BCu)) == 0 && rd32(G_GAME) == 2 && !course_is("demo_title") &&
           (pause_stripes(0, NULL) || pause_stripes(1, NULL));
}
/* the pause screen (Start: Continue / Save and Quit): PH's flags; Spirit Tracks': 0204A274 is 1 and 0204A250
 * (the touch screen's UI: 9 in play, 6 the menu bar) 0 only while it is up (found by comparing play, a new
 * game's first steps, the menu bar, the map view and the pause screen; 0204A264 alone is 1 in a new game) */
int assist_paused(void) { if (!g_game_ph) return gs_mode() == GS_ADVENTURE && rd8(0x0204A274u) == 1 && rd8(0x0204A250u) == 0; return paused(); }
static int ui_panel(void) {
    int m = game_ui_mode();
    return m > 1 && m != 4 && m != 13 && m != 34 && m != 44 && m < 128;
}
int overlay_resident(int n);
static float q12(u32 v) { return (float)(s32)v / 4096.0f; }

/* ------------------------------------------------------------- game state */
static int adventure(void) { return rd32(G_GAME) == 2; }
static int halted(void) { return rd8(G_MESSAGE + 4) != 0; }
static void player_pos(float *x, float *z) { *x = q12(rd32(G_PLAYER_POS)); *z = q12(rd32(G_PLAYER_POS + 8)); }
/* Link's state machine (gLinkState, gLinkStates): 0 move, 1 item (sword/items), 2
 * interact, 3 follow, 4 roll, 5 damage, 6 cutscene; -1 unknown */
#define G_LINK_STATE  0x027E0FD0u
#define G_LINK_STATES 0x027E0FDCu
static int link_state(void) {
    u32 cur = rd32(G_LINK_STATE), tab = rd32(G_LINK_STATES);
    if (!in_ram(cur) || !in_ram(tab)) return -1;
    for (int i = 0; i < 7; i++) if (rd32(tab + 4 * i) == cur) return i;
    return -1;
}
/* Link holds something over his head (a pot, a rock, the Boss Key). His record keeps the
 * held actor's reference (+0x3C id, +0x40 table index) and the game looks it up the way
 * ActorManager::GetActor does: the actor at that index, alive, with that id. The reference can
 * outlive the actor: a bomb that goes off in his hands while he walks leaves it set (issue 5 on
 * 0.9.5: "the throw prompt is always showing", and Action threw nothing: Link swung at the
 * bomb flowers instead of lifting them). So the actor itself is checked, as the game does. */
static int carrying(void) {
    u32 pl = rd32(G_PLAYER_LINK);
    if ((pl >> 24) != 0x02) return 0;
    u32 id = rd32(pl + 0x3C); s32 idx = (s32)rd32(pl + 0x40);
    if (id == 0xFFFFFFFFu || idx < 0 || idx >= 1024) return 0;
    u32 am = rd32(G_ACTOR_MGR), tab = in_ram(am) ? rd32(am + 0x10) : 0;
    if (!in_ram(tab)) return 1;   /* (no table to look in: trust the record, as before) */
    u32 a = rd32(tab + 4 * (u32)idx);
    return in_ram(a) && rd8(a + 0x118) && rd32(a + 8) == id;
}
static float facing(void) { return (float)rd16(G_PLAYER_ANGLE) * (6.2831853f / 65536.0f); }   /* 0 = down */

/* ------------------------------------------------------------- measurement */
static float g_lsx = 128, g_lsy = 80;   /* Link on the touch screen */
static int g_prev_touch, g_prev_tx, g_prev_ty;
/* frames the stick's walking pen has been down: a walk shorter than this is held
 * down on Link before the pen lifts, so a flick never reads as a tap (< 21) */
#define WALK_MIN_DOWN 26
#define WALK_MAX_HOLD 60
static int g_walk_down;
/* Whose pen is down: the stick's walk (or its pen resting on Link after a flick) set
 * g_walk_mark this frame; g_walk_pen keeps it while the pen stays up after a walk, and
 * is cleared by any other touch (the mouse, the pointer, a button's script). A walk's
 * pen is no stylus: the game's sword and roll decisions below ignore it (issue 6 on
 * 0.9.5, "Link still does the same thing when moving"). With a real stick's small
 * wobble the pen point trembles a few pixels; at the screen's edge that reads as the
 * roll's edge scribble, after a slow stretch as a fast stroke (a slash), and the
 * stick dipping into its dead zone for a frame made a lift the game didn't see, then
 * a jump. The jump rule and the gesture reset (lesson 25) only covered the jumps. */
static int g_walk_mark, g_walk_pen;
static int ram_or_dtcm(u32 a) { return in_ram(a) || (a >= 0x027E0000u && a < 0x02800000u); }   /* (the out values sit on the stack, in DTCM) */
/* PlayerControl::func_ov00_020b0b0c (r0 this, r1 angle out, r2 item out, r3 kind out):
 * the sword's touch decision (a tap, a fast stroke after a slow one, a circle). */
void f_ov000_020b0aac_orig(Cpu *c), f_ov000_020b0b0c_orig(Cpu *c), hle_sword_touch_orig(Cpu *c);
void hle_sword_touch(Cpu *c) {
    u32 pc = c->r[0], item = c->r[2];
    int using_item = in_ram(pc) && rd8(pc + 0x79);   /* (mUsingEquipItem: an item's own touch, left alone) */
    RGN(f_ov000_020b0aac_orig, f_ov000_020b0b0c_orig, hle_sword_touch_orig, hle_sword_touch_orig)(c);
    static int on = -1; if (on < 0) { const char *e = getenv("PH_WALKGUARD"); on = !(e && *e == '0'); }
    if (on && g_game_ph && g_walk_pen && c->r[0] && !using_item && ram_or_dtcm(item) && rd32(item) == 0) {
        static int lg = -1; if (lg < 0) lg = getenv("PH_TAPLOG") != NULL;
        if (lg) fprintf(stderr, "[walkguard] f%llu sword decision ignored (kind %d)\n", (unsigned long long)g_frames, ram_or_dtcm(c->r[3]) ? (int)rd32(c->r[3]) : -1);
        c->r[0] = 0;
    }
}
/* PlayerControl::func_ov00_020b12d0 (r0 this, r1 angle out): the roll's edge check (the
 * pen fast at the screen's edge), asked by the roll state before Link rolls */
void f_ov000_020b1270_orig(Cpu *c), f_ov000_020b12d0_orig(Cpu *c), hle_roll_touch_orig(Cpu *c);
void hle_roll_touch(Cpu *c) {
    RGN(f_ov000_020b1270_orig, f_ov000_020b12d0_orig, hle_roll_touch_orig, hle_roll_touch_orig)(c);
    static int on = -1; if (on < 0) { const char *e = getenv("PH_WALKGUARD"); on = !(e && *e == '0'); }
    if (on && g_game_ph && g_walk_pen && c->r[0]) {
        static int lg = -1; if (lg < 0) lg = getenv("PH_TAPLOG") != NULL;
        if (lg) fprintf(stderr, "[walkguard] f%llu roll check ignored\n", (unsigned long long)g_frames);
        c->r[0] = 0;
    }
}
/* Direct movement (Settings > Controls > Movement, "Direct", the default since 0.9.6; "Simulated
 * touch" is the pen walk below): the stick walks Link through the
 * game's own movement code without a pen. Link's move state asks PlayerControl for a speed
 * (func_ov00_020b034c: from how far the stylus is from him, 0..1) and a world angle (GetTouchAngle,
 * 0 = +z, 0x4000 = +x); with no stylus down both answer 0 unless the game's own pad mode is on
 * (mUnk_7f, +0xac; StraDaMa's D-Pad Patch works through the same branch). Both are wrapped: while
 * the stick is pushed and no stylus is down, they answer the stick's speed and direction, so no
 * pen point stands in for the stick, no touch is made and nothing can read one as a stroke. */
int g_direct_move = -1;   /* the setting (frontend_menu.inc, "direct_movement", default 1; -1: not read yet) */
static int g_dm_on; static u16 g_dm_ang; static u32 g_dm_speed;   /* this frame's stick for the getters */
static int direct_move(void) {
    if (g_direct_move < 0) { const char *e = getenv("PH_DIRECT"); g_direct_move = e ? atoi(e) != 0 : 1; }
    return g_direct_move && g_game_ph;
}
int assist_direct_active(void) { return g_dm_on; }
void f_ov000_020b02c8_orig(Cpu *c), f_ov000_020b0328_orig(Cpu *c), hle_touch_angle_orig(Cpu *c);
void hle_touch_angle(Cpu *c) {   /* PlayerControl::GetTouchAngle (r0 this) -> s16 */
    u32 pc = c->r[0];
    RGN(f_ov000_020b02c8_orig, f_ov000_020b0328_orig, hle_touch_angle_orig, hle_touch_angle_orig)(c);
    if (g_dm_on && in_ram(pc) && (s16)rd16(pc + 0x60) < 0) c->r[0] = (u32)(s32)(s16)g_dm_ang;
}
void f_ov000_020b02ec_orig(Cpu *c), f_ov000_020b034c_orig(Cpu *c), hle_touch_speed_orig(Cpu *c);
void hle_touch_speed(Cpu *c) {   /* PlayerControl::func_ov00_020b034c (r0 this) -> speed, 4096 = full */
    u32 pc = c->r[0];
    RGN(f_ov000_020b02ec_orig, f_ov000_020b034c_orig, hle_touch_speed_orig, hle_touch_speed_orig)(c);
    if (g_dm_on && in_ram(pc) && (s16)rd16(pc + 0x60) < 0) c->r[0] = g_dm_speed;
}
static int walk_touch_young(void) {   /* the game's own touch timer (PlayerControl +0x60) still says tap */
    u32 pc = rd32(0x027E0FB8u);
    return in_ram(pc) && (s16)rd16(pc + 0x60) < 24;
}
/* screen offset from Link = M * ground offset from Link (x right, z down), least squares
 * with forgetting so it follows camera changes */
static double g_sxx, g_sxz, g_szz, g_bx_x, g_bx_z, g_by_x, g_by_z, g_wsum;
float g_assist_m[4] = {31.0f, 0.0f, 0.0f, 26.0f};
#define g_m g_assist_m

static void measure(void) {
    u32 pc = rd32(G_PLAYER_CTRL);
    if (!g_prev_touch || !in_ram(pc) || !adventure()) return;
    float tx = (float)(s32)rd32(pc + 0x10), ty = (float)(s32)rd32(pc + 0x14);
    /* only once the game has taken this touch (it updates every other frame) */
    if (tx < 0 || ty < 0 || fabsf(tx - g_prev_tx) > 4 || fabsf(ty - g_prev_ty) > 4) return;
    float dist = q12(rd32(pc + 0x58));
    float ang = (float)(u16)rd16(pc + 0x6A) * (6.2831853f / 65536.0f);
    if (dist < 4 || dist > 400) return;
    float lx = tx - dist * sinf(ang), ly = ty - dist * cosf(ang);
    if (lx < -32 || lx > 288 || ly < -32 || ly > 224) return;   /* mid-transition */
    g_lsx = lx; g_lsy = ly;
    /* the ground point the game found for this touch */
    float px, pz; player_pos(&px, &pz);
    float wx = q12(rd32(pc + 0x38)) - px, wz = q12(rd32(pc + 0x40)) - pz;
    float sx = tx - g_lsx, sy = ty - g_lsy;
    if (wx * wx + wz * wz < 0.25f || wx * wx + wz * wz > 100) return;
    const double k = 0.97;   /* forgetting */
    g_sxx = g_sxx * k + wx * wx; g_sxz = g_sxz * k + wx * wz; g_szz = g_szz * k + wz * wz;
    g_bx_x = g_bx_x * k + sx * wx; g_bx_z = g_bx_z * k + sx * wz;
    g_by_x = g_by_x * k + sy * wx; g_by_z = g_by_z * k + sy * wz;
    g_wsum = g_wsum * k + 1;
    /* ridge toward a typical field camera (31 px per unit across, 26 down), so a
     * direction never walked keeps a sensible scale */
    const double lam = 3.0, px0 = 31.0, pz0 = 26.0;
    double sxx = g_sxx + lam, szz = g_szz + lam, sxz = g_sxz;
    double bxx = g_bx_x + lam * px0, bxz = g_bx_z, byx = g_by_x, byz = g_by_z + lam * pz0;
    double det = sxx * szz - sxz * sxz;
    if (det > 1e-6) {
        float a = (float)((bxx * szz - bxz * sxz) / det), b = (float)((bxz * sxx - bxx * sxz) / det);
        float c = (float)((byx * szz - byz * sxz) / det), d = (float)((byz * sxx - byx * sxz) / det);
        if (a > 8 && a < 120 && d > 8 && d < 120) { g_m[0] = a; g_m[1] = b; g_m[2] = c; g_m[3] = d; }
    }
}
/* The game's camera (UnkStruct_027e0f64::func_0208b180, as PlayerControl uses it
 * for the pen's ground point, 020b78c4 -> itcm 01ffb7ec): +4 half field of view
 * (angle), +8 aspect, +0x1c camera-to-world rotation (rows, q12; the camera looks
 * down its -z), +0x260 position, +0x26c the point it looks at.
 * Projecting with it gives exact screen positions for Link and anything else. */
static u32 camera(void) {
    u32 m = rd32(0x027E0F64);
    if (!in_ram(m)) return 0;
    u32 mode = rd32(0x027E077C);
    if (mode > 255) return 0;
    u32 cam = rd32(m + ((rd8(RGN(0x02056BE4, 0x02056C28, 0x020568F8, 0x020578AC) + mode) & 1) ? 8 : 4));
    return in_ram(cam) ? cam : 0;
}
static int project(float wx, float wy, float wz, float *sx, float *sy) {
    u32 cam = camera();
    if (!cam) return 0;
    float t = tanf((float)(s16)rd16(cam + 4) * (6.2831853f / 65536.0f)), asp = q12(rd32(cam + 8));
    if (t <= 0.01f || asp <= 0.01f) return 0;
    float d[3] = {wx - q12(rd32(cam + 0x260)), wy - q12(rd32(cam + 0x264)), wz - q12(rd32(cam + 0x268))}, v[3];
    for (int j = 0; j < 3; j++) {
        v[j] = 0;
        for (int i = 0; i < 3; i++) v[j] += q12(rd32(cam + 0x1C + 12 * i + 4 * j)) * d[i];
    }
    if (v[2] > -0.05f) return 0;   /* behind the camera */
    *sx = 128.0f * (1.0f - v[0] / v[2] / (asp * t));
    *sy = (v[1] / v[2] / t + 1.0f) * (4096.0f / 42.0f);
    return 1;
}
static int link_projected(float *x, float *y) {
    static float h = -1; if (h < 0) { const char *e = getenv("PH_LINKH"); h = e ? (float)atof(e) : 0.45f; }
    return project(q12(rd32(G_PLAYER_POS)), q12(rd32(G_PLAYER_POS + 4)) + h, q12(rd32(G_PLAYER_POS + 8)), x, y);
}
void assist_proj_debug(float *x, float *y) { if (!link_projected(x, y)) *x = *y = -999; }
int assist_project_dbg(float x, float y, float z, float *sx, float *sy) { int assist_st_project_dbg(float, float, float, float *, float *); return g_game_ph ? project(x, y, z, sx, sy) : assist_st_project_dbg(x, y, z, sx, sy); }
void assist_st_link_screen(float *, float *);
void assist_link_screen(float *x, float *y) { if (!g_game_ph) { assist_st_link_screen(x, y); return; } *x = g_lsx; *y = g_lsy; }
static void to_screen(float wx, float wz, float *sx, float *sy) {   /* ground offset from Link */
    if (project(q12(rd32(G_PLAYER_POS)) + wx, q12(rd32(G_PLAYER_POS + 4)), q12(rd32(G_PLAYER_POS + 8)) + wz, sx, sy)) return;
    *sx = g_lsx + g_m[0] * wx + g_m[1] * wz;
    *sy = g_lsy + g_m[2] * wx + g_m[3] * wz;
}
/* where Link is on the touch screen: projected through the game's camera (the point
 * the game measures touches from is about 0.45 units above his feet); the touch-based
 * measurement is the fallback */
static void locate_link(void) {
    float x, y;
    measure();   /* also keeps the fitted scale up to date */
    if (adventure() && link_projected(&x, &y) && x > -64 && x < 320 && y > -64 && y < 256) { g_lsx = x; g_lsy = y; }
}

/* ------------------------------------------------------------- targets */
static int skip_type(u32 t) {
    static const char *skip[] = {"NAVI", "FCNV", "WSNV", "PLYR", 0};
    char s[5] = {(char)(t >> 24), (char)(t >> 16), (char)(t >> 8), (char)t, 0};
    for (int i = 0; skip[i]; i++) if (!strcmp(s, skip[i])) return 1;
    return 0;
}
/* the nearest thing in front of Link within reach; 1 and its ground offset if found */
static u32 g_ft_actor;   /* the actor find_target chose last (the hook's aim follows it) */
static int find_target(float reach, float *ox, float *oz, u32 *type) {
    u32 am = rd32(G_ACTOR_MGR);
    if (!in_ram(am)) return 0;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    if (!in_ram(tab) || n <= 0 || n > 512) return 0;
    float px, pz; player_pos(&px, &pz);
    float f = facing(), fx = sinf(f), fz = cosf(f);
    float best = 1e9f;
    int found = 0;
    for (int i = 0; i < n; i++) {
        u32 a = rd32(tab + 4 * i);
        if (!in_ram(a)) continue;
        if (!rd8(a + 0x118) || !rd8(a + 0x11A)) continue;   /* alive, visible */
        if (rd32(a + 0x88) == 0) continue;                  /* no hit cylinder: scenery, effects */
        u32 t = rd32(a + 4);
        if (skip_type(t)) continue;
        float dx = q12(rd32(a + 0x48)) - px, dz = q12(rd32(a + 0x50)) - pz;
        float d = sqrtf(dx * dx + dz * dz);
        if (d > reach || d < 0.05f) continue;
        float cosang = (dx * fx + dz * fz) / d;
        if (cosang < 0.2f && d > 0.9f) continue;             /* behind Link (unless touching) */
        float score = d * (2.0f - cosang);
        if (score < best) { best = score; *ox = dx; *oz = dz; *type = t; found = 1; g_ft_actor = a; }
    }
    return found;
}

/* ------------------------------------------------------------- what Action does
 * One list of things Action can act on: people and creatures (actors, by the
 * category the game gives them at +0x12C) and map objects (by their map-file type,
 * mapobj.c). The target is the best one in the direction the player is steering
 * (the stick, else the way Link faces), held while it stays reasonable so the prompt
 * doesn't flicker between neighbours. */
enum { V_NONE, V_SPEAK, V_READ, V_LIFT, V_OPEN, V_GRAB, V_CHECK, V_THROW, V_ATTACK, V_BLOW };
static const char *const k_verb[] = {"", "Speak", "Read", "Lift", "Open", "Grab", "Check", "Throw", "Attack", "Blow"};
static int g_act_blow;   /* the action button is held on something to blow at (a lit candle): it blows */
typedef struct {
    int verb;
    u32 ref;             /* actor or map object */
    float x, y, z;       /* world position */
    float head;          /* prompt height above y */
    float front_x, front_z, has_front;   /* signs: the side they're read from */
    int mt;              /* map objects: the type (0 for actors) */
} Cand;
static Cand g_tgt;       /* the current target (verb V_NONE: none) */
static int g_tgt_frames;

static u32 mark_painting(void);
static int map_verb(int type) {
    switch (type) {
    case 31: case 35: return V_READ;                         /* signs */
    case 148: return V_READ;                                 /* the number sign at Oshus's sword door (Mercay; one in the
                                                              * game): pressed, it opens the drawing panel (touch mode 54) */
    case 2: case 3: case 14: case 53: return V_LIFT;         /* rock, pots, barrel (type 1 is grass: cut, not lifted) */
    case 10: return V_OPEN;                                  /* treasure chest */
    case 90: return V_OPEN;                                  /* a big chest (a dungeon's item: the Temple of Courage's bow;
                                                              * state 3 while closed, as type 91's) */
    case 91: return V_OPEN;                                  /* the big chest a boss leaves (Heart Container): state 3
                                                              * while closed, 8 once opened */
    case 115: return V_READ;                                 /* a book open on a desk (houses: always beside its desk,
                                                              * type 51; Isle of Gust, Mercay, Molida, Bannan...) */
    case 71: return V_GRAB;                                  /* a pull handle on a wall (the Temple of the Ocean King B2:
                                                              * taken hold of, the game shows an arrow button to pull) */
    default: return V_NONE;
    }
}
static int actor_verb(u32 a, u32 type, float *head) {
    char s[5] = {(char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type, 0};
    u32 cat = rd32(a + 0x12C);
    *head = 1.5f;
    if (!strcmp(s, "POST")) { *head = 1.2f; return V_CHECK; }   /* mailbox */
    if (cat == 5) return V_SPEAK;
    if (cat == 4) { *head = 0.9f; return V_LIFT; }
    if (cat == 3) { *head = 1.2f; return V_GRAB; }
    if (cat == 2) { *head = 1.0f; return V_ATTACK; }
    return V_NONE;
}
static float verb_reach(int v) {
    switch (v) {
    case V_SPEAK: return 3.2f;
    case V_READ: return 2.4f;
    case V_ATTACK: return 2.6f;
    case V_CHECK: return 2.6f;
    case V_BLOW: return 2.2f;   /* (the game's breath reaches about that far, the way Link faces) */
    default: return 2.0f;
    }
}
/* the steering direction on the ground */
static void steer_dir(float *dx, float *dz) {
    float m = sqrtf(g_assist.walk_x * g_assist.walk_x + g_assist.walk_y * g_assist.walk_y);
    if (m > 0.3f) { *dx = g_assist.walk_x / m; *dz = g_assist.walk_y / m; return; }
    float f = facing(); *dx = sinf(f); *dz = cosf(f);
}
static float cand_score(const Cand *c, float px, float pz, float dx, float dz) {
    float ox = c->x - px, oz = c->z - pz, d = sqrtf(ox * ox + oz * oz);
    if (d > verb_reach(c->verb) + ((c->mt == 90 || c->mt == 91) ? 1.0f : 0.0f)) return -1;   /* (a big chest is 2 wide: Link
                                                                                          * standing at it is ~2 from its middle) */
    float cosang = d > 0.01f ? (ox * dx + oz * dz) / d : 1;
    if (cosang < 0.25f && d > 0.9f) return -1;   /* behind / beside (unless touching) */
    float s = d * (1.7f - cosang);
    if (c->verb == V_ATTACK) s += 0.6f;           /* talking / lifting beats a nearby enemy */
    return s;
}
static void choose_target(void) {
    Cand best = {0}; float best_s = 1e9f;
    float px, pz; player_pos(&px, &pz);
    float py = q12(rd32(G_PLAYER_POS + 4));
    float dx, dz; steer_dir(&dx, &dz);
    /* actors */
    u32 am = rd32(G_ACTOR_MGR);
    if (in_ram(am)) {
        int n = rd16(am); u32 tab = rd32(am + 0x10);
        for (int i = 0; in_ram(tab) && i < n && i < 512; i++) {
            u32 a = rd32(tab + 4 * i);
            if (!in_ram(a) || !rd8(a + 0x118) || !rd8(a + 0x11A) || rd32(a + 0x88) == 0) continue;
            u32 t = rd32(a + 4);
            if (skip_type(t)) continue;
            Cand c = {0}; c.ref = a;
            c.verb = actor_verb(a, t, &c.head);
            if (!c.verb) continue;
            c.x = q12(rd32(a + 0x48)); c.y = q12(rd32(a + 0x4C)); c.z = q12(rd32(a + 0x50));
            if (fabsf(c.y - py) > 2.0f) continue;   /* another floor */
            /* a block is grabbed from beside it: Link standing on top of one (a block is a
             * unit tall) was offered "Grab", and Action tried to take hold of what he stood on */
            if (c.verb == V_GRAB && fabsf(c.y - py) > 0.5f) continue;
            float s = cand_score(&c, px, pz, dx, dz);
            if (s < 0) continue;
            if (g_tgt.verb && g_tgt.ref == a) s *= 0.7f;
            if (s < best_s) { best_s = s; best = c; }
        }
    }
    /* map objects */
    u32 mgr = rd32(0x027E0F68u);
    if (in_ram(mgr)) {
        u32 arr = rd32(mgr + 0xC), n = rd32(mgr + 0x10);
        for (u32 i = 0; in_ram(arr) && i < n && i < 512; i++) {
            u32 o = rd32(arr + 4 * i);
            if (!in_ram(o)) continue;
            int mt = mapobj_type(o), v = map_verb(mt);
            if (!v && o == mark_painting() && rd32(o + 8) == 0) v = V_CHECK;   /* the torch painting, hanging idle */
            if (!v && mt == 6 && rd32(o + 8) == 1) v = V_BLOW;                 /* a candle, burning (state 1) */
            if (!v && mt == 18 && rd32(o + 8) != 2) v = V_BLOW;                /* a windmill not yet set turning for good
                                                                                  (ov019 02172e38: state 2 keeps spinning) */
            if (!v && mt == 36 && rd32(o + 8) == 2) v = V_LIFT;                /* a bomb flower with its bomb grown (state 2;
                                                                                  0 once picked, back to 2 some 8 s later): a tap
                                                                                  on it picks the bomb, as on the DS (issue 5: Action
                                                                                  swung the sword beside the Isle of Gust's flowers) */
            if ((mt == 91 || mt == 90) && rd32(o + 8) != 3) v = V_NONE;      /* (still rising, or opened) */
            if (mt == 10 && rd32(o + 8) == 8) v = V_NONE;                     /* a chest already opened (state 8; 3 while closed):
                                                                                  "Open" stayed over Molida's hideaway chest */
            if (!v) continue;
            Cand c = {0}; c.ref = o; c.verb = v; c.mt = mt;
            c.x = q12(rd32(o + 0x18)); c.y = q12(rd32(o + 0x1C)); c.z = q12(rd32(o + 0x20));
            if (fabsf(c.y - py) > 2.0f) continue;
            /* a sign is read standing beside it: one below a ledge Link is up on (or above
             * one he is under) showed the prompt, and Action walked him to the edge for
             * nothing (issue 5; a ledge is 1.2 up) */
            if (v == V_READ && mt != 115 && fabsf(c.y - py) > 0.6f) continue;
            if (mt == 115 && (c.y - py < -0.3f || c.y - py > 1.4f)) continue;   /* (a book lies on its desk, above the floor) */
            c.head = v == V_READ ? 1.3f : v == V_OPEN ? 1.1f : v == V_BLOW ? 1.9f : 0.9f;
            if (mt == 115) {   /* the book is drawn on its desk (type 51), not where the object stands (beside the desk, by its
                                * stool): Molida's hideaway took the tap on the stool, nothing opened, and the prompt floated
                                * over Link; the tap and the prompt go to the desk's top, where the DS's tap reads it */
                float bd = 1.8f;
                for (u32 j = 0; j < n && j < 512; j++) {
                    u32 d = rd32(arr + 4 * j);
                    if (!in_ram(d) || mapobj_type(d) != 51) continue;
                    float ex = q12(rd32(d + 0x18)), ez = q12(rd32(d + 0x20)), dd = sqrtf((ex - c.x) * (ex - c.x) + (ez - c.z) * (ez - c.z));
                    if (dd < bd) { bd = dd; c.x = ex; c.z = ez; c.y = q12(rd32(d + 0x1C)) + 0.3f; c.head = 0.7f; }   /* (the tap, 0.35 up, lands on the book's pages) */
                }
            }
            if (mt == 91) c.head = 1.6f;   /* (twice a chest's size) */
            if (mt == 71) { c.y += 0.55f; c.head = 0.6f; }   /* (the handle is a unit up the wall: the tap goes on it) */
            if (v == V_READ && mt != 115) {   /* read from the front: MPOB angle (sixteenths of a turn, 0 = facing +z) */
                float a = (float)(rd8(o + 0x2E) & 15) * (6.2831853f / 16.0f);
                c.front_x = sinf(a); c.front_z = cosf(a); c.has_front = 1;
            }
            float s = cand_score(&c, px, pz, dx, dz);
            if (s < 0) continue;
            if (g_tgt.verb && g_tgt.ref == o) s *= 0.7f;
            if (s < best_s) { best_s = s; best = c; }
        }
    }
    if (best.verb && g_tgt.ref == best.ref) g_tgt_frames++; else g_tgt_frames = 0;
    g_tgt = best;
}

/* something a tap at (sx, sy) on the touch screen would act on (talk, read, lift, open...):
 * a young touch lifted there is such a tap. Enemies don't count (a tap on one attacks) */
static int world_screen(float x, float y, float z, float *sx, float *sy);
static int tap_would_act(float tx, float ty, float rad) {
    float py = q12(rd32(G_PLAYER_POS + 4)), sx, sy;
    u32 am = rd32(G_ACTOR_MGR);
    if (in_ram(am)) {
        int n = rd16(am); u32 tab = rd32(am + 0x10);
        for (int i = 0; in_ram(tab) && i < n && i < 512; i++) {
            u32 a = rd32(tab + 4 * i);
            if (!in_ram(a) || !rd8(a + 0x118) || !rd8(a + 0x11A) || rd32(a + 0x88) == 0) continue;
            u32 t = rd32(a + 4); float head;
            if (skip_type(t)) continue;
            int v = actor_verb(a, t, &head);
            if (!v || v == V_ATTACK) continue;
            float x = q12(rd32(a + 0x48)), y = q12(rd32(a + 0x4C)), z = q12(rd32(a + 0x50));
            if (fabsf(y - py) > 2.0f) continue;
            if (world_screen(x, y + 0.5f, z, &sx, &sy) && (sx - tx) * (sx - tx) + (sy - ty) * (sy - ty) < rad * rad) return 1;
        }
    }
    u32 mgr = rd32(0x027E0F68u);
    if (in_ram(mgr)) {
        u32 arr = rd32(mgr + 0xC), n = rd32(mgr + 0x10);
        for (u32 i = 0; in_ram(arr) && i < n && i < 512; i++) {
            u32 o = rd32(arr + 4 * i);
            if (!in_ram(o) || !map_verb(mapobj_type(o))) continue;
            float x = q12(rd32(o + 0x18)), y = q12(rd32(o + 0x1C)), z = q12(rd32(o + 0x20));
            if (fabsf(y - py) > 2.0f) continue;
            if (world_screen(x, y + 0.5f, z, &sx, &sy) && (sx - tx) * (sx - tx) + (sy - ty) * (sy - ty) < rad * rad) return 1;
        }
    }
    return 0;
}

/* the nearest enemy (actor category 2) in front of Link within reach: its ground offset */
static int find_enemy(float reach, float *ox, float *oz) {
    u32 am = rd32(G_ACTOR_MGR);
    if (!in_ram(am)) return 0;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    float px, pz; player_pos(&px, &pz);
    float f = facing(), fx = sinf(f), fz = cosf(f), best = 1e9f;
    int found = 0;
    for (int i = 0; in_ram(tab) && i < n && i < 512; i++) {
        u32 a = rd32(tab + 4 * i);
        if (!in_ram(a) || !rd8(a + 0x118) || !rd8(a + 0x11A) || rd32(a + 0x12C) != 2) continue;
        float dx = q12(rd32(a + 0x48)) - px, dz = q12(rd32(a + 0x50)) - pz, d = sqrtf(dx * dx + dz * dz);
        if (d > reach || d < 0.05f || (dx * fx + dz * fz) / d < 0.5f) continue;
        if (d < best) { best = d; *ox = dx; *oz = dz; found = 1; }
    }
    return found;
}

/* what Link carries (PlayerLink +0x3C: the actor's id, Actor +8), or 0 */
static u32 carried_actor(void) {
    u32 pl = rd32(G_PLAYER_LINK), am = rd32(G_ACTOR_MGR);
    if (!in_ram(pl) || !in_ram(am)) return 0;
    u32 id = rd32(pl + 0x3C);
    if (id == 0xFFFFFFFFu) return 0;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    for (int i = 0; in_ram(tab) && i < n && i < 512; i++) {
        u32 a = rd32(tab + 4 * i);
        if (in_ram(a) && rd32(a + 8) == id) return a;
    }
    return 0;
}
/* a Force Gem in Link's hands: the free pedestal for it (map object type 21) he faces
 * within reach. On the DS the player taps the pedestal; the game takes the tapped spot
 * as the throw's target and sets the gem there when a pedestal lies within one tile of
 * it (ov017 0215e298), so a throw straight ahead or a drop at Link's feet missed it
 * unless he stood just so. */
#define FORCE_GEM 0x464F5243u   /* 'FORC' */
/* a map object of type 21 by its class, as the game asks (vtable +0x1C returns the
 * type): that function is "return 21" (ARM mov r0, #0x15; bx lr, or the Thumb pair) */
static int map_type_is(u32 o, int type) {
    u32 vt = rd32(o), fn = in_ram(vt) ? rd32(vt + 0x1C) : 0;
    if (fn < 0x01FF8000u || fn >= 0x02400000u) return 0;
    if (fn & 1) { fn &= ~1u; return rd16(fn) == (0x2000u | (u32)type) && rd16(fn + 2) == 0x4770u; }
    return rd32(fn) == (0xE3A00000u | (u32)type) && rd32(fn + 4) == 0xE12FFF1Eu;
}
static int gem_pedestal(float *gx, float *gy, float *gz) {
    u32 held = carried_actor();
    if (!held || rd32(held + 4) != FORCE_GEM) return 0;
    u32 mgr = rd32(0x027E0F68u), am = rd32(G_ACTOR_MGR);
    if (!in_ram(mgr)) return 0;
    float px, pz; player_pos(&px, &pz);
    float py = q12(rd32(G_PLAYER_POS + 4)), f = facing(), fx = sinf(f), fz = cosf(f), best = 1e9f;
    int found = 0;
    u32 arr = rd32(mgr + 0xC), n = rd32(mgr + 0x10);
    for (u32 i = 0; in_ram(arr) && i < n && i < 512; i++) {
        u32 o = rd32(arr + 4 * i);
        if (!in_ram(o) || (mapobj_type(o) != 21 && !map_type_is(o, 21))) continue;
        float x = q12(rd32(o + 0x18)), y = q12(rd32(o + 0x1C)), z = q12(rd32(o + 0x20));
        float dx = x - px, dz = z - pz, d = sqrtf(dx * dx + dz * dz);
        if (fabsf(y - py) > 2.5f || d > 3.4f) continue;   /* (measured: from 4 units the throw falls short) */
        float ahead = d > 0.05f ? (dx * fx + dz * fz) / d : 1;
        if (d > 3.0f && ahead < 0.25f) continue;   /* (farther ones only when he faces them) */
        int taken = rd32(o + 8) != 0 || rd32(o + 0x64) != 0xFFFFFFFFu;   /* (filled: its state +8 goes 0 (empty) -> 2 (the gem
                                                      * lands; +0x64 refers to it) -> 4 (set, the gem becomes part of it);
                                                      * or a gem lies on it) */
        if (in_ram(am)) {
            int na = rd16(am); u32 tab = rd32(am + 0x10);
            for (int k = 0; in_ram(tab) && k < na && k < 512 && !taken; k++) {
                u32 a = rd32(tab + 4 * k);
                if (!in_ram(a) || a == held || rd32(a + 4) != FORCE_GEM) continue;
                float ax = q12(rd32(a + 0x48)) - x, az = q12(rd32(a + 0x50)) - z;
                if (ax * ax + az * az < 0.8f * 0.8f) taken = 1;
            }
        }
        if (getenv("PH_GEMLOG")) fprintf(stderr, "[gem] pedestal %08x d %.2f ahead %.2f st %u ref %08x taken %d\n", o, d, ahead, rd32(o + 8), rd32(o + 0x64), taken);
        if (taken) continue;
        float score = d * (1.6f - ahead);
        if (score < best) { best = score; *gx = x; *gy = y; *gz = z; found = 1; }
    }
    return found;
}

/* ------------------------------------------------------------- gestures */
typedef struct { s16 x, y; u8 touch; u16 keys; } Step;
#define STEP_STOP_IF_REACTED 0x8000   /* end the script here if the game reacted */
#define STEP_STOP_IF_ROLLING 0x4000   /* end the script once Link is rolling */
static Step g_script[96];
static int g_nscript, g_pos;
static void script_clear(void) { g_nscript = g_pos = 0; }
static void add(float x, float y, int touch, u16 keys) {
    if (g_nscript >= (int)(sizeof g_script / sizeof g_script[0])) return;
    int ix = (int)lroundf(x), iy = (int)lroundf(y);
    ix = ix < 0 ? 0 : ix > 255 ? 255 : ix; iy = iy < 0 ? 0 : iy > 191 ? 191 : iy;
    g_script[g_nscript++] = (Step){(s16)ix, (s16)iy, (u8)touch, keys};
}

/* a stroke must start with the pen down fresh: if the stick was walking (the pen
 * held near Link), lift it first, or the game sees one long stroke from the walking
 * point and reads neither a slash nor a circle */
static u64 g_pen_last;   /* the last frame the pen was down (sent to the game) */
/* n: the lift before a tap on something (6: 4 lost about half the presses after a walk, 5
 * some: issue 5); gestures (slash, spin, roll) keep the shorter 4 they always had: if the game
 * misses that lift the stroke still reads as a stroke, and each frame of lift is a frame later
 * that the sword comes out (6 made a slash while walking 4 frames slower) */
static void pen_up_n(int n, int rest);
static void pen_up_first(void) {
    static int n = -1; if (n < 0) { const char *e = getenv("PH_PENUP"); n = e ? atoi(e) : 6; }
    pen_up_n(n, n + 2);
}
static int g_gest_cont;   /* the stroke went straight on from a young walking touch: end it with a lift the game sees */
static void gesture_end(void) {
    int n = g_gest_cont ? 6 : 2;   /* (2: the walk takes the pen again at once, and the game, reading the pen every
                                    * other frame, may not see the lift; a young touch's lift it sees is a tap) */
    for (int i = 0; i < n; i++) add(0, 0, 0, 0);
}
static int g_pen_x, g_pen_y;   /* where the walk last held the pen */
static int tap_would_act(float tx, float ty, float rad);
static void pen_up_gesture(int roll) {   /* (the gaps of before issue 5: 6 after a walk, 4 off Link) */
    static int n = -1, cont = -1;
    g_gest_cont = 0;
    if (n < 0) { const char *e = getenv("PH_PENUPG"); n = e ? atoi(e) : 4; e = getenv("PH_GESTCONT"); cont = e ? atoi(e) : 1; }
    if (cont && g_prev_touch && g_nscript == 0 && g_walk_down > 0) {
        /* a walk's touch that is still young (the stick turning fast: the jump rule below
         * starts new touches; or a short walk): pen_up_n would first rest it on Link until it
         * is old enough, as a young touch lifted is a tap: ~18 frames of nothing (a slash while
         * running in circles came 27 frames after the press, 11 before issue 5's fix). That
         * rest is for a pen ON Link (a tap on him sets down, picks up, talks). Out where the
         * walk holds it, the lift is a tap on the ground there, which did nothing, so a slash
         * or spin lifts at once and draws its own stroke (a stroke carried on from the walk's
         * touch isn't read as one). A roll needs no lift: the game reads its edge scribble in
         * the middle of a touch */
        u32 pc = rd32(0x027E0FB8u);
        int age = in_ram(pc) ? (s16)rd16(pc + 0x60) : 24;
        float dx = g_pen_x - g_lsx, dy = g_pen_y - g_lsy;
        if ((age < 21 || g_walk_down < WALK_MIN_DOWN) && dx * dx + dy * dy > 28 * 28 &&
            (roll || !tap_would_act(g_pen_x, g_pen_y, 36))) {   /* (a pot, sign or person there: the slow way) */
            if (roll) { g_gest_cont = 1; return; }
            for (int i = 0; i < n; i++) add(0, 0, 0, 0);
            return;
        }
    }
    pen_up_n(n, n);
}
/* rest: frames lifted when the pen is still down (resting on Link) */
static void pen_up_n(int n, int rest) {
    if (!g_prev_touch && g_nscript == 0 && g_pen_last && g_frames - g_pen_last < (u64)n + 2) {
        /* the pen came up only a frame or two ago (a walk that just ended): the game reads
         * the pen every other frame, so the gap is made long enough to be seen, or the
         * tap joins the earlier touch as one drag (a throw that never happened) */
        for (u64 i = g_frames - g_pen_last; i < (u64)n + 2; i++) add(0, 0, 0, 0);   /* (measured: a release
                                                                                      * shows in the game's touch timer 3 frames late) */
        return;
    }
    if (g_prev_touch && g_nscript == 0) {
        /* the pen resting on Link after a flick of the stick (see the walk below): lifted
         * now it would be a tap on Link, which sets down what he carries, picks up or
         * talks. It stays on him until the game no longer counts it as a tap. */
        if (g_walk_down > 0) {
            u32 pc = rd32(0x027E0FB8u);
            int age = in_ram(pc) ? (s16)rd16(pc + 0x60) : 24, k = WALK_MIN_DOWN - g_walk_down;
            if (24 - age > k) k = 24 - age;
            if (k > 30) k = 30;
            for (int i = 0; i < k + 1 && k > 0; i++) add(g_lsx, g_lsy, 1, 0);
        }
        /* taps: the same n + 2 as above: after a long touch the game read a lift of 4
         * frames as the same touch on some frames (its pen sample is every other frame),
         * and the tap became a drag off Link: he stepped toward the sign and nothing
         * was read (issue 5) */
        for (int i = 0; i < rest; i++) add(0, 0, 0, 0);
    }
}
static int g_tap_frames = 3;   /* 6 where the message code reads the pen (shops) */
static void tap(float x, float y) { pen_up_first(); for (int i = 0; i < g_tap_frames; i++) add(x, y, 1, 0); add(x, y, 0, 0); add(x, y, 0, 0); }
static void slash(void) {
    /* a quick curved stroke in front of Link (a straight one is a thrust) */
    pen_up_gesture(0);
    float f = facing();
    for (int i = 0; i < 5; i++) {
        float a = f - 0.9f + 1.8f * i / 4.0f;
        add(g_lsx + sinf(a) * 30, g_lsy + cosf(a) * 26, 1, 0);
    }
    gesture_end();
}
static void spin(void) {
    /* The game's circle detector (TouchGesture::Update, 020a92d4) looks at the last 14
     * pen samples (taken every other frame): the angle around Link must add up to more
     * than 300 degrees, and the points must span at least 50 px across and down and
     * 70 px along both diagonals. Two turns at a frame per point give 16 samples
     * (720 degrees); the circle stays out of the 8 px edge band (that
     * is the roll gesture) */
    pen_up_gesture(0);
    float f = facing(), rx = 36, ry = 30;
    for (int i = 0; i <= 31; i++) {   /* two turns: 16 samples, more than the 14 it looks at */
        float a = f + 6.2831853f * i / 16.0f;
        float x = g_lsx + sinf(a) * rx, y = g_lsy + cosf(a) * ry;
        add(fminf(fmaxf(x, 10), 245), fminf(fmaxf(y, 10), 181), 1, 0);
    }
    gesture_end();
}
static int touch_obj_at(float x, float y, int m);
static void roll(float dx, float dy) {
    /* the game rolls Link when the pen, held down, goes back into the same screen
     * edge band (8 px) it just left, within a few frames, moving fast: a scribble at
     * the edge (PlayerControl 020b1270 / 020b78c4). The edge point is where the
     * line from Link in the rolling direction meets the screen border; the roll
     * goes toward it */
    pen_up_gesture(1);
    float m = sqrtf(dx * dx + dy * dy);
    if (m < 0.1f) { float f = facing(); dx = sinf(f); dy = cosf(f); m = 1; }
    dx /= m; dy /= m;
    float t = 1e9f;
    if (dx > 0.01f) t = fminf(t, (252 - g_lsx) / dx);
    if (dx < -0.01f) t = fminf(t, (3 - g_lsx) / dx);
    if (dy > 0.01f) t = fminf(t, (188 - g_lsy) / dy);
    if (dy < -0.01f) t = fminf(t, (3 - g_lsy) / dy);
    if (t > 1e8f || t < 0) t = 0;
    float px = g_lsx + dx * t, py = g_lsy + dy * t;
    float qx = fminf(fmaxf(px - dx * 16, 14), 241), qy = fminf(fmaxf(py - dy * 16, 14), 177);
    /* the edge point on one of the touch screen's buttons (running down and right put it on Items in
     * the bottom right corner: the scribble opened the Items bar and Link didn't roll; Menu the same
     * down and left): slid along its edge toward the middle until the scribble is clear of every
     * sprite there (the roll then leans a little toward the middle) */
    for (int k = 0; k < 40 && (touch_obj_at(px, py, 3) || touch_obj_at(qx, qy, 3)); k++) {
        int horiz = py <= 5 || py >= 186;   /* (on the top or bottom edge: slide along x) */
        if (horiz) px += px > 128 ? -4 : 4; else py += py > 96 ? -4 : 4;
        qx = fminf(fmaxf(px - dx * 16, 14), 241); qy = fminf(fmaxf(py - dy * 16, 14), 177);
    }
    /* the game samples the pen every other frame: each point is held for 3 */
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i < 3; i++) add(px, py, 1, k ? STEP_STOP_IF_ROLLING : 0);
        for (int i = 0; i < 3; i++) add(qx, qy, 1, STEP_STOP_IF_ROLLING);
    }
    for (int i = 0; i < 3; i++) add(px, py, 1, STEP_STOP_IF_ROLLING);
    gesture_end();
}
static int equipped_item(void);
/* where a throw taps: the DS throws as far as the tap is from Link, up to the screen's edge (measured in the
 * Temple of Wind: a tap 2 units ahead lands 1.1 units out, 3 units 1.7, the screen's top edge 2.5, then it
 * rolls on): the first puzzle there needs a bomb thrown over a gap to a row of bomb flowers, which a tap 3
 * units ahead dropped into the gap (reported 2026-12-14). So the tap goes as far the way f points (radians,
 * 0 = +z) as the touch screen reaches, up to 8 units, kept off its edges and the item icon in the top right */
static void throw_point(float f, float *bx, float *by) {
    int ok = 0; *bx = *by = 0;
    for (float d = 2.5f; d <= 8.0f; d += 0.25f) {
        float qx, qy; to_screen(sinf(f) * d, cosf(f) * d, &qx, &qy);
        qy -= 6;
        if (qx < 6 || qx > 250 || qy < 4 || qy > 166 || (qx > 222 && qy < 34)) break;
        *bx = qx; *by = qy; ok = 1;
    }
    if (!ok) { to_screen(sinf(f) * 3.0f, cosf(f) * 3.0f, bx, by); *by -= 6; }
}   /* a bomb held out with the item button (below) */
static void use_item(void) {
    /* hold R (the equipped item is ready while it is held) and tap where it goes */
    float ox = 0, oz = 0, sx, sy; u32 t;
    const u16 key_r = 1u << 8;
    if (equipped_item() == 4) {
        /* bombs: set down at Link's feet (a tap on him). On the DS a tap throws the bomb toward
         * it at once, a tap on Link sets it down; the quick press tapped 2.5 units ahead, so a bomb
         * flew off the moment it was taken out. Now it is placed, "Lift" over it lets Action pick it
         * up (then Throw / Place), and the item button held still aims a throw */
        for (int i = 0; i < 6; i++) add(0, 0, 0, key_r);
        for (int i = 0; i < 4; i++) add(g_lsx, g_lsy, 1, key_r);
        for (int i = 0; i < 4; i++) add(0, 0, 0, key_r);
        add(0, 0, 0, 0);
        return;
    }
    if (find_target(6.0f, &ox, &oz, &t)) to_screen(ox, oz, &sx, &sy);
    else { float f = facing(); to_screen(sinf(f) * 2.5f, cosf(f) * 2.5f, &sx, &sy); }
    for (int i = 0; i < 6; i++) add(0, 0, 0, key_r);
    for (int i = 0; i < 4; i++) add(sx, sy - 6, 1, key_r);
    for (int i = 0; i < 4; i++) add(0, 0, 0, key_r);
    add(0, 0, 0, 0);
}

/* Link moved or changed state since the script started: something took the tap */
static float g_script_px, g_script_pz;
static int g_reacted(void) {
    float px, pz; player_pos(&px, &pz);
    return fabsf(px - g_script_px) + fabsf(pz - g_script_pz) > 0.05f;
}


/* ------------------------------------------------------------- dialogue
 * A tap on the text box shows the rest of the page while it is still appearing and
 * turns the page once it is complete. The message code only looks at the pen on
 * some frames and ignores it for a moment when a page or a new speaker's box
 * starts, so a single press could do nothing. The press is held long enough and
 * repeated until the game shows it took it: the page's "still appearing" flag
 * (MessageManager +0x40 -> +0x122) clears, or, on a complete page, sets again
 * for the next page (or the message ends). */
static struct { int on, frames, typing0, last; } g_talk;
static u32 msg_proc(void) { u32 p = rd32(G_MESSAGE + 0x40); return in_ram(p) ? p : 0; }
/* where the box is tapped: its middle; in Japan a word under the pen shows its reading (furigana over a kanji the game
 * underlines in red) instead of turning the page, and the lines are centred, so there the tap goes to the box's left
 * end between its two lines (daily check 14: Gongoron's thanks stuck on 今度 for 200 presses) */
#define TALK_X RGN(128, 128, 24, 128)
#define TALK_Y RGN(150, 150, 162, 150)
static void talk_tap(int first) {
    pen_up_first();
    for (int i = 0; i < 6; i++) add(TALK_X, TALK_Y, 1, 0);
    add(TALK_X, TALK_Y, 0, 0); add(TALK_X, TALK_Y, 0, 0);
    u32 mp = msg_proc();
    if (first) {
        g_talk.on = mp != 0; g_talk.frames = 0;
        g_talk.typing0 = mp ? rd8(mp + 0x122) : 0;
    }
    g_talk.last = g_talk.frames;
}
static void talk_frame(int talking) {
    if (!g_talk.on) return;
    u32 mp = msg_proc();
    g_talk.frames++;
    if (!talking || !mp || g_talk.frames > 50) { g_talk.on = 0; return; }
    int typing = rd8(mp + 0x122);
    if (typing != g_talk.typing0) { g_talk.on = 0; return; }   /* it took it */
    if (g_nscript == 0 && g_talk.frames - g_talk.last >= 12) talk_tap(0);
}

/* ------------------------------------------------------------- choices */
/* Answers to a question (Yes / No, ...) are speech bubbles on the touch screen, each
 * with the same small arrow sprite at its left end. Found from the sprites: two to
 * four 8x8 sprites with the same tile, one above the other at the same x. */
static int g_nchoice, g_choice_sel, g_cx[4], g_cy[4];
static u64 g_choice_since;   /* when the answers came up: a press in the first 20 frames is ignored (mashing through the
                             * words must never pick an answer; an idea from the Phantom Tracks port) */
#define CHOICE_READY() (g_frames - g_choice_since >= 20)
static void find_choices_in(const u8 *oam) {
    g_nchoice = 0;
    for (int i = 0; i < 128 && !g_nchoice; i++) {
        u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8), a2 = (u16)(oam[i * 8 + 4] | oam[i * 8 + 5] << 8);
        if ((a0 & 0x300) == 0x200 || (a0 >> 14) || (a1 >> 14)) continue;   /* hidden, or not 8x8 */
        int x = a1 & 0x1FF, y = a0 & 0xFF;
        if (x >= 256 || y >= 150) continue;
        int xs[4], ys[4], n = 0;
        for (int j = 0; j < 128 && n < 4; j++) {
            u16 b0 = (u16)(oam[j * 8] | oam[j * 8 + 1] << 8), b1 = (u16)(oam[j * 8 + 2] | oam[j * 8 + 3] << 8), b2 = (u16)(oam[j * 8 + 4] | oam[j * 8 + 5] << 8);
            if ((b0 & 0x300) == 0x200 || (b0 >> 14) || (b1 >> 14) || b2 != a2 || (b1 & 0x1FF) != x) continue;
            int yy = b0 & 0xFF;
            if (yy >= 150) continue;
            xs[n] = x; ys[n] = yy; n++;
        }
        if (n < 2) continue;
        /* evenly spaced rows, 16-40 px apart */
        for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (ys[b] < ys[a]) { int t = ys[a]; ys[a] = ys[b]; ys[b] = t; }
        int ok = 1;
        for (int k = 1; k < n; k++) { int d = ys[k] - ys[k - 1]; if (d < 16 || d > 40) ok = 0; }
        if (!ok) continue;
        for (int k = 0; k < n; k++) { g_cx[k] = xs[k] + 50; g_cy[k] = ys[k] + 4; }
        g_nchoice = n;
    }
    if (g_choice_sel >= g_nchoice) g_choice_sel = g_nchoice ? g_nchoice - 1 : 0;
}
static void find_choices(void) { find_choices_in(g_oam); }   /* engine A: the touch screen in the field */
int assist_st_answers_up(void);
int assist_answers_up(void) { return g_game_ph ? g_nchoice : assist_st_answers_up(); }
int assist_choice(int *x, int *y) { if (!g_game_ph) return 0;   /* (Spirit Tracks: answers are focus targets, assist_st.c) */
    if (!g_nchoice) return 0;
    *x = g_cx[g_choice_sel]; *y = g_cy[g_choice_sel];
    return 1;
}

static const char *g_hint;
const char *assist_st_action_hint(void);
const char *assist_action_hint(void) { return g_game_ph ? g_hint : assist_st_action_hint(); }

/* ------------------------------------------------------------- menu focus
 * Outside free walking (menus, the menu and item bars, maps, file select) the
 * things you can touch are sprites: buttons, items, icons. They are found from the
 * touch screen's sprites (touching sprites of one palette form one thing; panels,
 * containers and tiny pieces such as digits are left out or folded in), the D-pad /
 * stick moves a focus between them by direction, the action button taps the focused
 * one and B taps the screen's back button. */
#define MAX_TG 96
static Target g_tg[MAX_TG];
typedef struct { u32 actor; int id, price, tg; float sx, sy; } ShopWare;
static ShopWare g_wares[16]; static int g_nwares;   /* (shops, below) */
static u32 g_pick_actor;   /* the ware last picked (it is lifted to the camera: the ledger marks it) */
static u64 g_pick_frame;   /* when it was picked (0: no pick on its way): the board enlarges it at once, not when Buy / Quit come */
static u32 g_focus_ware;   /* shops: the ware the focus is on (kept by the ware, not by its place: the wares' places on the
                            * screen shift as the counter view moves, and a ring kept by overlap could jump to a neighbour) */
static int g_shop_lifted;   /* a ware is off its place */
static int g_shop, g_shop_picked, g_nwares; extern int g_shop_ledger; static int ledger_step(int from, int d);   /* (shops, below) */
static int g_shop_pref = -1;   /* shops: the target to start the focus on (the first ware) */
static int g_sign_pref = -1;   /* the postman's signature panel: start the focus on OK (sign_panel) */
static int g_sign_draw;        /* its pad is being drawn on with the pen (sign_buttons) */
static int g_ntg, g_focus = -1, g_nav, g_bar;
static int g_bar_bx = -1, g_bar_by;   /* the open bar's close arrow (DS), -1 none */
extern int g_screen_wide_ext;
static int g_ring = 1;   /* the focus is shown (hidden after a mouse / pointer touch) */
static Target g_focus_rect;
int gpu_a_on_top(void);
int gpu2d_obj_wide_dx(int e, int i);
int gpu2d_obj_tight(int e, int i, int *x0, int *y0, int *x1, int *y1);
static const int k_ow[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
static const int k_oh[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};

static int uf(int *p, int i) { while (p[i] != i) i = p[i] = p[p[i]]; return i; }

/* Buttons drawn as background tiles (Adventure / Battle, Copy / Erase ...): on each
 * background above the lowest one (the backdrop), the solid regions of a button's size,
 * found on a 4x4-pixel grid. Needs the compositor's per-layer renders (single screen). */
const u32 *single_bg_layer(int bg);
static void bg_targets(int e) {
    u32 dc; memcpy(&dc, &g_io9[e ? 0x400 : 0], 4);
    int lowest = -1, lp = -1;
    for (int bg = 0; bg < 4; bg++) {
        if (!(dc & (0x100u << bg)) || (e == 0 && bg == 0 && (dc & 8))) continue;
        u16 cnt; memcpy(&cnt, &g_io9[(e ? 0x400 : 0) + 8 + bg * 2], 2);
        if ((int)(cnt & 3) >= lp) { lp = cnt & 3; lowest = bg; }
    }
    static u8 cell[48][64]; static int lab[48 * 64], stack[48 * 64];
    for (int bg = 0; bg < 4; bg++) {
        if (bg == lowest) continue;
        const u32 *img = single_bg_layer(bg);
        if (!img) continue;
        int filled = 0;
        for (int cy = 0; cy < 48; cy++) for (int cx = 0; cx < 64; cx++) {
            int n = 0;
            for (int y = 0; y < 4; y += 2) for (int x = 0; x < 4; x += 2) n += (img[(cy * 4 + y + 1) * 256 + cx * 4 + x + 1] >> 24) != 0;
            cell[cy][cx] = n >= 3; filled += cell[cy][cx];
        }
        { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_TARGETLOG") != NULL;
          if (dbg && g_frames % 60 == 0) fprintf(stderr, "[bgt] f%llu e%d bg %d filled %d (lowest %d)\n", (unsigned long long)g_frames, e, bg, filled, lowest); }
        if (filled > 64 * 48 * 6 / 10) continue;   /* a panel, not buttons */
        memset(lab, 0, sizeof lab);
        int nl = 0;
        for (int i = 0; i < 48 * 64; i++) {
            if (!cell[i / 64][i % 64] || lab[i]) continue;
            int sp = 0, x0 = 64, y0 = 48, x1 = -1, y1 = -1, cnt = 0;
            lab[i] = ++nl; stack[sp++] = i;
            while (sp) {
                int j = stack[--sp], x = j % 64, y = j / 64; cnt++;
                if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
                static const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                for (int k = 0; k < 4; k++) {
                    int X = x + d[k][0], Y = y + d[k][1];
                    if (X < 0 || X >= 64 || Y < 0 || Y >= 48 || !cell[Y][X] || lab[Y * 64 + X]) continue;
                    lab[Y * 64 + X] = nl; stack[sp++] = Y * 64 + X;
                }
            }
            int w = (x1 - x0 + 1) * 4, h = (y1 - y0 + 1) * 4;
            { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_TARGETLOG") != NULL;
              if (dbg && g_frames % 60 == 0 && w >= 40) fprintf(stderr, "[bgc] bg %d %d,%d %dx%d cnt %d\n", bg, x0 * 4, y0 * 4, w, h, cnt); }
            if (w < 16 || h < 12 || w * h > 256 * 192 / 4 || (w > 220 && !(w <= 250 && h <= 72)) || cnt * 16 < w * h / 2) continue;
            Target t = {(s16)(x0 * 4), (s16)(y0 * 4), (s16)((x1 + 1) * 4), (s16)((y1 + 1) * 4), 0};
            /* not if a sprite target already covers it */
            int dup = 0;
            for (int m = 0; m < g_ntg; m++) {
                int ix = (t.x1 < g_tg[m].x1 ? t.x1 : g_tg[m].x1) - (t.x0 > g_tg[m].x0 ? t.x0 : g_tg[m].x0);
                int iy = (t.y1 < g_tg[m].y1 ? t.y1 : g_tg[m].y1) - (t.y0 > g_tg[m].y0 ? t.y0 : g_tg[m].y0);
                if (ix > 0 && iy > 0 && ix * iy * 2 > (g_tg[m].x1 - g_tg[m].x0) * (g_tg[m].y1 - g_tg[m].y0)) {
                    /* (on the file screen a slot holds sprite pieces much smaller than
                     * itself: it is the button, not a copy of one of them) */
                    if (rd32(G_GAME) == 3 && w >= 150 && h <= 70 && ix * iy * 3 < (t.x1 - t.x0) * (t.y1 - t.y0)) continue;
                    dup = 1;
                }
            }
            if (dup || g_ntg >= MAX_TG) continue;
            /* a wide panel button (a file on the file screen) holding one or two labels
             * (the name, the number): the panel is the button, not its labels */
            if (w >= 150) {
                int in_[MAX_TG], ni = 0;
                for (int m = 0; m < g_ntg; m++)
                    if (g_tg[m].x0 >= t.x0 - 2 && g_tg[m].x1 <= t.x1 + 2 && g_tg[m].y0 >= t.y0 - 2 && g_tg[m].y1 <= t.y1 + 2) in_[ni++] = m;
                /* (a file on the file screen holds more: its hearts, gems, sword; all of
                 * it is the one button, the save slot) */
                int fileslot = rd32(G_GAME) == 3 && h <= 70;
                if (ni <= 2 || fileslot)
                    for (int q = ni - 1; q >= 0; q--) { memmove(&g_tg[in_[q]], &g_tg[in_[q] + 1], (size_t)(g_ntg - in_[q] - 1) * sizeof *g_tg); g_ntg--; }
            }
            g_tg[g_ntg++] = t;
        }
    }
}
static void find_targets(void) {
    if (paused()) {
        /* the pause screen: its two buttons share their palette with the stripes that
         * dim the field (sprites over the whole screen), so they never stand out as
         * targets of their own; the screen is fixed, so they are given here (DS rects
         * measured on the screen) */
        g_bar = 0; g_bar_bx = -1;
        find_choices();   /* "Save your progress?" and the like: answered as in dialogue (assist_nav) */
        if (g_nchoice) { g_ntg = 0; return; }
        g_ntg = pause_sprite_buttons(g_tg, 4);
        if (g_ntg > 0) return;   /* sprite buttons (the Salvage Arm's: Continue) */
        g_tg[0] = (Target){54, 47, 202, 87, (s16)g_screen_wide_ext};    /* Continue (backgrounds: centred in the wide picture) */
        g_tg[1] = (Target){54, 108, 202, 146, (s16)g_screen_wide_ext};  /* Save and Quit */
        g_ntg = 2;
        return;
    }
    int e = gpu_a_on_top() ? 1 : 0;   /* the touch screen's engine */
    const u8 *oam = &g_oam[e ? 0x400 : 0];
    s16 r[128][4]; int pal[128], idx[128], n = 0;
    for (int i = 0; i < 128; i++) {
        u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8), a2 = (u16)(oam[i * 8 + 4] | oam[i * 8 + 5] << 8);
        int aff = a0 & 0x100;
        if (!aff && (a0 & 0x200)) continue;
        int sh = a0 >> 14, sz = a1 >> 14;
        if (sh == 3 || ((a0 >> 10) & 3) == 2) continue;   /* bad shape, window sprite */
        int w = k_ow[sh][sz], h = k_oh[sh][sz];
        if (aff && (a0 & 0x200)) { w *= 2; h *= 2; }
        int x = a1 & 0x1FF; if (x >= 256) x -= 512;
        int y = a0 & 0xFF; if (y >= 192) y -= 256;
        int tx0, ty0, tx1, ty1;   /* only the pixels it really draws */
        if (!gpu2d_obj_tight(e, i, &tx0, &ty0, &tx1, &ty1)) continue;
        x += tx0; y += ty0; w = tx1 - tx0; h = ty1 - ty0;
        if (x + w <= 0 || x >= 256 || y + h <= 0 || y >= 192) continue;
        r[n][0] = (s16)x; r[n][1] = (s16)y; r[n][2] = (s16)(x + w); r[n][3] = (s16)(y + h);
        pal[n] = a2 >> 12; idx[n] = i; n++;
    }
    int par[128];
    for (int i = 0; i < n; i++) par[i] = i;
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++)
        if (pal[i] == pal[j] && r[i][0] <= r[j][2] + 1 && r[j][0] <= r[i][2] + 1 && r[i][1] <= r[j][3] + 1 && r[j][1] <= r[i][3] + 1)
            par[uf(par, j)] = uf(par, i);
    Target c[128]; int nc = 0, root_of[128];
    for (int i = 0; i < n; i++) root_of[i] = -1;
    for (int i = 0; i < n; i++) {
        int rt = uf(par, i), k = root_of[rt];
        if (k < 0) { k = root_of[rt] = nc++; c[k] = (Target){r[i][0], r[i][1], r[i][2], r[i][3], (s16)gpu2d_obj_wide_dx(e, idx[i])}; }
        else {
            if (r[i][0] < c[k].x0) c[k].x0 = r[i][0];
            if (r[i][1] < c[k].y0) c[k].y0 = r[i][1];
            if (r[i][2] > c[k].x1) c[k].x1 = r[i][2];
            if (r[i][3] > c[k].y1) c[k].y1 = r[i][3];
        }
    }
    /* clip to the screen; drop panels (big) and containers (holding two or more others) */
    int keep[128];
    g_bar = 0;
    int bar_bg = -1;
    for (int k = 0; k < nc; k++)
        if (c[k].x1 - c[k].x0 >= 150 && c[k].y1 >= 176 && c[k].y1 - c[k].y0 <= 40) { g_bar = 1; bar_bg = k; }   /* menu / item bar open */
    if (bar_bg < 0) {
        /* the Menu bar at sea before Link has the Salvage Arm and fishing rod (a player's report, 2026-12-16: no ring,
         * and the stick steered the ship): its green half (Save, Collection) is a 143 px panel, its blue half (the Slate
         * and empty slots) another, so no piece was 150 wide and only three buttons stood along the bottom. A bottom
         * panel 100+ wide from the left edge with Save at its start (x 16..32, 30..50 wide) is the bar too. (The sailing
         * screen's Menu button is 55 wide.) */
        int save = 0;
        for (int k = 0; k < nc; k++)
            if (c[k].x0 >= 16 && c[k].x0 <= 32 && c[k].y0 >= 160 && c[k].x1 - c[k].x0 >= 30 && c[k].x1 - c[k].x0 <= 50) save = 1;
        for (int k = 0; k < nc && save; k++)
            if (c[k].x0 <= 8 && c[k].x1 - c[k].x0 >= 100 && c[k].y1 >= 176 && c[k].y1 - c[k].y0 <= 40 &&
                (bar_bg < 0 || c[k].x1 - c[k].x0 > c[bar_bg].x1 - c[bar_bg].x0)) { g_bar = 1; bar_bg = k; }
    }
    /* its close arrow is drawn with the bar's backdrop, so it is no target of its own:
     * the Menu bar's is at the left end, the Items bar's (the backdrop starts right
     * of the bottles) at the right end */
    Target arrow = {0, 0, 0, 0, 0};
    g_bar_bx = -1;
    if (bar_bg >= 0 && !adventure()) bar_bg = -1;   /* (the Menu / Items bars are in play only: not the file screen's boxes) */
    if (bar_bg >= 0) {
        int left = c[bar_bg].x0 <= 8;
        g_bar_bx = left ? 6 : 249; g_bar_by = 178;
        arrow = left ? (Target){0, 166, 14, 190, 0} : (Target){242, 166, 256, 190, (s16)(2 * g_screen_wide_ext)};   /* (moved to the wide picture's edge) */
    }

    for (int k = 0; k < nc; k++) {
        Target *t = &c[k];
        if (t->x0 < 0) t->x0 = 0; if (t->y0 < 0) t->y0 = 0; if (t->x1 > 256) t->x1 = 256; if (t->y1 > 192) t->y1 = 192;
        int area = (t->x1 - t->x0) * (t->y1 - t->y0);
        keep[k] = area < 256 * 192 / 4 && t->x1 - t->x0 < 200;
        /* (with the bar open, its panels are no buttons: the blue half held the Slate and took it in as part of it) */
        if (bar_bg >= 0 && t->x1 - t->x0 >= 100 && t->y1 >= 176 && t->y1 - t->y0 <= 40) keep[k] = 0;
    }
    /* ... but a button drawn in the panel's own palette is one of its pieces: the sea's Fish (a 32 x 32 piece and the
     * 8 px strip beside it, in the blue half's palette). Its pieces as tall as a button (the panel's body is in
     * 16 px rows, the empty slots' swirls 16 px) are a target of their own. */
    if (bar_bg >= 0 && g_bar_bx == 6)
        for (int k = 0, nk = nc; k < nk && nc < 128; k++) {
            if (keep[k] || c[k].x0 <= 8 || c[k].x1 - c[k].x0 < 100 || c[k].y1 < 176 || c[k].y1 - c[k].y0 > 40) continue;   /* (the blue half) */
            for (int i = 0; i < n && nc < 128; i++) {
                if (root_of[uf(par, i)] != k || r[i][2] - r[i][0] < 24 || r[i][2] - r[i][0] > 40 || r[i][3] - r[i][1] < 20) continue;
                Target b = {r[i][0], r[i][1], r[i][2], r[i][3], c[k].dx};
                for (int j = 0; j < n; j++)   /* (the strip beside it) */
                    if (j != i && root_of[uf(par, j)] == k && r[j][3] - r[j][1] >= 20 && r[j][2] - r[j][0] <= 12 && r[j][0] <= b.x1 + 1 && r[j][2] >= b.x0 - 1 &&
                        r[j][1] <= b.y1 && r[j][3] >= b.y0) {
                        if (r[j][0] < b.x0) b.x0 = r[j][0]; if (r[j][2] > b.x1) b.x1 = r[j][2];
                        if (r[j][1] < b.y0) b.y0 = r[j][1]; if (r[j][3] > b.y1) b.y1 = r[j][3];
                    }
                int dup = 0;
                for (int m = nk; m < nc; m++) if (c[m].x0 == b.x0 && c[m].x1 == b.x1 && c[m].y0 == b.y0) dup = 1;
                if (!dup) { c[nc] = b; keep[nc++] = 1; }
            }
        }
    for (int k = 0; k < nc; k++) {
        if (!keep[k]) continue;
        int inside = 0;
        for (int m = 0; m < nc; m++)
            if (m != k && keep[m] && c[m].x0 >= c[k].x0 && c[m].x1 <= c[k].x1 && c[m].y0 >= c[k].y0 && c[m].y1 <= c[k].y1 &&
                (c[m].x1 - c[m].x0) * (c[m].y1 - c[m].y0) * 8 >= (c[k].x1 - c[k].x0) * (c[k].y1 - c[k].y0)) inside++;   /* not a label */
        if (inside >= 2) keep[k] = 0;
    }
    { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_TARGETLOG") != NULL;
      if (dbg && g_frames % 60 == 0) { fprintf(stderr, "[targets] f%llu", (unsigned long long)g_frames);
        for (int k = 0; k < nc; k++) fprintf(stderr, " %s[%d,%d-%d,%d]", keep[k] ? "" : "x", c[k].x0, c[k].y0, c[k].x1, c[k].y1);
        fprintf(stderr, "\n"); } }
    /* tiny pieces (digits, "x") join the nearest kept neighbour */
    for (int k = 0; k < nc; k++) {
        int kw = c[k].x1 - c[k].x0, kh = c[k].y1 - c[k].y0;
        if (!keep[k] || (kw * kh > 100 && !(kh <= 10 && kw * kh <= 320))) continue;   /* tiny, or a label line */
        int best = -1, bd = 7;
        for (int m = 0; m < nc; m++) {
            if (m == k || !keep[m] || (c[m].x1 - c[m].x0) * (c[m].y1 - c[m].y0) <= 100 || c[m].y1 - c[m].y0 <= 10) continue;
            int gx = c[k].x0 > c[m].x1 ? c[k].x0 - c[m].x1 : c[m].x0 > c[k].x1 ? c[m].x0 - c[k].x1 : 0;
            int gy = c[k].y0 > c[m].y1 ? c[k].y0 - c[m].y1 : c[m].y0 > c[k].y1 ? c[m].y0 - c[k].y1 : 0;
            if (gx + gy < bd) { bd = gx + gy; best = m; }
        }
        keep[k] = 0;
        if (best >= 0) {
            Target *t = &c[best];
            if (c[k].x0 < t->x0) t->x0 = c[k].x0; if (c[k].y0 < t->y0) t->y0 = c[k].y0;
            if (c[k].x1 > t->x1) t->x1 = c[k].x1; if (c[k].y1 > t->y1) t->y1 = c[k].y1;
        }
    }
    /* a piece overlapping a bigger one (a count over an item, a selection frame
     * around it) is part of it */
    for (int k = 0; k < nc; k++) {
        if (!keep[k]) continue;
        int ak = (c[k].x1 - c[k].x0) * (c[k].y1 - c[k].y0);
        for (int m = 0; m < nc; m++) {
            if (m == k || !keep[m]) continue;
            int am = (c[m].x1 - c[m].x0) * (c[m].y1 - c[m].y0);
            if (am < ak || (am == ak && m > k)) continue;
            int ix = (c[k].x1 < c[m].x1 ? c[k].x1 : c[m].x1) - (c[k].x0 > c[m].x0 ? c[k].x0 : c[m].x0);
            int iy = (c[k].y1 < c[m].y1 ? c[k].y1 : c[m].y1) - (c[k].y0 > c[m].y0 ? c[k].y0 : c[m].y0);
            if (ix > 0 && iy > 0 && ix * iy * 4 >= ak) {
                Target *t = &c[m];
                if (c[k].x0 < t->x0) t->x0 = c[k].x0; if (c[k].y0 < t->y0) t->y0 = c[k].y0;
                if (c[k].x1 > t->x1) t->x1 = c[k].x1; if (c[k].y1 > t->y1) t->y1 = c[k].y1;
                keep[k] = 0; break;
            }
        }
    }
    g_ntg = 0;
    for (int k = 0; k < nc && g_ntg < MAX_TG; k++)
        if (keep[k] && !(bar_bg >= 0 && c[k].y1 < 150) &&
            !(bar_bg >= 0 && g_bar_bx == 6 && c[k].y0 >= 160 && c[k].x1 - c[k].x0 <= 18 && c[k].y1 - c[k].y0 <= 18))   /* (nor the Menu bar's empty
                                                                       * slots' swirls: the Items bar's item icons are that size) */
            g_tg[g_ntg++] = c[k];   /* with a bar open, only the bar (not the rupee counter) */
    /* (the sea's Menu bar draws Collection and Sea Chart in one palette, touching: one 75 px target whose middle is the
     * seam between them. A bar button is about 40 wide, so a 64..100 wide one is two, split in the middle.) */
    if (bar_bg >= 0 && g_bar_bx == 6)   /* (the Menu bar: its close arrow is at the left end) */
        for (int k = 0, n0 = g_ntg; k < n0 && g_ntg < MAX_TG; k++) {
            Target *t = &g_tg[k]; int w = t->x1 - t->x0;
            if (t->y0 < 155 || w < 64 || w > 100) continue;
            Target b = *t; b.x0 = t->x1 = (s16)(t->x0 + w / 2);
            g_tg[g_ntg++] = b;
        }
    if (g_bar_bx >= 0 && g_ntg < MAX_TG) {
        int have = 0;
        for (int k = 0; k < g_ntg; k++) if (g_bar_bx >= g_tg[k].x0 && g_bar_bx < g_tg[k].x1 && g_bar_by >= g_tg[k].y0 && g_bar_by < g_tg[k].y1) have = 1;
        if (!have) g_tg[g_ntg++] = arrow;
    }
    {   /* the menu bar at sea is drawn in pieces: four or more buttons along the bottom
         * (the sailing screen has three there: Menu, the throttle, Route) */
        int along = 0;
        for (int k = 0; k < g_ntg; k++) if (g_tg[k].y0 >= 155 && g_tg[k].y1 >= 185 && g_tg[k].x1 - g_tg[k].x0 >= 20 && g_tg[k].x1 - g_tg[k].x0 < 150) along++;
        if (along >= 4) g_bar = 1;
    }
    if (g_nav) bg_targets(e);
}
static float tcx(const Target *t) { return (t->x0 + t->x1) * 0.5f; }
static float tcy(const Target *t) { return (t->y0 + t->y1) * 0.5f; }
static int nearest_to(float x, float y) {
    int b = -1; float bd = 1e9f;
    for (int i = 0; i < g_ntg; i++) { float d = fabsf(tcx(&g_tg[i]) - x) + fabsf(tcy(&g_tg[i]) - y); if (d < bd) { bd = d; b = i; } }
    return b;
}
static int g_name_on;
static void name_backspace(void);
static int step_focus(int from, int dx, int dy) {
    const Target *f = &g_tg[from];
    float fx = tcx(f), fy = tcy(f);
    int b = -1; float bs = 1e9f;
    for (int i = 0; i < g_ntg; i++) {
        if (i == from) continue;
        float ox = tcx(&g_tg[i]) - fx, oy = tcy(&g_tg[i]) - fy;
        float along = ox * dx + oy * dy, across = fabsf(ox * dy - oy * dx);
        if (along < 2) continue;
        /* a button lined up with this one (their spans across the move overlap) wins by
         * how near it is; others only by along + 2.5 x across (on the name keyboard,
         * up from ";" went to "s", two rows up and straight above, past "z" / "x") */
        const Target *t = &g_tg[i];
        int lined = dx ? (t->y0 < f->y1 && f->y0 < t->y1) : (t->x0 < f->x1 && f->x0 < t->x1);
        float score = lined ? along : 1e4f + along + across * 2.5f;
        if (!lined && fabsf(across) < 1e-3f) score = along;
        if (score < bs) { bs = score; b = i; }
    }
    return b < 0 ? from : b;
}
int assist_st_nav_active(void);
int assist_st_focus(int *, int *, int *, int *, int *);
int assist_nav_active(void) { return g_game_ph ? g_nav : assist_st_nav_active(); }
int assist_focus(int *x0, int *y0, int *x1, int *y1, int *dx) { if (!g_game_ph) return assist_st_focus(x0, y0, x1, y1, dx);
    if (!g_nav || g_focus < 0 || !g_ring) return 0;
    *x0 = g_focus_rect.x0; *y0 = g_focus_rect.y0; *x1 = g_focus_rect.x1; *y1 = g_focus_rect.y1; *dx = g_focus_rect.dx;
    return 1;
}
/* ------------------------------------------------------------- the shipyard
 * Customize (touch-screen mode 21): the eight kinds of part, then the parts of one
 * kind: a list of three lines with a scroll bar, Attach and Explanation. The lines
 * are part of the panel's picture (no targets of their own): they become targets
 * here, read off the touch picture (lavender, the chosen one pale yellow); the
 * scroll bar gives way to its two arrows, and the stick reaches those past the
 * first and the last line, so the list scrolls under a steady focus. */
static const Target k_yard_row[3] = {{57, 77, 208, 98, 0}, {57, 103, 208, 124, 0}, {57, 129, 208, 150, 0}};
static int g_yard_list, g_yard_up = -1, g_yard_down = -1, g_yard_back = -1, g_yard_attach = -1, g_yard_row_tg[3] = {-1, -1, -1}, g_yard_row_st[3];
u32 single_touch_rgb(int x, int y);   /* (single.c: the touch screen as last composed; 0 when there is none) */
static int near_rect(const Target *t, int x0, int y0, int x1, int y1) {
    return abs(t->x0 - x0) <= 3 && abs(t->y0 - y0) <= 3 && abs(t->x1 - x1) <= 3 && abs(t->y1 - y1) <= 3;
}
/* a list line: 0 none, 1 there, 2 the chosen one */
static int yard_row_state(int r) {
    if (!g_single) return 1;   /* (no picture to read: every line is offered) */
    int lav = 0, yel = 0;
    static const int xs[5] = {62, 100, 140, 180, 204};
    for (int k = 0; k < 5; k++) {
        u32 c = single_touch_rgb(xs[k], k_yard_row[r].y0 + 2);
        int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
        if (abs(cr - 198) < 20 && abs(cg - 181) < 20 && abs(cb - 222) < 20) lav++;
        if (cr > 225 && cg > 225 && cb > 160 && cb < 215) yel++;
    }
    return yel >= 4 ? 2 : lav >= 4 ? 1 : 0;
}
static void shipyard_targets(void) {
    g_yard_list = 0; g_yard_up = g_yard_down = g_yard_back = g_yard_attach = -1;
    for (int r = 0; r < 3; r++) g_yard_row_tg[r] = -1;
    if (game_ui_mode() != 21 || gs_course_is("sea")) return;   /* (at sea mode 21 is the Collection) */
    int bar = -1, att = -1, back = -1;
    for (int i = 0; i < g_ntg; i++) {
        const Target *t = &g_tg[i];   /* (their outlines vary a little as the panel animates) */
        if (t->x0 >= 218 && t->x0 <= 226 && t->y0 >= 42 && t->y0 <= 52 && t->y1 >= 140) bar = i;
        if (t->x0 >= 30 && t->x0 <= 42 && t->y0 >= 150 && t->y0 <= 168 && t->y1 >= 186) att = i;
        if (t->x0 <= 8 && t->y0 >= 134 && t->y0 <= 146 && t->y1 >= 158 && t->y1 <= 172) back = i;
    }
    if (att < 0 || back < 0) return;
    s16 dx = g_tg[att].dx;
    g_tg[att] = (Target){37, 162, 117, 192, dx};
    /* (a sliver at the bottom-right corner is no button) */
    for (int i = g_ntg - 1; i >= 0; i--)
        if (g_tg[i].x0 >= 238 && g_tg[i].y0 >= 160) {
            memmove(&g_tg[i], &g_tg[i + 1], sizeof(Target) * (size_t)(g_ntg - 1 - i)); g_ntg--;
            if (bar > i) bar--; if (att > i) att--; if (back > i) back--;
        }
    g_yard_list = 1; g_yard_attach = att; g_yard_back = back;
    if (bar >= 0) {
        g_tg[bar] = (Target){222, 47, 243, 63, dx}; g_yard_up = bar;
        if (g_ntg < MAX_TG) { g_tg[g_ntg] = (Target){222, 138, 243, 154, dx}; g_yard_down = g_ntg++; }
    }
    for (int r = 0; r < 3 && g_ntg < MAX_TG; r++) {
        g_yard_row_st[r] = yard_row_state(r);
        if (!g_yard_row_st[r]) continue;
        Target t = k_yard_row[r]; t.dx = dx;
        g_tg[g_ntg] = t; g_yard_row_tg[r] = g_ntg++;
    }
}
int assist_yard_list(void) { return g_yard_list; }
static int yard_row_of(int tg) { for (int r = 0; r < 3; r++) if (g_yard_row_tg[r] == tg && tg >= 0) return r; return -1; }

/* ------------------------------------------------------------- the shipyard board
 * Customize as one board (single.c shipboard.inc; the playtest chose mockup C, 2026-12-20): the ship in the middle,
 * the eight kinds of part round it with the part each has on, and the chosen kind's parts in a drawer under it. The
 * game's own screen stays underneath and the port works it with taps, so trying on and attaching are the game's.
 * What the game's screen is doing is read from its object (in ov002's heap, found by its block: NNS expanded heap,
 * "UD" + size 0x1EC; USA): +0x20C the screen's step (ov009 Thumb functions: 02116fc8 the kinds, 021173fc a kind's
 * list, others between), +0x214 the kind open (its place on the DS panel: prow, anchor, hull, cannon / handrail,
 * bridge, chimney, wheel; -1 none), +0x218 the part tried on, +0x21C.. the parts on the list's three lines (ShipType;
 * -1 none). Found by diffing RAM while scrolling and choosing (scratchpad yd/ramdiff.py). The DS panel: kind icons
 * 34 x 34 at x 44 / 92 / 140 / 188, y 64 / 108; the list's lines at y 77 / 103 / 129 (x 57..208); its arrows (232, 55)
 * and (232, 146); the blue back (17, 153), the red back (14, 178), Attach (77, 177). Attaching puts the part on at
 * once and the game goes back to the kinds by itself (~50 frames); the blue back puts a part tried on back. */
#define SB_KINDS_FN RGN(0x02116FC9u, 0x02117049u, 0x021165C9u, 0x02118041u)
#define SB_LIST_FN  RGN(0x021173FDu, 0x0211747Du, 0x021169FDu, 0x02118475u)
int g_yard_board;
static const u8 k_sb_panel[8] = {1, 0, 2, 3, 4, 7, 6, 5};   /* ShipPart -> its place on the DS panel */
static struct { u32 obj; int on, kind, cur, goal, attach, leave, revert, open, click, page, gkind; u64 tap_at, page_at; } g_sb;
static int sb_obj_ok(u32 o) {
    if (!in_ram(o - 0x10) || !in_ram(o + 0x230)) return 0;
    if ((rd32(o - 0x10) & 0xFFFF) != 0x5544 || rd32(o - 0xC) != 0x1EC) return 0;
    s32 k = (s32)rd32(o + 0x214), c = (s32)rd32(o + 0x218);
    return k >= -1 && k < 8 && c >= 0 && c < 9;
}
static u32 sb_obj(void) {
    if (g_sb.obj && sb_obj_ok(g_sb.obj)) return g_sb.obj;
    g_sb.obj = 0;
    for (u32 a = RGN(0x020F7100u, 0x020F7160u, 0x020F66E0u, 0x020F80E0u); a < RGN(0x02100120u, 0x02100180u, 0x020FF700u, 0x02101100u); a += 4)   /* (ov002's .bss, which holds the screen's heap) */
        if ((rd32(a) & 0xFFFF) == 0x5544 && rd32(a + 4) == 0x1EC && sb_obj_ok(a + 0x10)) { g_sb.obj = a + 0x10; break; }
    return g_sb.obj;
}
static int sb_count(int k, int t) { u32 im = rd32(0x027E0FB4); return in_ram(im) ? (s8)rd8(im + 0x48 + k * 9 + t) : 0; }
static int sb_equipped(int k) { u32 im = rd32(0x027E0FB4); int t = in_ram(im) ? (int)rd32(im + 0x28 + k * 4) : 0; return t < 0 || t > 8 ? 0 : t; }
static int sb_where(void) {
    if (!g_game_ph || game_ui_mode() != 21 || gs_course_is("sea")) return 0;
    return sb_obj() != 0;
}
/* the game's words: a part's name (system.bmg), its description and a kind's name (collect.bmg), in the game's
 * language; plain text, the message's codes left out */
static int sb_bmg(const char *file, int msg, char *out, int max) {
    extern int language_ds(void); int l = language_ds(); const char *language_folder(void);
    char path[64]; snprintf(path, sizeof path, "%s/Message/%s.bmg", language_folder(), file);
    const u8 *romfs_file(const char *path, u32 *size);
    u32 n = 0; const u8 *d = romfs_file(path, &n);
    if (!d && l != 1) { snprintf(path, sizeof path, "English/Message/%s.bmg", file); d = romfs_file(path, &n); }
    out[0] = 0;
    if (!d || n < 0x30 || memcmp(d, "MESGbmg1", 8)) return -1;
#define L16(o) ((o) + 2 <= n ? (u32)(d[o] | d[(o) + 1] << 8) : 0u)
#define L32(o) (L16(o) | L16((o) + 2) << 16)
    u32 so = 0x20, inf = 0, dat = 0;
    for (int i = 0; i < 8 && so + 8 <= n; i++) {
        u32 mg = L32(so), sz = L32(so + 4);
        if (mg == 0x31464E49u) inf = so;
        if (mg == 0x31544144u) dat = so + 8;
        if (sz < 8) break;
        so += sz;
    }
    if (!inf || !dat) return -1;
    u32 cnt = L16(inf + 8), esz = L16(inf + 10);
    if (msg < 0 || (u32)msg >= cnt || esz < 4) return -1;
    u32 p = dat + (L32(inf + 0x10 + (u32)msg * esz) & ~1u);
    int k = 0;
    for (int guard = 0; guard < 600 && p + 2 <= n && k < max - 4; guard++) {
        u32 ch = L16(p); p += 2;
        if (!ch) break;
        if (ch == 0x1A) { u32 sz = p < n ? d[p] : 0; p += sz > 2 ? sz - 2 : 0; continue; }   /* (a code: colours, waits) */
        if (ch < 0x80) out[k++] = (char)ch;
        else if (ch < 0x800) { out[k++] = (char)(0xC0 | ch >> 6); out[k++] = (char)(0x80 | (ch & 63)); }
        else { out[k++] = (char)(0xE0 | ch >> 12); out[k++] = (char)(0x80 | ((ch >> 6) & 63)); out[k++] = (char)(0x80 | (ch & 63)); }
    }
    out[k] = 0;
#undef L16
#undef L32
    return k;
}
const char *assist_yard_text(int what, int kind, int type) {
    static const u8 k_name[8] = {32, 69, 60, 23, 50, 14, 5, 41}, k_desc[8] = {46, 113, 104, 37, 64, 18, 9, 55};
    static char cache[3][8][9][160]; static u8 have[3][8][9];
    if (what < 0 || what > 2 || kind < 0 || kind > 7) return "";
    if (what == 2) type = 0;
    if (type < 0 || type > 8) return "";
    if (!have[what][kind][type]) {
        char *o = cache[what][kind][type];
        if (what == 0) sb_bmg("system", k_name[kind] + type, o, 160);
        else if (what == 1) sb_bmg("collect", k_desc[kind] + type, o, 160);
        else sb_bmg("collect", 27 + kind, o, 160);
        have[what][kind][type] = 1;
    }
    return cache[what][kind][type];
}
static int sb_first_owned(int k, int from, int d) {   /* the next part held from `from` the way d goes (from itself if d 0) */
    for (int t = from; t >= 0 && t < 9; t += d ? d : 1) if (sb_count(k, t) > 0) return t;
    return -1;
}
static int sb_held(int k) { return sb_first_owned(k, 0, 1) >= 0; }   /* (early on there is no cannon: the DS shows its tile empty) */
int assist_yard_view(YardView *v) {
    memset(v, 0, sizeof *v);
    if (!sb_where()) { g_sb.on = 0; return 0; }
    u32 o = g_sb.obj;
    if (!g_sb.on) {   /* (just opened: the anchor first, pointing at the one attached; the ship shown whole) */
        u32 keep = g_sb.obj; memset(&g_sb, 0, sizeof g_sb); g_sb.obj = keep;
        g_sb.on = 1; g_sb.kind = 0; g_sb.goal = -1;
        for (int k = 0; k < 8 && !sb_held(g_sb.kind); k++) g_sb.kind = k;
        g_sb.cur = sb_equipped(g_sb.kind);
    }
    u32 fn = rd32(o + 0x20C);
    int page = fn == SB_KINDS_FN ? 0 : fn == SB_LIST_FN ? 1 : 2;
    if (page != g_sb.page) { g_sb.page = page; g_sb.page_at = g_frames; }
    g_sb.gkind = (s32)rd32(o + 0x214);
    v->page = page; v->kind = g_sb.kind; v->cur = g_sb.cur;
    v->tried = page == 1 && g_sb.gkind == k_sb_panel[g_sb.kind] ? (int)rd32(o + 0x218) : -1;
    for (int k = 0; k < 8; k++) { v->equipped[k] = sb_equipped(k); for (int t = 0; t < 9; t++) v->count[k][t] = (signed char)sb_count(k, t); }
    if (v->tried == v->equipped[v->kind]) v->tried = -1;
    v->busy = g_sb.goal >= 0 || g_sb.attach || g_sb.leave || g_sb.revert;
    return 1;
}
void assist_yard_click(int what) { int clips_event(int, int); if (clips_event(4, what)) return; g_sb.click = what + 1; }
static void sb_kind(int k) {
    if (k < 0 || k > 7 || !sb_held(k)) return;
    if (k != g_sb.kind) { g_sb.kind = k; g_sb.cur = sb_equipped(k); g_sb.goal = -1; g_sb.attach = 0; }
    g_sb.open = 1;   /* (the game's list for it: the ship's camera turns to that part) */
}
/* the board's turn of a frame (from assist_apply_inner while the board is on screen): keys and clicks become the
 * board's choices, and the choices taps on the game's screen, one at a time as the game takes them */
static void sb_step(const AssistInput *in, const AssistInput *pv, u16 dn) {
    YardView v; if (!assist_yard_view(&v)) return;
    int act = in->action && !pv->action, back = in->roll && !pv->roll;
    int dx = 0, dy = 0;
    {   static int sdir; static u64 since;
        int s = in->walk_x > 0.6f ? 1 : in->walk_x < -0.6f ? 2 : in->walk_y > 0.6f ? 3 : in->walk_y < -0.6f ? 4 : 0;
        int rep = s && s == sdir && g_frames - since > 18 && (g_frames - since) % 6 == 0;
        if ((s && s != sdir) || rep) { dx = s == 1 ? 1 : s == 2 ? -1 : 0; dy = s == 3 ? 1 : s == 4 ? -1 : 0; }
        if (s != sdir) since = g_frames;
        sdir = s;
        if (dn & 0x10) dx = 1; if (dn & 0x20) dx = -1; if (dn & 0x40) dy = -1; if (dn & 0x80) dy = 1;
    }
    /* (the board's order of kinds: down the left column, then down the right) */
    static const u8 k_slot[8] = {0, 1, 2, 3, 4, 7, 6, 5};
    int slot = 0; for (int i = 0; i < 8; i++) if (k_slot[i] == g_sb.kind) slot = i;
    int pk = (dn & 0x200) ? -1 : ((dn & 0x100) || (in->item && !pv->item)) ? 1 : 0;   /* (DS L / R, the item button) */
    int click = g_sb.click - 1; g_sb.click = 0;
    if (click >= 0 && click <= 7) sb_kind(click);
    else if (click >= 10 && click <= 18) {
        int t = click - 10;
        if (t == g_sb.cur) act = 1; else { g_sb.cur = t; act = 1; }
    }
    else if (click == 20) act = 1;
    else if (click == 21) back = 1;
    if (dy || pk) {   /* (the next kind with a part held: none is skipped) */
        int d = dy ? dy : pk, s2 = slot;
        for (int i = 0; i < 7; i++) { s2 = (s2 + d + 8) & 7; if (sb_held(k_slot[s2])) { sb_kind(k_slot[s2]); break; } }
    }
    if (dx) { int t = sb_first_owned(g_sb.kind, g_sb.cur + dx, dx); if (t >= 0) g_sb.cur = t; }
    int eq = v.equipped[g_sb.kind], tried = v.tried >= 0 ? v.tried : eq;
    if (act) {
        if (g_sb.cur != tried) { g_sb.goal = g_sb.cur; g_sb.attach = 0; }   /* try it on */
        else if (g_sb.cur != eq) g_sb.attach = 1;                         /* tried on: attach it */
        g_sb.leave = 0;
    }
    if (back) {
        script_clear(); g_sb.goal = -1; g_sb.attach = 0; g_sb.open = 0;
        if (v.page == 1 && v.tried >= 0) g_sb.revert = 1;   /* a part tried on: put it back */
        else g_sb.leave = 1;
    }
    /* the taps, one at a time once the game has taken the last */
    if (g_nscript || g_frames - g_sb.tap_at < 12) return;
    int stable = (int)(g_frames - g_sb.page_at);
    int want = g_sb.kind, gk = g_sb.gkind, here = v.page == 1 && gk == k_sb_panel[want];
    if (g_sb.revert || g_sb.leave) {
        if (v.page == 1 && stable >= 20) { tap(17, 153); g_sb.tap_at = g_frames; g_sb.revert = 0; return; }   /* the blue back */
        if (g_sb.revert) { if (v.page == 0) g_sb.revert = 0; return; }
        if (v.page == 0 && stable >= 20) { tap(14, 178); g_sb.tap_at = g_frames; g_sb.leave = 0; }   /* the red back: out */
        return;
    }
    if (!(g_sb.open || g_sb.goal >= 0 || g_sb.attach)) return;
    if (v.page == 1 && !here && stable >= 20) { tap(17, 153); g_sb.tap_at = g_frames; return; }   /* (another kind's list) */
    if (v.page == 0 && stable >= 20) {
        int p = k_sb_panel[want];
        tap((p & 3) * 48 + 61, p < 4 ? 81 : 125); g_sb.tap_at = g_frames; return;
    }
    if (!here || stable < 30) return;
    g_sb.open = 0;
    u32 o = g_sb.obj;
    if (g_sb.goal >= 0) {
        int chosen = (int)rd32(o + 0x218);
        if (chosen == g_sb.goal) { g_sb.goal = -1; return; }
        int lo = 99, hi = -1;
        for (int r = 0; r < 3; r++) {
            int t = (s32)rd32(o + 0x21C + 4 * r);
            if (t < 0 || t > 8) continue;
            if (t == g_sb.goal) { tap(130, 87 + 26 * r); g_sb.tap_at = g_frames; return; }
            if (t < lo) lo = t; if (t > hi) hi = t;
        }
        if (hi < 0) return;
        tap(232, g_sb.goal < lo ? 55 : 146); g_sb.tap_at = g_frames;   /* (a line a tap) */
        return;
    }
    if (g_sb.attach) {
        if ((int)rd32(o + 0x218) == g_sb.cur && g_sb.cur != v.equipped[want]) { tap(77, 177); g_sb.tap_at = g_frames; }
        g_sb.attach = 0;
    }
}

/* View Ship (touch-screen mode 31: the shipyard's, the Collection's): the ship turns
 * as the stylus drags across it, + and - at the side zoom. Here the stick drags (a
 * held touch that walks with it, lifted and put back in the middle before it
 * reaches the frame's edge), the D-pad's up / down or the right stick (the camera
 * keys) zoom; Action does nothing (the only other button is Back, on B). */
static int g_ship_view;
int assist_ship_view(void) { return g_ship_view; }
static int ship_view_frame(u16 *keys, AssistInput *in, AssistInput *prev, int *touch, int *tx, int *ty) {
    static int held; static float px, py; static int zwait;
    float m = sqrtf(in->walk_x * in->walk_x + in->walk_y * in->walk_y);
    int zin = !(*keys & 0x40) || !(*keys & 0x100) || in->cam_y < -0.5f, zout = !(*keys & 0x80) || !(*keys & 0x200) || in->cam_y > 0.5f;   /* (up, R / W in; down, L / Q out) */
    *keys |= 0x3F0;
    if (zin != zout) {   /* (a tap on + or -, again every few frames while held) */
        held = 0;
        if (zwait <= 0 && g_nscript == 0) { tap(240, zin ? 38 : 178); zwait = 12; }
        zwait--;
        in->walk_x = in->walk_y = 0;
        return 1;
    }
    zwait = 0;
    if (m > 0.2f) {
        if (!held) { px = 112; py = 96; held = 1; }
        float sp = 1.0f + 3.0f * (m > 1 ? 1 : m);
        px += in->walk_x / m * sp; py += in->walk_y / m * sp;
        in->walk_x = in->walk_y = 0;
        if (px < 24 || px > 200 || py < 20 || py > 172) { held = 0; return 1; }   /* (lifted for a frame) */
        *touch = 1; *tx = (int)lroundf(px); *ty = (int)lroundf(py);
        return 1;
    }
    held = 0;
    g_focus = -1;   /* (no ring: nothing here is chosen) */
    if (in->roll && !prev->roll) tap(13, 176);   /* Back */
    return 1;
}

/* per frame, when navigation applies: returns 1 if it used the inputs */
static int assist_nav(u16 *keys, AssistInput *in, AssistInput *prev, int active) {
    g_nav = active;
    if (!active) { g_focus = -1; return 0; }
    if (paused() && g_nchoice) {   /* a question on the pause screen: up / down picks (the compositor rings it), Action answers, B is the last answer (No) */
        static int pd;
        g_focus = -1;
        int d = in->walk_y < -0.5f || !(*keys & 0x40) ? -1 : in->walk_y > 0.5f || !(*keys & 0x80) ? 1 : 0;
        if (d && d != pd) { g_choice_sel += d; if (g_choice_sel < 0) g_choice_sel = 0; if (g_choice_sel >= g_nchoice) g_choice_sel = g_nchoice - 1; }
        pd = d;
        *keys |= 0xF0;
        if (in->action && !prev->action && CHOICE_READY()) tap(g_cx[g_choice_sel], g_cy[g_choice_sel]);
        else if (in->roll && !prev->roll && CHOICE_READY()) tap(g_cx[g_nchoice - 1], g_cy[g_nchoice - 1]);
        in->walk_x = in->walk_y = 0;
        return 1;
    }
    if (!g_ntg) {   /* nothing to focus ("Touch the screen!"): the action button taps the middle */
        g_focus = -1;
        if (in->action && !prev->action) tap(128, 110);
        return 1;
    }
    /* keep the focus on the same thing as the screen changes */
    /* the same thing if it is still there, else start from the middle of the screen */
    int same = -1;
    {   /* a new main button appeared (a new screen or panel): start over there, once
         * it has held still (screens slide in) */
        static float pcx[MAX_TG], pcy[MAX_TG]; static int pn, settle;   /* (were 48: the name keyboard has 57+ targets, so the copy below ran past them into pn / settle and on) */
        int amax = 0;
        for (int i = 0; i < g_ntg; i++) { int a = (g_tg[i].x1 - g_tg[i].x0) * (g_tg[i].y1 - g_tg[i].y0); if (a > amax) amax = a; }
        int fresh = 0;
        for (int i = 0; i < g_ntg; i++) {
            if ((g_tg[i].x1 - g_tg[i].x0) * (g_tg[i].y1 - g_tg[i].y0) * 10 < amax * 6) continue;
            int seen = 0;
            for (int k = 0; k < pn; k++)
                if (fabsf(pcx[k] - tcx(&g_tg[i])) + fabsf(pcy[k] - tcy(&g_tg[i])) < 6) { seen = 1; break; }
            if (!seen) { fresh = 1; if (getenv("PH_TARGETLOG")) fprintf(stderr, "[focus] f%llu new main [%d,%d-%d,%d]\n", (unsigned long long)g_frames, g_tg[i].x0, g_tg[i].y0, g_tg[i].x1, g_tg[i].y1); }
        }
        if (fresh && pn) settle = 10;
        pn = g_ntg;
        for (int i = 0; i < g_ntg; i++) { pcx[i] = tcx(&g_tg[i]); pcy[i] = tcy(&g_tg[i]); }
        if (settle > 0) { settle--; g_focus = -1; }
    }
    if (g_focus >= 0) {   /* (animated things change shape: the one overlapping it most, or the nearest close by) */
        int bo = 0;
        for (int i = 0; i < g_ntg; i++) {
            int ix = (g_tg[i].x1 < g_focus_rect.x1 ? g_tg[i].x1 : g_focus_rect.x1) - (g_tg[i].x0 > g_focus_rect.x0 ? g_tg[i].x0 : g_focus_rect.x0);
            int iy = (g_tg[i].y1 < g_focus_rect.y1 ? g_tg[i].y1 : g_focus_rect.y1) - (g_tg[i].y0 > g_focus_rect.y0 ? g_tg[i].y0 : g_focus_rect.y0);
            if (ix > 0 && iy > 0 && ix * iy > bo) { bo = ix * iy; same = i; }
        }
        if (same < 0) {
            int n = nearest_to(tcx(&g_focus_rect), tcy(&g_focus_rect));
            if (n >= 0 && fabsf(tcx(&g_tg[n]) - tcx(&g_focus_rect)) + fabsf(tcy(&g_tg[n]) - tcy(&g_focus_rect)) < 14) same = n;
        }
    }
    if (g_shop && !g_shop_picked && g_focus_ware)
        for (int i = 0; i < g_nwares; i++) if (g_wares[i].actor == g_focus_ware && g_wares[i].tg >= 0 && g_wares[i].tg < g_ntg) same = g_wares[i].tg;
    if (same < 0 && g_shop_pref >= 0 && g_shop_pref < g_ntg) same = g_shop_pref;
    if (same < 0 && g_sign_pref >= 0 && g_sign_pref < g_ntg) same = g_sign_pref;
    if (same < 0) {   /* the first of the main buttons in reading order (not the corner back button) */
        float best = 1e9f;
        int amax = 0;
        for (int i = 0; i < g_ntg; i++) {
            if ((g_tg[i].x0 <= 3 && g_tg[i].y1 >= 188) || (g_tg[i].y1 <= 44 && g_tg[i].x1 - g_tg[i].x0 > 80)) continue;
            int a = (g_tg[i].x1 - g_tg[i].x0) * (g_tg[i].y1 - g_tg[i].y0);
            if (a > amax) amax = a;
        }
        for (int i = 0; i < g_ntg; i++) {
            if (g_tg[i].x0 <= 3 && g_tg[i].y1 >= 188 && g_ntg > 1) continue;
            if ((g_tg[i].x1 - g_tg[i].x0) * (g_tg[i].y1 - g_tg[i].y0) * 100 < amax * 85) continue;   /* the biggest */
            float k = tcy(&g_tg[i]) * 4 + tcx(&g_tg[i]);
            if (g_tg[i].y1 <= 44 && g_tg[i].x1 - g_tg[i].x0 > 80) k += 4000;   /* a title banner */
            if (k < best) { best = k; same = i; }
        }
    }
    g_focus = same >= 0 ? same : 0;
    if (g_shop && g_shop_ledger) g_ring = 1;   /* (the ledger always shows its focus) */
    static int prev_dir;
    int dir = 0;
    if (!(*keys & 0x10) || in->walk_x > 0.6f) dir = 1;        /* right */
    else if (!(*keys & 0x20) || in->walk_x < -0.6f) dir = 2;  /* left */
    else if (!(*keys & 0x40) || in->walk_y < -0.6f) dir = 3;  /* up */
    else if (!(*keys & 0x80) || in->walk_y > 0.6f) dir = 4;   /* down */
    if (dir && dir != prev_dir && !g_ring) { g_ring = 1; dir = -dir; }   /* first press: just show where it is */
    static u64 dir_since; static int dir_rep;
    if (dir != prev_dir) { dir_since = g_frames; dir_rep = 0; }
    int yr = g_yard_list ? yard_row_of(g_focus) : -1;
    if (yr >= 0 && (dir == 3 || dir == 4) && (dir != prev_dir || (g_frames - dir_since > 18 && g_frames - dir_since > 18 + 7u * dir_rep && ++dir_rep))) {
        int nr = yr + (dir == 4 ? 1 : -1);
        if (nr >= 0 && nr < 3 && g_yard_row_tg[nr] >= 0) g_focus = g_yard_row_tg[nr];
        else if (nr < 0 && g_yard_up >= 0) tap(tcx(&g_tg[g_yard_up]), tcy(&g_tg[g_yard_up]));      /* (the list scrolls; the focus stays on the top line) */
        else if (nr > 0 && g_yard_down >= 0) tap(tcx(&g_tg[g_yard_down]), tcy(&g_tg[g_yard_down]));
    }
    else if (dir > 0 && dir != prev_dir && g_shop && !g_shop_picked && g_shop_ledger && g_nwares)
        g_focus = ledger_step(g_focus, dir == 1 || dir == 4 ? 1 : -1);
    else if (dir > 0 && dir != prev_dir)
        g_focus = step_focus(g_focus, dir == 1 ? 1 : dir == 2 ? -1 : 0, dir == 3 ? -1 : dir == 4 ? 1 : 0);
    prev_dir = dir < 0 ? -dir : dir;
    *keys |= 0xF0;
    g_focus_rect = g_tg[g_focus];
    if (g_shop && !g_shop_picked) { g_focus_ware = 0; for (int i = 0; i < g_nwares; i++) if (g_wares[i].tg == g_focus) g_focus_ware = g_wares[i].actor; }
    if (in->action && !prev->action) {
        if (!g_ring) g_ring = 1;   /* first press after using the mouse: show the focus */
        else {
            if (g_shop && !g_shop_picked && !g_shop_lifted) for (int i = 0; i < g_nwares; i++) if (g_wares[i].tg == g_focus) { g_pick_actor = g_wares[i].actor; g_pick_frame = g_frames; }   /* (not the press that turns her page while the ware is already in her hand) */
            int r = g_yard_list ? yard_row_of(g_focus) : -1;
            if (r >= 0 && g_yard_row_st[r] == 2 && g_yard_attach >= 0) tap(tcx(&g_tg[g_yard_attach]), tcy(&g_tg[g_yard_attach]));   /* (the chosen part again: Attach it) */
            else tap(tcx(&g_focus_rect), tcy(&g_focus_rect));
        }
    }
    else if (in->roll && !prev->roll && paused()) tap(tcx(&g_tg[0]), tcy(&g_tg[0]));   /* B on the pause screen: Continue */
    else if (in->roll && !prev->roll && g_name_on) name_backspace();   /* B on the name keyboard: delete a letter */
    else if (in->roll && !prev->roll) {   /* B: the back button (bottom-left corner) */
        int b = -1, ba = 1 << 30;
        for (int i = 0; i < g_ntg; i++) {   /* the smallest thing in the very corner */
            int a = (g_tg[i].x1 - g_tg[i].x0) * (g_tg[i].y1 - g_tg[i].y0);
            if (g_tg[i].x0 <= 3 && g_tg[i].y1 >= 188 && a < ba) { ba = a; b = i; }
        }
        if (g_yard_list && g_yard_back >= 0) b = g_yard_back;   /* (the part list's back arrow stands above Attach) */
        if (b >= 0) tap(tcx(&g_tg[b]), tcy(&g_tg[b]));
    }
    in->walk_x = in->walk_y = 0;
    return 1;
}


/* ------------------------------------------------------------- map pen
 * The map on the touch screen is where the DS asks for real drawing: notes, marks,
 * routes. Without a pointer, a pen cursor stands in for the stylus: the stick moves
 * it (slowly near the centre for detail, fast at the rim), Action held is the pen
 * on the paper (so Action also presses the map's buttons under it), Slash switches
 * between the map's pen and eraser, Spin draws a straight line (first press marks
 * the start, the second draws to the cursor), Roll cancels a line or goes back. */
static int g_prompt_on = 1;   /* prompts / pen cursor shown (hidden while the mouse is in use) */
static struct { int on; float x, y; int drawing, line; float lx, ly; int idle; } g_pen = {0, 128, 96, 0, 0, 0, 0, 0};
int assist_st_pen(float *x, float *y, int *drawing, int *line, float *lx, float *ly);
int assist_pen(float *x, float *y, int *drawing, int *line, float *lx, float *ly) { if (!g_game_ph) return assist_st_pen(x, y, drawing, line, lx, ly);   /* (Spirit Tracks: its map view, assist_st.c) */
    if (!g_pen.on || !g_prompt_on) return 0;
    *x = g_pen.x; *y = g_pen.y; *drawing = g_pen.drawing; *line = g_pen.line; *lx = g_pen.lx; *ly = g_pen.ly;
    return g_pen.on;   /* 1 the map's pen, 2 marking a picture, 3 drawing on a surface the game gives (draw_scene) */
}
/* A drawing surface the game puts on the touch screen, where what is drawn is read as
 * a shape (the Cyclone Slate's symbols, ...): the pen cursor stays up for it, as on
 * the map. 0 none, else which (for the compositor's legend). */
int assist_draw_scene(void);
static int g_draw_kind;   /* this frame's (assist_draw_scene) */
int assist_draw_scene(void) { int assist_st_draw_scene(void); return g_game_ph ? g_draw_kind : assist_st_draw_scene(); }   /* (Spirit Tracks: a Crested Door) */
static int draw_scene_now(int field, int talking) {
    if (!field || talking || !g_single) return 0;
    int m = game_ui_mode();
    /* the Cyclone Slate (at sea): mode 59 with the symbol reader (ov003, PRC) loaded. (Not by its own overlay: with all
     * the sea items ov059 is loaded with it, but early in the game, Slate just found, it is ov050 / ov054.) */
    if (m == 59 && overlay_resident(3)) return 1;
    /* 54: the drawing panel of the field and dungeon overlays (ov026 02172f28, ov014
     * 0212e85c, ov032 02181c60 all open it with the same calls and go 54 -> 55 -> 1 when
     * what was drawn is read, as the Slate goes 59 -> 60): the number sign, crested doors */
    if (m == 54) return 2;
    return 0;
}
/* a crested door (map object 145, the Temple of the Ocean King) taken up close: its state +8 is 2 idle, 10 while the
 * camera is on it and it waits for the crest to be drawn on the touch screen in one stroke, 11 reading it. The game
 * holds the field meanwhile (halted), so the map's pen never came up and Action only tapped the door (reported) */
static int msg_waiting(void);
static int crest_door(void) {
    if (!g_single || !course_is("dngn_main")) return 0;
    u32 mgr = rd32(0x027E0F68u);
    if (!in_ram(mgr)) return 0;
    float px, pz; player_pos(&px, &pz);
    u32 arr = rd32(mgr + 0xC), n = rd32(mgr + 0x10);
    for (u32 i = 0; in_ram(arr) && i < n && i < 512; i++) {
        u32 o = rd32(arr + 4 * i);
        if (!in_ram(o) || rd32(o + 8) != 11 || mapobj_type(o) != 145) continue;
        float dx = q12(rd32(o + 0x18)) - px, dz = q12(rd32(o + 0x20)) - pz;
        if (dx * dx + dz * dz > 16) continue;
        u32 mp = msg_proc();
        return !(mp && msg_waiting());   /* (not while its message is up: Action turns that page) */
    }
    return 0;
}
static int map_screen(void) { return g_single && !strcmp(single_context(), "map"); }
/* the map's tool buttons: the two topmost things in its left column */
static void toggle_tool(void) {
    int a = -1, b = -1;
    for (int i = 0; i < g_ntg; i++) {
        if (g_tg[i].x1 > 48 || g_tg[i].y0 > 120 || g_tg[i].x1 - g_tg[i].x0 < 10) continue;
        if (a < 0 || g_tg[i].y0 < g_tg[a].y0) { b = a; a = i; }
        else if (b < 0 || g_tg[i].y0 < g_tg[b].y0) b = i;
    }
    static int which;   /* which one was pressed last: tap the other */
    which ^= 1;
    if (a < 0 || b < 0) {   /* the column came out as one target: Memo and Erase where they always are */
        tap(16, which ? 74 : 34);
        return;
    }
    const Target *t = &g_tg[which ? b : a];
    tap(tcx(t), tcy(t));
}
/* the map's back button (bottom-left corner) */
static void map_back_tap(void) {
    int b = -1, ba = 1 << 30;
    for (int i = 0; i < g_ntg; i++) {
        int a = (g_tg[i].x1 - g_tg[i].x0) * (g_tg[i].y1 - g_tg[i].y0);
        if (g_tg[i].x0 <= 3 && g_tg[i].y1 >= 188 && a < ba) { ba = a; b = i; }
    }
    /* (the left column can come out as one target, tools and Back together:
     * Back is at its foot) */
    if (b >= 0) tap(tcx(&g_tg[b]), g_tg[b].y1 - g_tg[b].y0 > 40 ? g_tg[b].y1 - 12 : tcy(&g_tg[b]));
    else tap(14, 180);
}
/* ---- the Cyclone Slate by the chart (PH: a frog chosen on the sea chart instead of a symbol drawn).
 * On the DS the Slate (touch-screen mode 59, ov059) is a stone to draw a frog's symbol on; NitroSDK's pattern
 * recognition (PRC, in ov003: PRC_InitInputPattern 020eed9c, PRC_GetRecognizedEntries 020ef6d8, called from ov009
 * 0211a584) compares the stroke with a prototype list (020fc3d8: entries 020fc3ec x 200, 24 bytes {enabled, kind,
 * code, correction, data, point index, point count, stroke count}; points 020fd6ac, s16 x / y in a 64 x 64 box,
 * (-1, -1) lifting the pen). The six frogs' symbols are kind 64, codes 126..131 (two ways of drawing each), frog i
 * = code 126 + i. Each frog is a GFIS actor in its quadrant's sea map (Map/sea/map0N.bin, LZ10, NPCA list: x, z at
 * +4 / +6 in 1/16 chart pixels, index at +9); found = adventure flag (9, 23 + i) (*027E0F74 +0, the decomp's
 * AdventureFlag_FrogGlyph_*); a quadrant's chart = flag (0, 9 + q). So: a chooser over the stone shows the whole
 * sea with the frogs, and Action plays the chosen frog's symbol as a stroke on the stone, which the game itself
 * recognises (its cyclone, its warp). The pen (Draw it yourself) and the mouse still draw. */
static const char *const k_frog_name[6] = {"Mercay Island", "Molida Island", "Bannan Island", "Dee Ess Island", "Isle of Frost", "Northeastern Sea"};
static struct { int ok, n, quad[6]; float x[6], y[6]; int ni; u8 iq[32], ix[32], iy[32]; } g_frogmap;
static struct { int picker, sel, was, playing, np, k, hold, after; short pts[96][2]; float t; int cool; } g_frog;
static void frog_load(void) {
    if (g_frogmap.ok) return;
    g_frogmap.ok = 1;
    const u8 *romfs_file(const char *path, u32 *size); u8 *lz10_decode(const u8 *d, u32 n, u32 *out_n);
    for (int q = 0; q < 4; q++) {
        char path[40]; snprintf(path, sizeof path, "Map/sea/map%02d.bin", q);
        u32 n = 0, un = 0; const u8 *raw = romfs_file(path, &n);
        u8 *d = raw ? lz10_decode(raw, n, &un) : NULL;
        if (getenv("PH_FROGLOG")) fprintf(stderr, "[frog] %s: %p %u -> %u\n", path, (const void *)raw, n, un);
        if (!d) continue;
        for (u32 k = 0; k + 12 < un; k++) {
            if (memcmp(d + k, "ACPN", 4)) continue;
            u32 size = d[k + 4] | d[k + 5] << 8 | d[k + 6] << 16 | (u32)d[k + 7] << 24, cnt = d[k + 8] | d[k + 9] << 8;
            for (u32 i = 0; i < cnt && k + 12 + 32 * (i + 1) <= un && 12 + 32 * (i + 1) <= size; i++) {
                const u8 *e = d + k + 12 + 32 * i;
                if (memcmp(e, "SIFG", 4)) continue;   /* (GFIS, stored backwards) */
                int idx = e[9];
                if (idx < 0 || idx > 5) continue;
                g_frogmap.quad[idx] = q; g_frogmap.x[idx] = (e[4] | e[5] << 8) / 16.0f; g_frogmap.y[idx] = (e[6] | e[7] << 8) / 16.0f;
                if (idx + 1 > g_frogmap.n) g_frogmap.n = idx + 1;
            }
            break;
        }
        free(d);
    }
    if (getenv("PH_FROGLOG")) for (int i = 0; i < 6; i++) fprintf(stderr, "[frog] %d quad %d at %.1f,%.1f (n %d)\n", i, g_frogmap.quad[i], g_frogmap.x[i], g_frogmap.y[i], g_frogmap.n);
    u32 n = 0; const u8 *il = romfs_file("Map/sea/island.ilb", &n);
    if (il && n > 0x1c && !memcmp(il, "ZILB", 4)) {
        int cnt = il[0x18] | il[0x19] << 8;
        for (int i = 0; i < cnt && g_frogmap.ni < 32 && 0x1c + 24u * (i + 1) <= n; i++) {
            const u8 *e = il + 0x1c + 24 * i;
            g_frogmap.iq[g_frogmap.ni] = e[20]; g_frogmap.ix[g_frogmap.ni] = e[21]; g_frogmap.iy[g_frogmap.ni] = e[22]; g_frogmap.ni++;
        }
    }
}
static int adv_flag(int f) {
    u32 a = rd32(0x027E0F74u);
    return in_ram(a) && (rd32(a + 4 * (f >> 5)) >> (f & 31) & 1);
}
static int frog_found(int i) { return adv_flag(9 * 32 + 23 + i); }
int assist_frog_glyph(int i, short (*pts)[2], int max) {
    if (!g_game_ph || i < 0 || i > 5 || !overlay_resident(3) || rd32(RGN(0x020fc3d8u, 0x020fc464u, 0x020FBAE8u, 0x020FD408u)) != RGN(0x020fc3ecu, 0x020fc478u, 0x020FBAFCu, 0x020FD41Cu) || rd32(RGN(0x020fc3dcu, 0x020fc468u, 0x020FBAECu, 0x020FD40Cu)) != 200) return 0;
    u32 pa = rd32(RGN(0x020fc3e0u, 0x020fc46cu, 0x020FBAF0u, 0x020FD410u));
    for (int k = 0; k < 200; k++) {
        u32 e = RGN(0x020fc3ecu, 0x020fc478u, 0x020FBAFCu, 0x020FD41Cu) + 24 * (u32)k;
        if (rd32(e + 4) != 64 || rd16(e + 8) != 126 + i) continue;
        int idx = (int)rd32(e + 16), n = rd16(e + 20);
        if (n > max) n = max;
        for (int j = 0; j < n; j++) { pts[j][0] = (short)rd16(pa + 4 * (idx + j)); pts[j][1] = (short)rd16(pa + 4 * (idx + j) + 2); }
        return n;
    }
    return 0;
}
int assist_frog_view(FrogView *v) {
    if (!g_game_ph || g_draw_kind != 1) return 0;
    frog_load();
    memset(v, 0, sizeof *v);
    v->n = g_frogmap.n; v->sel = g_frog.sel; v->drawing = !g_frog.picker || g_frog.playing || g_frog.cool < 0; v->playing = g_frog.playing || g_frog.cool < 0;
    for (int i = 0; i < v->n; i++) {
        v->found[i] = frog_found(i); v->quad[i] = g_frogmap.quad[i]; v->x[i] = g_frogmap.x[i]; v->y[i] = g_frogmap.y[i]; v->name[i] = k_frog_name[i];
    }
    for (int q = 0; q < 4; q++) if (adv_flag(9 + q)) v->charts |= 1 << q;
    v->ni = g_frogmap.ni; memcpy(v->iq, g_frogmap.iq, 32); memcpy(v->ix, g_frogmap.ix, 32); memcpy(v->iy, g_frogmap.iy, 32);
    return v->n > 0;
}
/* the chosen frog's symbol as a stroke on the stone: its prototype, 80 DS px across, in the middle of the stone (110
 * was too big: W and Z then weren't read, or read as another frog's) */
static void frog_play(int i) {
    short p[64][2]; int n = assist_frog_glyph(i, p, 64);
    if (n < 2) return;
    g_frog.np = 0;
    for (int j = 0; j < n && g_frog.np < 96; j++) {
        if (p[j][0] == -1 && p[j][1] == -1) { g_frog.pts[g_frog.np][0] = -1; g_frog.pts[g_frog.np++][1] = -1; continue; }
        g_frog.pts[g_frog.np][0] = (short)lroundf(128 + (p[j][0] - 32) * (80.0f / 64)); g_frog.pts[g_frog.np++][1] = (short)lroundf(94 + (p[j][1] - 32) * (80.0f / 64));
    }
    g_frog.playing = 1; g_frog.k = 0; g_frog.t = 0; g_frog.hold = 3; g_frog.after = 0;
    script_clear();
}
void assist_frog_click(int what) {
    { int clips_event(int, int); if (clips_event(5, what)) return; }
    if (!g_game_ph || g_draw_kind != 1 || g_frog.playing) return;
    if (what < 0) { g_frog.picker ^= 1; return; }
    if (what < 6) { g_frog.sel = what; if (frog_found(what)) frog_play(what); }
}
/* one frame of the stroke: 6 DS px a frame along it (the game reads the pen every other frame), the pen lifted
 * for 3 frames at a (-1, -1); returns 1 while it draws */
static int frog_stroke(int *touch, int *tx, int *ty) {
    if (!g_frog.playing) return 0;
    if (g_frog.hold > 0 && g_frog.k == 0) { g_frog.hold--; return 1; }   /* (the pen up first) */
    while (g_frog.k < g_frog.np - 1) {
        short *a = g_frog.pts[g_frog.k], *b = g_frog.pts[g_frog.k + 1];
        if (a[0] == -1 || b[0] == -1) {   /* a lift */
            if (++g_frog.t >= 3) { g_frog.k++; g_frog.t = 0; }
            return 1;
        }
        float dx = b[0] - a[0], dy = b[1] - a[1], L = sqrtf(dx * dx + dy * dy);
        if (g_frog.t >= L) { g_frog.k++; g_frog.t -= L; continue; }
        *touch = 1; *tx = (int)lroundf(a[0] + dx * g_frog.t / (L > 0 ? L : 1)); *ty = (int)lroundf(a[1] + dy * g_frog.t / (L > 0 ? L : 1));
        g_frog.t += 6;
        return 1;
    }
    if (g_frog.k == g_frog.np - 1 && g_frog.pts[g_frog.k][0] != -1 && g_frog.after < 2) {   /* the last point, held a moment */
        *touch = 1; *tx = g_frog.pts[g_frog.k][0]; *ty = g_frog.pts[g_frog.k][1]; g_frog.after++;
        return 1;
    }
    g_frog.playing = 0; g_frog.picker = 0; g_frog.after = 0;
    return 1;
}
/* the chooser's keys (the stone open, the chooser up): the stick / D-pad moves to the nearest frog that way,
 * Action plays its symbol, Item puts the chooser away (the pen), roll leaves the Slate */
static int frog_keys(int *touch, int *tx, int *ty, AssistInput *in, AssistInput *prev) {
    if (g_draw_kind != 1) { g_frog.was = 0; g_frog.playing = 0; return 0; }
    frog_load();
    if (!g_frog.was) {   /* the stone just opened: the chooser, on the first frog found */
        g_frog.was = 1; g_frog.picker = 1; g_frog.playing = 0; g_frog.cool = 0;
        g_frog.sel = 0; for (int i = g_frogmap.n - 1; i >= 0; i--) if (frog_found(i)) g_frog.sel = i;
    }
    if (frog_stroke(touch, tx, ty)) { if (!g_frog.playing) g_frog.cool = -90; return 1; }
    if (g_frog.cool < 0) {   /* (after a stroke: the Slate closes if the game took it; else the chooser comes back) */
        if (++g_frog.cool == 0) g_frog.picker = 1;
        return 1;
    }
    if (in->item && !prev->item) { g_frog.picker ^= 1; return 1; }
    if (!g_frog.picker || g_frogmap.n <= 0) return 0;
    if (in->roll && !prev->roll) { map_back_tap(); return 1; }
    if (in->action && !prev->action) { if (frog_found(g_frog.sel)) frog_play(g_frog.sel); return 1; }
    float m = sqrtf(in->walk_x * in->walk_x + in->walk_y * in->walk_y);
    if (m < 0.35f) { g_frog.cool = 0; return 1; }
    if (g_frog.cool > 0) { g_frog.cool--; return 1; }
    /* the overview's layout: quadrant q at column (q == 2 || q == 3), row (q == 0 || q == 2) */
    float ux = in->walk_x / m, uy = in->walk_y / m, best = 1e9f; int bi = -1;
    #define FX(i) (g_frogmap.x[i] + ((g_frogmap.quad[i] == 2 || g_frogmap.quad[i] == 3) ? 256 : 0))
    #define FY(i) (g_frogmap.y[i] + ((g_frogmap.quad[i] == 0 || g_frogmap.quad[i] == 2) ? 192 : 0))
    for (int i = 0; i < g_frogmap.n; i++) {
        if (i == g_frog.sel) continue;
        float dx = FX(i) - FX(g_frog.sel), dy = FY(i) - FY(g_frog.sel), d = sqrtf(dx * dx + dy * dy);
        if (d < 1) continue;
        float along = (dx * ux + dy * uy) / d;
        if (along < 0.35f) continue;
        float score = d * (2.0f - along);
        if (score < best) { best = score; bi = i; }
    }
    #undef FX
    #undef FY
    if (bi >= 0) g_frog.sel = bi;
    g_frog.cool = 14;
    return 1;
}
static int map_pen(u16 *keys, int *touch, int *tx, int *ty, AssistInput *in, AssistInput *prev) {
    (void)keys;
    int want = g_draw_kind ? 3 : 1;
    if (g_pen.on != want) { g_pen.on = want; g_pen.line = 0; g_pen.drawing = 0; if (want == 3 && g_draw_kind != 5) { g_pen.x = 128; g_pen.y = 96; } }
    if (g_game_ph && frog_keys(touch, tx, ty, in, prev)) { g_pen.drawing = 0; return 0; }   /* (the Slate's frog chooser) */
    float wx = in->walk_x, wy = in->walk_y, m = sqrtf(wx * wx + wy * wy);
    if (m > 0.12f) {
        float mm = m > 1 ? 1 : m, sp = 0.35f + 4.2f * powf(mm, 2.2f);   /* DS px a frame */
        g_pen.x += wx / m * sp; g_pen.y += wy / m * sp;
        g_pen.x = fminf(fmaxf(g_pen.x, 1), 254); g_pen.y = fminf(fmaxf(g_pen.y, 1), 190);
        if (g_draw_kind == 5) { g_pen.x = fminf(fmaxf(g_pen.x, 48), 203); g_pen.y = fminf(fmaxf(g_pen.y, 101), 144); }   /* (the pad) */
    }
    if (g_nscript) return 0;   /* a straight line / tool tap is being drawn */
    if (in->slash && !prev->slash) { if (!g_draw_kind) toggle_tool(); return 0; }
    if (in->spin && !prev->spin) {
        if (!g_pen.line) { g_pen.line = 1; g_pen.lx = g_pen.x; g_pen.ly = g_pen.y; }
        else {   /* the stroke, at about 3 px a frame */
            float dx = g_pen.x - g_pen.lx, dy = g_pen.y - g_pen.ly;
            int n = (int)(sqrtf(dx * dx + dy * dy) / 3) + 2;
            if (n > 80) n = 80;
            pen_up_first();
            for (int i = 0; i < 3; i++) add(g_pen.lx, g_pen.ly, 1, 0);   /* the pen settles first */
            for (int i = 0; i <= n; i++) add(g_pen.lx + dx * i / n, g_pen.ly + dy * i / n, 1, 0);
            for (int i = 0; i < 2; i++) add(g_pen.x, g_pen.y, 1, 0);
            add(0, 0, 0, 0); add(0, 0, 0, 0);
            g_pen.line = 0;
        }
        return 0;
    }
    if (in->roll && !prev->roll) {
        if (g_pen.line) g_pen.line = 0;
        else if (g_draw_kind == 5) { g_sign_draw = 0; g_ring = 1; g_focus = -1; }   /* (done: back to OK / Rewrite; an empty pad takes the pen again) */
        else if (g_draw_kind == 4) tap(g_pen.x, g_pen.y);   /* (a crested door: any touch is read as the try; a dot
                                                            * fails, the game says so and hands Link back) */
        else map_back_tap();
        return 0;
    }
    g_pen.drawing = in->action;
    if (in->action) { *touch = 1; *tx = (int)lroundf(g_pen.x); *ty = (int)lroundf(g_pen.y); }
    return 1;
}


/* ------------------------------------------------------------- marking a picture
 * Astrid's basement on the Isle of Ember: her door opens when the island's three
 * torches are marked on the map painted beside it. The DS shows the painting on the
 * touch screen and every touch leaves a flame where it lands; after three it checks
 * them (each within 14 px of a torch) and either opens the door or wipes them.
 * Here the pen cursor does it: the stick moves it over the painting, Action leaves
 * a flame under it. Nothing else touches the screen meanwhile (Action's usual probe
 * taps in front of Link would each have left a flame).
 * The painting (a map object, class ov020 vtable 02178884): +8 its state (0 idle,
 * 1 opening, 3 its message, 4 waiting for marks, 5 checking, 6 right, 7 wrong),
 * +0x64 marks made, +0x70 their (x, y) on the touch screen. */
int overlay_resident(int n);
static u32 mark_painting(void) {
    static u32 obj; static u64 seen;
    if (obj && g_frames - seen < 30 && in_ram(obj) && rd32(obj) == RGN(0x02178884u, 0x02178924u, 0x02177D24u, 0x02179DA4u)) { seen = g_frames; return obj; }
    obj = 0;
    if (g_frames % 8) return 0;
    u32 mgr = rd32(0x027E0F68u);
    if (!in_ram(mgr) || !overlay_resident(20)) return 0;
    u32 arr = rd32(mgr + 0xC), n = rd32(mgr + 0x10);
    for (u32 i = 0; in_ram(arr) && i < n && i < 512; i++) {
        u32 o = rd32(arr + 4 * i);
        if (in_ram(o) && rd32(o) == RGN(0x02178884u, 0x02178924u, 0x02177D24u, 0x02179DA4u)) { obj = o; seen = g_frames; break; }
    }
    return obj;
}
/* the painting is up close (its message, the marking, the answer): 1, and how many
 * marks are made; marking != 0 while it waits for one */
int assist_mark_scene(int *made, int *marking) { if (!g_game_ph) return 0;   /* Spirit Tracks: not yet */
    u32 o = adventure() ? mark_painting() : 0;
    u32 st = o ? rd32(o + 8) : 0;
    if (st < 3 || st > 7) return 0;
    if (made) *made = rd16(o + 0x64) > 3 ? 3 : rd16(o + 0x64);
    if (marking) *marking = st == 4 && rd16(o + 0x64) < 3;
    return 1;
}
static void mark_pen(AssistInput *in, AssistInput *prev) {
    if (!g_pen.on) { g_pen.on = 2; g_pen.line = 0; g_pen.drawing = 0; g_pen.x = 128; g_pen.y = 96; }
    float wx = in->walk_x, wy = in->walk_y, m = sqrtf(wx * wx + wy * wy);
    if (m > 0.12f) {
        float mm = m > 1 ? 1 : m, sp = 0.35f + 3.4f * powf(mm, 2.2f);   /* DS px a frame */
        g_pen.x = fminf(fmaxf(g_pen.x + wx / m * sp, 4), 251); g_pen.y = fminf(fmaxf(g_pen.y + wy / m * sp, 4), 187);
    }
    g_pen.drawing = g_nscript != 0;
    if (g_nscript == 0 && in->action && !prev->action) {
        pen_up_first();
        for (int i = 0; i < 6; i++) add(g_pen.x, g_pen.y, 1, 0);
        for (int i = 0; i < 6; i++) add(g_pen.x, g_pen.y, 0, 0);
    }
}

/* ------------------------------------------------------------- shops
 * In a shop the touch screen is a 3D close-up of the counter: the wares are actors
 * (shop items, FourCC IT..), touched where they stand. They become focus targets
 * like menu buttons, projected through the touch screen's camera (the camera
 * manager's +8). While the shopkeeper is still talking (a page appearing, or the
 * page-turn arrow up) Action turns the page instead; Roll presses Quit. */
static int g_shop;   /* items on show this frame */
/* the wares for the shop ledger (single.c): which ware each target is, and its
 * price as the game itself works it out (hle_adv_update calls each ware's price
 * function: the seller's own prices, Beedle's discount) */
static struct { u32 actor; int price; } g_prices[16]; static int g_nprices;
static int g_shop_picked;   /* a ware was picked: Buy / Quit are up */
void assist_shop_prices(Cpu *c) {   /* (from the adventure update, in the game's own context) */
    g_nprices = 0;
    if (!g_shop) return;
    u32 am = rd32(G_ACTOR_MGR);
    if (!in_ram(am)) return;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    for (int i = 0; in_ram(tab) && i < n && i < 512 && g_nprices < 16; i++) {
        u32 a = rd32(tab + 4 * i);
        if (!in_ram(a) || (rd32(a + 4) >> 16) != ('I' << 8 | 'T')) continue;
        u32 id = rd32(a + 0x158), vt = rd32(a);
        if (id < 2 || id > 22 || !in_ram(vt)) continue;
        u32 fn = rd32(vt + 0xC0);   /* ActorShopItem::vfunc_c0: GetPrice with the discount */
        if (fn < 0x02000000 || fn >= 0x02400000) continue;
        u32 save[16]; memcpy(save, c->r, sizeof save);
        c->r[13] = (c->r[13] - 0x40) & ~7u; c->r[0] = a;
        rt_call(c, fn);
        int price = (int)c->r[0];
        memcpy(c->r, save, sizeof save);
        if (price > 0 && price < 100000) { g_prices[g_nprices].actor = a; g_prices[g_nprices].price = price; g_nprices++; }
    }
}
static struct { u32 actor; float sx, sy; } g_home[16]; static int g_nhome, g_shop_age;   /* the wares' places (shop_targets) */
static int g_shop_req;     /* a click on the ledger, done on the next frame (assist_shop_click) */
void assist_shop_click(int what) { { int clips_event(int, int); if (clips_event(2, what)) return; } if (!g_game_ph) { void assist_st_shop_click(int); assist_st_shop_click(what); return; } g_shop_req = what + 1; }
static int shop_btn(int quit), shop_page_btn(void);
static int msg_waiting(void);
int assist_shop_view(ShopView *v) { if (!g_game_ph) { int assist_st_shop_view(ShopView *); return assist_st_shop_view(v); }   /* (Spirit Tracks: assist_st.c) */
    if (!g_shop) return 0;
    memset(v, 0, sizeof *v);
    v->picked = g_shop_picked; v->pick = -1; v->focus = -1; v->focus_btn = -1;
    for (int i = 0; i < g_nwares; i++) {
        v->id[i] = g_wares[i].id; v->price[i] = g_wares[i].price; v->sx[i] = g_wares[i].sx; v->sy[i] = g_wares[i].sy; v->actor[i] = g_wares[i].actor;
        if (g_wares[i].actor == g_pick_actor) v->pick = i;
        if (!g_shop_picked && g_wares[i].tg == g_focus) v->focus = i;
    }
    v->n = g_nwares;
    /* a pick on its way: the board shows the ware coming forward once the game has taken the press (the shop's manager,
     * pointer at 02183DE0, state 1 choosing, +0x14 the chosen ware: set ~9 frames after the press, ~30 before Buy / Put back
     * come up; it stays set while a put-back ware goes home, hence the press's own frame too). A press the game ignores
     * (one while her words are still coming) never sets it, so nothing comes forward then. */
    { u32 sm = rd32(RGN(0x02183DE0u, 0x02183E80u, 0x02183260u, 0x021853E0u)); int chosen = in_ram(sm) && rd32(sm) == 1 ? (int)rd32(sm + 0x14) : -1;
      if (getenv("PH_SHOPLOG")) { static int lc = 99; if (chosen != lc) fprintf(stderr, "[shop] f%llu chosen %d (press f%llu)\n", (unsigned long long)g_frames, chosen, (unsigned long long)g_pick_frame); lc = chosen; }
      if (g_shop_picked) g_pick_frame = 0;
      else if (g_pick_frame && (g_frames - g_pick_frame > 180 || (chosen < 0 && g_frames - g_pick_frame > 30))) g_pick_frame = 0;
      if (g_shop_picked) v->focus_btn = g_focus == shop_btn(0) ? 0 : g_focus == shop_btn(1) ? 1 : -1;
      else if (g_pick_frame && chosen >= 0 && v->pick >= 0) v->going = 1;
      else v->pick = -1; }
    u32 im = rd32(0x027E0FB4);
    v->rupees = in_ram(im) ? rd16(im + 0x22) : -1;
    { static u64 tk; if (msg_waiting() || shop_page_btn() >= 0) tk = g_frames + 1;   /* (held 3 frames: with 3D on both screens the
                                                                                      * message state can read every other frame) */
      v->talking = tk && g_frames + 1 - tk <= 3; }
    v->still = !g_shop_lifted && g_shop_age > 20;
    return 1;
}
static int project_cam(u32 cam, float wx, float wy, float wz, float *sx, float *sy) {
    if (!in_ram(cam)) return 0;
    float t = tanf((float)(s16)rd16(cam + 4) * (6.2831853f / 65536.0f)), asp = q12(rd32(cam + 8));
    if (t <= 0.01f || asp <= 0.01f) return 0;
    float d[3] = {wx - q12(rd32(cam + 0x260)), wy - q12(rd32(cam + 0x264)), wz - q12(rd32(cam + 0x268))}, v[3];
    for (int j = 0; j < 3; j++) { v[j] = 0; for (int i = 0; i < 3; i++) v[j] += q12(rd32(cam + 0x1C + 12 * i + 4 * j)) * d[i]; }
    if (v[2] > -0.05f) return 0;
    *sx = 128.0f * (1.0f - v[0] / v[2] / (asp * t));
    *sy = (v[1] / v[2] / t + 1.0f) * (4096.0f / 42.0f);
    return 1;
}
static void shop_targets(void) {
    g_shop = 0; g_shop_pref = -1;
    /* (the wares are kept while Buy / Quit are up: the ledger still lists them) */
    u32 m = rd32(0x027E0F64), am = rd32(G_ACTOR_MGR);
    if (!in_ram(m) || !in_ram(am)) return;
    u32 cam = rd32(m + 8);
    if (!in_ram(cam)) return;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    /* of the touchable sprites/backgrounds keep only the buttons along the bottom
     * (Quit; Buy and Quit when an item is picked); the speech box isn't one */
    Target keep[MAX_TG]; int nk = 0;
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 140 && g_tg[i].y1 - g_tg[i].y0 >= 10) keep[nk++] = g_tg[i];
    /* the counter view has 3D on both screens, so the touch screen's engine changes
     * every frame and only every other frame shows its buttons: keep them */
    static Target last[MAX_TG]; static int nlast; static u64 last_f;
    if (nk) { memcpy(last, keep, sizeof(Target) * (size_t)nk); nlast = nk; last_f = g_frames; }
    else if (g_frames - last_f <= 3) { memcpy(keep, last, sizeof(Target) * (size_t)nlast); nk = nlast; }
    /* the counter is seen from above: a shopkeeper who greets the player in the room
     * first (Beedle) has the wares on show already, seen through the room's camera;
     * they are the shop's only once the camera looks down on the counter (or Buy and
     * Quit are up: a ship part is shown on a camera of its own), and their places
     * are taken afresh whenever the camera moves */
    {
        static float lp[3]; float p[3], d[3], mv = 0;
        for (int i = 0; i < 3; i++) { p[i] = q12(rd32(cam + 0x260 + 4 * i)); d[i] = p[i] - q12(rd32(cam + 0x26C + 4 * i)); mv += fabsf(p[i] - lp[i]); lp[i] = p[i]; }
        float dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), back_y = dl > 0.001f ? d[1] / dl : 0;   /* 1: straight down */
        if (getenv("PH_SHOPLOG") && g_frames % 30 == 0) fprintf(stderr, "[shopcam] f%llu back_y %.2f pos %.2f %.2f %.2f\n", (unsigned long long)g_frames, back_y, p[0], p[1], p[2]);
        static u64 counter_seen, btn_seen;
        if (nk >= 2) btn_seen = g_frames;
        if (back_y >= 0.7f) {
            counter_seen = g_frames;
            if (mv > 0.02f && !g_shop_picked) { g_nhome = 0; g_shop_age = 0; }
        } else if (nk < 2) {
            /* (soon after the counter view, Buy and Quit not up since: a ware just
             * picked, shown on its own camera before they come: the ledger stays) */
            if (g_nwares && btn_seen < counter_seen && g_frames - counter_seen < 240) { g_ntg = 0; g_shop = 1; g_shop_lifted = 1; return; }
            g_shop_picked = 0; g_nwares = 0; g_nhome = 0; g_shop_age = 0; return;
        }
    }
    int had_items = 0;
    for (int i = 0; in_ram(tab) && i < n && i < 512; i++) {
        u32 a = rd32(tab + 4 * i);
        if (in_ram(a) && rd8(a + 0x118) && (rd32(a + 4) >> 16) == ('I' << 8 | 'T')) { had_items = 1; break; }
    }
    if (!had_items && getenv("PH_SHOPLOG") && g_frames % 30 == 0) fprintf(stderr, "[shop] f%llu no items\n", (unsigned long long)g_frames);
    if (!had_items) { g_shop_picked = 0; g_nwares = 0; g_pick_actor = 0; g_pick_frame = 0; g_focus_ware = 0; return; }
    memcpy(g_tg, keep, sizeof(Target) * (size_t)nk); g_ntg = nk;
    g_shop = 1; g_shop_age++;
    g_shop_picked = nk >= 2;
    if (nk >= 2) { g_shop_lifted = 1; return; }   /* an item is picked: just Buy / Quit */
    g_nwares = 0; g_shop_lifted = 0;
    g_shop_pref = g_ntg;   /* the wares come next: start on them, not on Quit */
    for (int i = 0; in_ram(tab) && i < n && i < 512 && g_ntg < MAX_TG; i++) {
        u32 a = rd32(tab + 4 * i);
        if (!in_ram(a) || !rd8(a + 0x118) || !rd8(a + 0x11A) || rd32(a + 0x12C) != 0) continue;
        u32 t = rd32(a + 4);
        if ((t >> 24) != 'I' || ((t >> 16) & 0xFF) != 'T') continue;
        u32 wid = rd32(a + 0x158);
        if (wid < 1 || wid > 22) continue;   /* (empty places on the counter hold an item with none) */
        float sx, sy;
        if (!project_cam(cam, q12(rd32(a + 0x48)), q12(rd32(a + 0x4C)) + 0.15f, q12(rd32(a + 0x50)), &sx, &sy)) continue;
        if (sx < 4 || sx > 252 || sy < 4 || sy > 188) continue;
        int dup = 0;
        for (int k = 0; k < g_ntg; k++) if (fabsf(tcx(&g_tg[k]) - sx) < 8 && fabsf(tcy(&g_tg[k]) - sy) < 8) dup = 1;
        if (dup) continue;
        int x0 = (int)sx - 14, y0 = (int)sy - 14;
        if (g_nwares < 16) {
            ShopWare *w = &g_wares[g_nwares++];
            /* where it rests on the counter (first seen): a picked ware is lifted and
             * moves, the ledger's order and its picture stay */
            int h = -1;
            for (int k = 0; k < g_nhome; k++) if (g_home[k].actor == a) h = k;
            if (h < 0 && g_nhome < 16 && g_shop_age > 20) { h = g_nhome++; g_home[h].actor = a; g_home[h].sx = sx; g_home[h].sy = sy; }
            w->actor = a; w->id = (int)rd32(a + 0x158); w->tg = g_ntg; w->price = -1;
            w->sx = h >= 0 ? g_home[h].sx : sx; w->sy = h >= 0 ? g_home[h].sy : sy;
            if (h < 0 || fabsf(g_home[h].sx - sx) + fabsf(g_home[h].sy - sy) > 1.5f) g_shop_lifted = 1;
            for (int k = 0; k < g_nprices; k++) if (g_prices[k].actor == a) w->price = g_prices[k].price;
        }
        g_tg[g_ntg++] = (Target){(s16)(x0 < 0 ? 0 : x0), (s16)(y0 < 0 ? 0 : y0), (s16)(x0 + 28 > 256 ? 256 : x0 + 28), (s16)(y0 + 28 > 192 ? 192 : y0 + 28), (s16)g_screen_wide_ext};
    }
    /* a ware that went from the counter while the others stay (Beedle's ship part,
     * picked: shown on a camera of its own) keeps its line, at its place */
    for (int k = 0; k < g_nhome && g_nwares < 16 && g_nwares; k++) {
        u32 a = g_home[k].actor; int have = 0;
        for (int i = 0; i < g_nwares; i++) if (g_wares[i].actor == a) have = 1;
        if (have || !in_ram(a) || (rd32(a + 4) >> 16) != ('I' << 8 | 'T')) continue;
        u32 wid = rd32(a + 0x158);
        if (wid < 1 || wid > 22) continue;
        ShopWare *w = &g_wares[g_nwares++];
        w->actor = a; w->id = (int)wid; w->tg = -1; w->price = -1; w->sx = g_home[k].sx; w->sy = g_home[k].sy;
        for (int q = 0; q < g_nprices; q++) if (g_prices[q].actor == a) w->price = g_prices[q].price;
        g_shop_lifted = 1;
    }
    /* the ledger lists them in reading order: shelf by shelf (rows 24 px apart), left to right */
    for (int i = 1; i < g_nwares; i++) {
        ShopWare w = g_wares[i]; int j = i;
        while (j > 0 && ((int)(g_wares[j - 1].sy / 24) > (int)(w.sy / 24) ||
                         ((int)(g_wares[j - 1].sy / 24) == (int)(w.sy / 24) && g_wares[j - 1].sx > w.sx))) { g_wares[j] = g_wares[j - 1]; j--; }
        g_wares[j] = w;
    }
    for (int i = g_nwares - 1; i >= 0; i--) if (g_wares[i].tg >= 0) g_shop_pref = g_wares[i].tg;
    for (int i = 0; i < g_nwares; i++) if (g_wares[i].tg >= 0 && g_wares[i].actor == g_pick_actor) g_shop_pref = g_wares[i].tg;   /* (put back: the focus stays on it) */
    static int log = -1; if (log < 0) log = getenv("PH_SHOPLOG") != NULL;
    if (log && g_frames % 30 == 0) {
        fprintf(stderr, "[shop] f%llu picked=%d keep=%d prices=%d:", (unsigned long long)g_frames, g_shop_picked, nk, g_nprices);
        for (int i = 0; i < g_nwares; i++) fprintf(stderr, " id%d@%.0f,%.0f$%d", g_wares[i].id, g_wares[i].sx, g_wares[i].sy, g_wares[i].price);
        fprintf(stderr, "\n");
    }
}
/* the ledger is on screen (single.c sets it each frame it draws one): the stick and
 * D-pad move down and up its list instead of across the counter */
int g_shop_ledger;
static int ledger_step(int from, int d) {
    int at = -1;
    for (int i = 0; i < g_nwares; i++) if (g_wares[i].tg == from) at = i;
    if (at < 0) { for (int i = 0; i < g_nwares; i++) if (g_wares[i].tg >= 0) return g_wares[i].tg; return from; }
    for (int i = at + d; i >= 0 && i < g_nwares; i += d) if (g_wares[i].tg >= 0) return g_wares[i].tg;   /* (a ware away from the counter has no place to touch) */
    return from;
}
/* the shopkeeper still has a page to show: one appearing (MsgProc +0x122) or one
 * complete and waiting for a tap (+0x276 clear; it is set while a page appears and
 * while the shop just waits for a choice) */
static int msg_waiting(void) {
    u32 mp = msg_proc();
    return mp && (rd8(mp + 0x122) || !rd8(mp + 0x276));
}
/* the shop's buttons along the bottom: Quit alone in the middle, or Buy (left) and
 * Quit (right) while a ware is picked */
static int shop_btn(int quit) {
    int b = -1;
    for (int i = 0; i < g_ntg; i++) {
        if (g_tg[i].y1 < 168 || g_tg[i].y1 - g_tg[i].y0 < 10) continue;
        if (!g_shop_picked) { if (quit && tcx(&g_tg[i]) > 80 && tcx(&g_tg[i]) < 176) b = i; continue; }
        if (b < 0 || (quit ? tcx(&g_tg[i]) > tcx(&g_tg[b]) : tcx(&g_tg[i]) < tcx(&g_tg[b]))) b = i;
    }
    return b;
}

/* a purchase the shopkeeper turned down ("you can't hold any more", not enough Rupees): the
 * shop's manager (ov031, its pointer at 02183DE0; the decomp's data_ov031_02183e80) is in state 2
 * (0 outside, 1 choosing, 4 leaving) with the ware still chosen, and only the button at the bottom
 * middle (the one that is Leave while choosing) puts it back and goes on; a tap elsewhere does
 * nothing. MsgProc can't tell these pages from "anything else?" (state 1), where that button
 * leaves the shop. */
static int shop_page_btn(void) {
    if (!g_shop || g_shop_picked) return -1;
    u32 sm = rd32(RGN(0x02183DE0u, 0x02183E80u, 0x02183260u, 0x021853E0u));
    if (!in_ram(sm) || rd32(sm) != 2) return -1;
    return shop_btn(1);
}

/* ------------------------------------------------------------- per frame */
/* screen point of a world point (DS touch-screen pixels); 0 if off camera */
static int world_screen(float x, float y, float z, float *sx, float *sy) {
    if (project(x, y, z, sx, sy)) return 1;
    float px, pz; player_pos(&px, &pz);
    to_screen(x - px, z - pz, sx, sy);
    return 1;
}
static void grab_start(float x, float y);
static void tap_cand(const Cand *c) {
    float sx, sy;
    world_screen(c->x, c->y + (c->verb == V_SPEAK || c->verb == V_CHECK ? 0.6f : 0.35f), c->z, &sx, &sy);
    if (c->verb == V_GRAB && c->mt != 71) { pen_up_first(); grab_start(sx, sy); return; }   /* (a pull handle is taken hold of by
                                                                                              * a tap: held, the pen kept Link from it) */
    tap(sx, sy);
}

/* walking Link to a spot first (a sign read from behind): the pen is held on the
 * spot's ground point until he is there, then the target is tapped */
static struct { int on, frames, turn, way, held; float x, z, wx, wz; Cand then; } g_appr;   /* way: go by (wx, wz) first;
                                                                                         * held: the stick was already pushed at the press */

/* Action on a prompt while the stick still walks Link (Spirit Tracks' twin-notes item 86, the same in PH's direct
 * movement): the tap was made at the press, while the camera still trailed a running Link (it landed beside the
 * thing), and once it was done the held stick took him back through the direct walk at once, which cancelled the
 * game's walk to the thing (he ran past a sign and off the ledge). On the DS a tap commits Link until the stylus
 * touches again. So: if the stick walked him in the last 6 frames he stands for ACT_GAP frames, then the tap is
 * aimed where the thing is at that moment; afterwards the stick waits until it is let go, something is carried, a
 * message opens, another prompt is chosen or 90 frames pass. Slash / Spin / Roll or the mouse end it. */
#define ACT_GAP 8
static struct { int on, wait; u64 until; Cand c; } g_act;
static u64 g_walk_last;   /* the last frame the stick walked Link */
static int act_recent_walk(void) { return direct_move() && g_frames - g_walk_last <= 6; }
static void act_tap(const Cand *c) {
    g_act.on = 1; g_act.c = *c; g_act.until = g_frames + 90 + ACT_GAP; g_act.wait = 0;
    if (act_recent_walk()) g_act.wait = ACT_GAP; else tap_cand(c);
}
static int act_holding(const AssistInput *in, int talking) {   /* does the stick wait (Link is on his way to act)? */
    if (!g_act.on) return 0;
    if (g_act.wait > 0) return 1;   /* (standing for the tap) */
    float m = sqrtf(in->walk_x * in->walk_x + in->walk_y * in->walk_y);
    int other = g_tgt.verb != V_NONE && (g_tgt.verb != g_act.c.verb || fabsf(g_tgt.x - g_act.c.x) > 0.3f || fabsf(g_tgt.z - g_act.c.z) > 0.3f);
    if (m <= 0.2f || g_frames > g_act.until || talking || carrying() || other) g_act.on = 0;
    return g_act.on;
}

/* holding on (push blocks, levers, anything Link grabs rather than lifts): on the DS
 * the stylus stays on the thing and slides the way it should go; lifting it lets go.
 * Here the pen stays down from the moment Link grabs; the stick slides it from the
 * grab point (slowly: a fast pen is a sword stroke), Action or Roll lets go. */
static struct { int on, frames, away, pull, leave, seen; float ax, ay, px, py; } g_grab;
/* A pull handle (map object 71), once Link holds it, shows an arrow button on the touch screen (a 32 x 32 frame of
 * tile 297, palette 10, priority 3, round the arrow, tile 293); each touch on it pulls the handle further out (held,
 * it keeps pulling) and the door it works opens. The port held the pen on the handle instead, so Link stood holding
 * it and nothing happened, with a Phantom on the way (reported, ToOK B2). A handle on a block's side (the Temple of
 * Courage) gets a sideways frame of other tiles (287 / 289 / 303, same palette and priority; the arrow 293 in palette
 * 8, pointing the way to pull): the frame's tiles are taken as a range. Its middle, or 0. */
static int pull_arrow(float *x, float *y) {
    int e = gpu_a_on_top() ? 1 : 0, n = 0, x0 = 999, y0 = 999, x1 = -999, y1 = -999;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int t = (o[4] | o[5] << 8) & 0x3FF;
        if ((o[1] & 3) == 2 || t < 286 || t > 304 || t == 293 || ((o[5] >> 4) != 10) || ((o[5] >> 2) & 3) != 3) continue;
        int sx = (o[2] | o[3] << 8) & 0x1FF, sy = o[0];
        if (sx >= 256) sx -= 512;
        if (sy >= 192) sy -= 256;
        n++; if (sx < x0) x0 = sx; if (sy < y0) y0 = sy; if (sx + 16 > x1) x1 = sx + 16; if (sy + 8 > y1) y1 = sy + 8;
    }
    if (n < 2 || x1 - x0 > 48 || y1 - y0 > 48) return 0;
    *x = (x0 + x1) * 0.5f; *y = (y0 + y1) * 0.5f;
    return 1;
}
static void grab_start(float x, float y) {
    script_clear();   /* holding takes over the pen */
    g_grab.on = 1; g_grab.frames = 0; g_grab.away = 0; g_grab.pull = 0; g_grab.leave = 0; g_grab.seen = 0;
    g_grab.ax = g_grab.px = x; g_grab.ay = g_grab.py = y;
}

/* ------------------------------------------------------------- aiming items
 * The item button: a short press uses the item at once (at the target in front, as
 * before). Held, it aims: R stays held, which readies the item (the game's camera
 * pulls back for it), and
 *  - the boomerang and bombchus (the DS draws their path): the pen goes down on
 *    Link and the stick draws the path, moving a point over the ground (so the
 *    camera's pull-back doesn't bend it); letting go of the button launches it.
 *    Bombchus are steered on the map: the item icon is tapped (as the DS does;
 *    not R), the map comes up on the touch screen, the pen starts on Link's icon
 *    once it has zoomed in and the stick moves it over the map; letting go of the
 *    button lifts the pen and presses GO!;
 *  - the others (bow, hook, hammer, bombs, shovel): a reticle on the ground starts
 *    at the target in front, the stick moves it, letting go taps there.
 * The equipped item: ItemManager (*027E0FB4) +0 (2 boomerang, 3 shovel, 4 bombs,
 * 5 bow, 6 hook, 7 bombchus, 8 hammer). */
#define G_ITEM_MGR 0x027E0FB4u
static struct { int on, frames, path, down, item, flat, go, seen, drawn, back; float x, z, y, sx, sy, rx, ry; u32 act, atype; } g_aim;
/* The hook's reticle on a creature (daily check 19: a Stag Beetle's mask, HTW 18-1): it stays on the creature as it moves
 * and the tap goes on its body, 0.6 above its feet, as a player taps it on the DS. Projected on the floor, the game
 * found the floor under the tap short of the creature (it reads the tap at the hook's height) and the hook stopped about a
 * unit in front of it: the mask never came off. The stick moving the reticle lets the creature go. */
static int aim_follow(void) {
    u32 a = g_aim.act;
    if (!a) return 0;
    if (!in_ram(a) || !rd8(a + 0x118) || rd32(a + 4) != g_aim.atype) { g_aim.act = 0; return 0; }
    g_aim.x = q12(rd32(a + 0x48)); g_aim.z = q12(rd32(a + 0x50));
    return 1;
}
static float aim_y(void) { return g_aim.act ? q12(rd32(g_aim.act + 0x4C)) + 0.6f : g_aim.y; }
/* the item icon (the touch screen's top right): a tap takes the item out, another puts it away. Bombchus are used
 * this way: taken out with R, the map came up and a path could be drawn, but lifting the pen put them away again
 * instead of asking GO! / CANCEL, so none was ever sent (daily check 13, 2026-12-22). (Neither a second tap nor R puts the
 * map away: its Back button does.) Its place is the target in that corner when there is one. */
static void item_icon_tap(void) {
    float x = 242, y = 14;
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].x0 >= 216 && g_tg[i].y0 <= 4 && g_tg[i].y1 <= 36) { x = tcx(&g_tg[i]); y = tcy(&g_tg[i]); break; }
    for (int i = 0; i < 4; i++) add(x, y, 1, 0);
    add(0, 0, 0, 0);
}
static int equipped_item(void) { u32 m = rd32(G_ITEM_MGR); return in_ram(m) ? (int)rd32(m) : -1; }
int assist_range_sight(float *x, float *y);
int assist_sea_aiming(float *x, float *y);
int assist_st_aim(float *x, float *y, int *path);
int assist_aim(float *x, float *y, int *path) { if (!g_game_ph) return assist_st_aim(x, y, path);
    if (assist_range_sight(x, y)) { *path = 0; return 1; }
    if (assist_sea_aiming(x, y)) { *path = 0; return 1; }
    if (!g_aim.on || g_aim.frames < (g_aim.item == 5 ? 1 : 12)) return 0;
    if (g_aim.flat) { *x = g_aim.sx; *y = g_aim.sy; *path = 1; return 1; }
    /* where the input saw it: in a fight drawn on both screens (Crayk's) the camera holds the other screen's view
     * by the time the picture is put together on every other frame, so a reticle projected then was a second one,
     * further off, flickering (playtest 2026-12-21) */
    if (!g_aim.seen) return 0;
    *x = g_aim.rx; *y = g_aim.ry;
    *path = g_aim.path;
    return 1;
}

/* the prompt above the target (for the compositor) */
static float g_prompt_x, g_prompt_y; static const char *g_prompt_verb; static int g_prompt_why;
int assist_st_prompt(float *x, float *y, const char **verb);
int assist_prompt(float *x, float *y, const char **verb) { if (!g_game_ph) return assist_st_prompt(x, y, verb);   /* (Spirit Tracks: assist_st.c) */
    if (!g_prompt_verb || !g_prompt_on) return 0;
    *x = g_prompt_x; *y = g_prompt_y; *verb = g_prompt_verb;
    return 1;
}

/* ------------------------------------------------------------------ sea
 * On the DS the ship sails along a route drawn on the chart (Go / Stop on the touch
 * screen), the cannon fires where the sea is tapped and the arrow button at the
 * bottom of the touch screen (128,182) jumps.
 * Here the stick steers in real time: the route is rewritten every frame as a short
 * line from the ship toward where the stick points (relative to the camera); with
 * the stick released the ship keeps its heading. The ship's route (ov015 bss
 * 0218EE9C -> +4 points, Vec3 q12, +8 end of the buffer, +0xC count, +0xE the point
 * being sailed to, -1 before Go) is the game's own, so the chart shows the line
 * and a route drawn on the chart takes over until the stick is used again.
 * The ship (gPlayerBase at sea): +0x14 position, +0x78 speed, +0x8C heading (0 = +z).
 * The camera orbits around the ship: the sea camera's controller (ov000 0209d504)
 * places the camera from the look-at point, a distance and two angles (+0x224
 * pitch, +0x226 yaw) and builds the view matrix from it; the yaw is offset while it
 * runs, so the game's culling and the touch mapping see the turned camera too. */
#define G_SEA_ROUTE RGN(0x0218EE9Cu, 0x0218EF1Cu, 0x0218CB9Cu, 0x02190390u)
static float g_sea_yaw;           /* camera orbit offset, radians */
int g_sea_cam_invert, g_sea_cam_speed = 100;   /* the settings menu */
int g_sea_aim_mode;   /* Settings > Controls > Cannon aim: 0 auto (the cannon picks the foe), 1 hold LB for a crosshair */
int g_keep_chart;                               /* settings: show the route chart on leaving port */
/* faster sailing (settings, percent): at sea the ship is the player, and its position
 * is gPlayerPos itself (the ship actor's own copy follows it). Each frame the player
 * sails, the game's own step is added again in part, so the ship covers more sea at
 * the same handling; big jumps (warps, docking) are left alone. */
int g_sail_speed = 100;
int g_cannon_game;   /* the cannon game is on (single.c shows its button) */
/* The Northwestern Sea's fog (issue #8): the passage through the strip on its west side is the game's
 * own test of the route sailed, and a ship sped up by sail_boost was always sent back to the start
 * at the strip's end, even on the right route (the same route at the DS speed got through). So that
 * strip is sailed at the DS speed. The fog actor ('FGGN') is only in that quadrant (it stays there
 * after the passage too); the strip is the box round rail 3 of Map/sea/map01.bin (x -120 .. -45,
 * z -82 .. 50), with a margin. */
static int sea_fog_up(void) {
    float x = q12(rd32(G_PLAYER_POS)), z = q12(rd32(G_PLAYER_POS + 8));
    if (x > -43.0f || z < -86.0f || z > 56.0f) return 0;
    u32 am = rd32(G_ACTOR_MGR);
    int n = in_ram(am) ? rd16(am) : 0; u32 tab = n ? rd32(am + 0x10) : 0;
    for (int i = 0; i < n && i < 512 && in_ram(tab); i++) {
        u32 a = rd32(tab + 4 * i);
        if (in_ram(a) && rd32(a + 4) == 0x4647474Eu && rd8(a + 0x118)) return 1;   /* 'FGGN' */
    }
    return 0;
}
static void sail_boost(int on) {
    static int have; static s32 px, pz;
    s32 x = (s32)rd32(G_PLAYER_POS), z = (s32)rd32(G_PLAYER_POS + 8);
    if (on && have && g_sail_speed > 100 && !sea_fog_up()) {
        s32 dx = x - px, dz = z - pz;
        if (dx > -4096 && dx < 4096 && dz > -4096 && dz < 4096 && (dx || dz)) {
            x += (s32)((int64_t)dx * (g_sail_speed - 100) / 100);
            z += (s32)((int64_t)dz * (g_sail_speed - 100) / 100);
            wr32(G_PLAYER_POS, (u32)x); wr32(G_PLAYER_POS + 8, (u32)z);
        }
    }
    px = x; pz = z; have = on;
}
static u32 g_sea_cam;             /* the sea camera, as its controller last ran */
static u64 g_sea_cam_frame;
static struct { int manual, stopped, idle; float lx, lz; } g_sea;
static int course_is(const char *name) {
    u32 mm = rd32(0x027E0E60), c = in_ram(mm) ? rd32(mm) : 0;
    if (!in_ram(c)) return 0;
    for (int i = 0; ; i++) { u8 ch = rd8(c + 0xC + i); if (ch != (u8)name[i]) return 0; if (!ch) return 1; if (i > 14) return 0; }
}
static int course_sea(void) {
    u32 mm = rd32(0x027E0E60), c = in_ram(mm) ? rd32(mm) : 0;
    if (!in_ram(c)) return 0;
    if (rd8(c + 0xC) == 's' && rd8(c + 0xD) == 'e' && rd8(c + 0xE) == 'a' && rd8(c + 0xF) == 0) return 1;
    /* the battle with the Ghost Ship at the end (boss_last2, a sea course: the ship is
     * sailed and its cannon fired as at sea) */
    static const char k_b2[] = "boss_last2";
    for (int i = 0; i < 11; i++) if (rd8(c + 0xC + i) != (u8)k_b2[i]) return 0;
    return 1;
}
/* The Temple of the Ocean King's sand timer: frames left at +0xB4 of a 0xC4-byte heap
 * object (UnkStruct_02035064's vtable 02057AE0 at its start; the heap block header
 * before it: 0x5544, size 0xC4); +0xB8 is the copy the map shows. Found by a scan of
 * main RAM when the course is dngn_main, then checked every frame. Returns 1 and the
 * frames left while one is there. */
static u32 g_tok_obj;
static int tok_ok(u32 o) {
    return in_ram(o) && rd32(o) == RGN(0x02057AE0u, 0x02057B28u, 0x020577F0u, 0x02058790u) && rd32(o - 0x10) == 0x5544 && rd32(o - 0xC) == 0xC4 &&
           rd32(o + 0xB4) <= 60u * 60 * 60 && rd32(o + 0xB8) <= 60u * 60 * 60;
}
int assist_tok_timer(u32 *left) { if (!g_game_ph) return 0;   /* Spirit Tracks: not yet */
    if (!course_is("dngn_main")) { g_tok_obj = 0; return 0; }
    if (g_tok_obj && !tok_ok(g_tok_obj)) g_tok_obj = 0;
    if (!g_tok_obj && g_frames % 20 == 0) {
        for (u32 a = 0x10; a + 0xC0 < MAIN_SIZE; a += 4) {
            u32 v; memcpy(&v, &g_main[a], 4);
            if (v != RGN(0x02057AE0u, 0x02057B28u, 0x020577F0u, 0x02058790u)) continue;
            if (tok_ok(0x02000000u + a)) { g_tok_obj = 0x02000000u + a; break; }
        }
    }
    if (!g_tok_obj) return 0;
    *left = rd32(g_tok_obj + 0xB8);
    return 1;
}
static u32 sea_ship(void) {
    if (!course_sea()) return 0;
    u32 s = rd32(0x027E0F90), vt = in_ram(s) ? rd32(s) : 0;
    return vt >= RGN(0x0211F5C0u, 0x0211F640u, 0x0211EAE0u, 0x02120660u) && vt < RGN(0x02190420u, 0x021904A0u, 0x0218E120u, 0x02191A00u) ? s : 0;   /* a class of the sea overlay */
}
static u32 sea_route(void) {
    u32 r = rd32(G_SEA_ROUTE);
    if (!in_ram(r)) return 0;
    u32 p = rd32(r + 4), e = rd32(r + 8);
    return in_ram(p) && e >= p + 24 && e - p < 0x10000 ? r : 0;
}
void f_ov000_0209d504_orig(Cpu *c), f_ov000_0209d564_orig(Cpu *c), hle_sea_camera_orig(Cpu *c);
/* The game never turns this camera by itself while sailing (+0x226 stays where the
 * sea was entered, 0x4000: looking west), so while the player steers, the yaw is
 * set here: behind the ship's heading (eased, g_sea_follow), plus the right
 * stick's orbit (g_sea_yaw). */
static float g_sea_follow; static int g_sea_follow_on;
/* The turned yaw stays in +0x226 after the update: the chart reads it for the view cone
 * round the ship (put back each frame, the cone kept pointing where the camera was when
 * the sea was entered). The game's own value is remembered (g_sea_game: what it was
 * before the port's first write, or whatever the game wrote since) and given back once
 * the port stops turning the camera. */
static u32 g_sea_cam_turned; static u16 g_sea_wrote, g_sea_game;
/* The game does turn it in the fight it stages at sea (the Massive Eye on the way to Goron
 * Island: the camera follows the creature round the stranded ship): while the creature and its
 * eyes are about, the camera is the game's. */
static int sea_boss(void) {
    static u64 at; static int seen;
    if (g_frames - at < 15 && at) return seen;
    at = g_frames; seen = 0;
    u32 am = rd32(G_ACTOR_MGR);
    if (!in_ram(am)) return 0;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    int body = 0, eyes = 0;   /* (the creature stays in the list after the fight: its eyes don't) */
    for (int i = 0; i < n && i < 512 && in_ram(tab); i++) {
        u32 a = rd32(tab + 4 * i);
        if (!in_ram(a) || !rd8(a + 0x118) || rd8(a + 7) != 'S' || rd8(a + 6) != 'B') continue;
        if (rd8(a + 5) == 'O' && rd8(a + 4) == 'S') body = 1;
        if (rd8(a + 5) == 'E' && rd8(a + 4) == 'Y') eyes = 1;
    }
    return seen = body && eyes;
}
int assist_sea_boss(void) { return g_game_ph && course_sea() && sea_boss(); }   /* (single.c: the sea legend shows the cannon alone) */
void hle_sea_camera(Cpu *c) {
    u32 ctl = c->r[0], cam = in_ram(ctl) ? rd32(ctl + 4) : 0;
    int yield = course_sea() && sea_boss();
    if (yield && in_ram(cam)) {   /* (when it is handed back, the follow eases from where the game left it) */
        g_sea_follow = (float)(u16)rd16(cam + 0x226) / 10430.378f; g_sea_follow_on = 1; g_sea_yaw = 0;
    }
    int on = in_ram(cam) && (g_sea_yaw != 0 || g_sea_follow_on) && course_sea() && !yield;
    if (on) {
        u16 cur = (u16)rd16(cam + 0x226);
        if (g_sea_cam_turned != cam || cur != g_sea_wrote) g_sea_game = cur;   /* (the game's own value) */
        float base = g_sea_follow_on ? g_sea_follow : (float)g_sea_game / 10430.378f;
        g_sea_wrote = (u16)(s32)lroundf((base + g_sea_yaw) * 10430.378f);
        wr16(cam + 0x226, g_sea_wrote);
        g_sea_cam_turned = cam;
    } else if (g_sea_cam_turned && cam == g_sea_cam_turned) {   /* (the same camera, still alive) */
        if ((u16)rd16(g_sea_cam_turned + 0x226) == g_sea_wrote) wr16(g_sea_cam_turned + 0x226, g_sea_game);
        g_sea_cam_turned = 0;
    } else g_sea_cam_turned = 0;
    RGN(f_ov000_0209d504_orig, f_ov000_0209d564_orig, hle_sea_camera_orig, hle_sea_camera_orig)(c);
    if (in_ram(cam) && (course_sea() || course_is("sea_minigame"))) { g_sea_cam = cam; g_sea_cam_frame = g_frames; }
}
/* THE FREE CAMERA (settings, off by default): on land the right stick (I J K L) turns
 * the camera round the point it looks at (by Link) and moves it between a lower,
 * closer view and a higher, farther one. The camera's update (ov000 02087040) runs
 * its active controller, which places the camera (+0x260), the look-at point
 * (+0x26c) and the matrix (+0x1c: columns right, up, back; the fourth row is the
 * position in camera space, -axisᵀ·pos). After it, the position is swung round the
 * look-at point and the matrix rebuilt the same way, so the game's own culling,
 * touch mapping (the stick's pen) and everything projected through this camera
 * follow. The player's angle is kept; in scenes (dialogue, cutscenes, the pause
 * screen, menus) it eases out to the game's view and back in afterwards. */
int g_free_cam;
static float g_fc_yaw, g_fc_h, g_fc_w;   /* orbit (radians), lower-closer -1 .. higher-farther 1, weight */
static int g_fc_ctrl = -1;               /* the camera's controller in play (+0x160) */
void f_ov000_02087040_orig(Cpu *c), f_ov000_020870a0_orig(Cpu *c), hle_camera_update_orig(Cpu *c);
/* WIDESCREEN CULLING: actors ask whether they are in view before drawing (and some
 * before moving): ov000 0207a168 -> 02088014, a sphere (Actor +0xa4: centre, radius)
 * against the camera's four side planes, kept in camera space at +0x10c as {nx, ny, nz,
 * d} x 4 (top, bottom, then the two sides; d 0, the planes pass through the eye). The
 * camera rebuilds them from the DS's 4:3 view each game frame (02087070, called through its
 * vtable right after its update, 0208dea4), so things in the widescreen picture's sides
 * counted as off screen and were skipped or popped in. After that the two side planes are
 * turned out to the wide picture's edges (tan of the half angle times its width / 256); top
 * and bottom stay. PH_NOWIDECULL=1 leaves the DS's. */
void f_ov000_02087070_orig(Cpu *c), f_ov000_020870d0_orig(Cpu *c), hle_camera_planes_orig(Cpu *c);
/* Link's shout for the shout key (playtest: shouting at a Pols Voice worked, but nothing said the press did something).
 * The spin attack's cry is sound 0x115, which the sword's code (ov005 02105ac4) plays through ov000 020d7ac0 (r0 the sound
 * object 020EEC3C, r1 the sound, r2 a position: Link's). Played from the game's own context, the camera hook below,
 * within a few frames of the press, so a press in a menu or a pause is dropped rather than heard later. */
static u64 g_shout_at;   /* the frame a shout was asked for, 0 none */
static void shout_frame(Cpu *c) {
    if (!g_shout_at) return;
    u64 at = g_shout_at; g_shout_at = 0;
    if (g_frames - at > 3 || !g_game_ph) return;
    u32 save[16]; memcpy(save, c->r, sizeof save);
    c->r[13] = (c->r[13] - 0x100) & ~7u; c->r[0] = RGN(0x020EEC3Cu, 0x020EEC9Cu, 0x020EE418u, 0x020EFC2Cu); c->r[1] = 0x115; c->r[2] = G_PLAYER_POS;
    rt_call(c, RGN(0x020D7AC0u, 0x020D7B20u, 0x020D72B8u, 0x020D8A08u));
    memcpy(c->r, save, sizeof save);
}
void hle_camera_planes(Cpu *c) {   /* (ov000 02087070, the camera's vfunc +0x20, run right after its update: recomp/hle.txt) */
    u32 cam = c->r[0];
    RGN(f_ov000_02087070_orig, f_ov000_020870d0_orig, hle_camera_planes_orig, hle_camera_planes_orig)(c);
    shout_frame(c);
    static int off = -1; if (off < 0) off = getenv("PH_NOWIDECULL") != NULL;
    int wide3d_ext(void); int ext = wide3d_ext();
    if (off || !g_game_ph || ext <= 0 || !in_ram(cam)) return;
    float k = (256.0f + 2.0f * ext) / 256.0f;
    for (int p = 0; p < 2; p++) {
        u32 a = cam + 0x10C + 16 * (2 + p);
        s32 nx = (s32)rd32(a), ny = (s32)rd32(a + 4), nz = (s32)rd32(a + 8);
        if (ny != 0 || nz >= 0 || nx == 0) return;   /* (not the layout known) */
        float t = (float)-nz / (float)abs(nx) * k, cs = 4096.0f / sqrtf(1.0f + t * t);
        wr32(a, (u32)(s32)lroundf(nx > 0 ? cs : -cs)); wr32(a + 8, (u32)(s32)lroundf(-t * cs));
    }
}
/* The bow's aim (playtest, 2026-12-20: "the camera to follow the targeting reticle so it makes it easier to aim"): while
 * the bow is drawn, the camera (its position and look-at point) slides toward the reticle, eased, so the reticle can go
 * past where the screen ended; after the shot it stays until the arrow is away (the tap was aimed through this camera),
 * then eases back. The shift goes on in the camera's update (hle_camera_update) and comes off at the next frame's start. */
static float g_pan_x, g_pan_z, g_pan_tx, g_pan_tz;   /* the offset now and the one it eases to (world units) */
static int g_pan_hold;                               /* frames the offset stays put after the shot */
static u32 g_pan_cam; static s32 g_pan_dx, g_pan_dz;   /* the shift left on the camera this frame (q12) */
static void aim_pan_shift(u32 cam, s32 dx, s32 dz) {
    wr32(cam + 0x260, rd32(cam + 0x260) + (u32)dx); wr32(cam + 0x268, rd32(cam + 0x268) + (u32)dz);
    wr32(cam + 0x26C, rd32(cam + 0x26C) + (u32)dx); wr32(cam + 0x274, rd32(cam + 0x274) + (u32)dz);
}
static u32 g_pan_left[4];   /* the four values as the update left them */
static void aim_pan_undo(void) {   /* at the frame's start, before the camera's controller: it eases from where the camera
                                    * was, so a shift left on was added again every frame and the view ran off (a value
                                    * something else has written since is left as it is) */
    static const u16 F[4] = {0x260, 0x268, 0x26C, 0x274};
    if (g_pan_cam && in_ram(g_pan_cam))
        for (int i = 0; i < 4; i++)
            if (rd32(g_pan_cam + F[i]) == g_pan_left[i]) wr32(g_pan_cam + F[i], g_pan_left[i] - (u32)(i & 1 ? g_pan_dz : g_pan_dx));
    g_pan_cam = 0; g_pan_dx = g_pan_dz = 0;
}
static void free_cam_apply(u32 cam);
void hle_camera_update(Cpu *c) {
    u32 cam = c->r[0];
    /* the camera's position and look-at moved before its update builds the view from them, and left on for the frame
     * (the game's drawing reads them again: shifted for the update alone, the map moved and the actors did not) */
    aim_pan_undo();   /* (a second update in a frame, after a shot: whatever wrote the camera between them wrote it unshifted) */
    if (in_ram(cam) && cam == camera() && (fabsf(g_pan_x) >= 0.003f || fabsf(g_pan_z) >= 0.003f)) {
        g_pan_cam = cam; g_pan_dx = (s32)lroundf(g_pan_x * 4096.0f); g_pan_dz = (s32)lroundf(g_pan_z * 4096.0f);
        aim_pan_shift(cam, g_pan_dx, g_pan_dz);
    }
    RGN(f_ov000_02087040_orig, f_ov000_020870a0_orig, hle_camera_update_orig, hle_camera_update_orig)(c);
    if (!in_ram(cam) || cam != camera()) return;
    free_cam_apply(cam);
    if (cam == g_pan_cam) { static const u16 F[4] = {0x260, 0x268, 0x26C, 0x274}; for (int i = 0; i < 4; i++) g_pan_left[i] = rd32(cam + F[i]); }
}
static void free_cam_apply(u32 cam) {
    if (g_fc_w < 0.002f) return;
    /* only the controller that ran in play (a scene that hands the camera to another,
     * a cutscene's, is left as the game frames it) */
    if (g_fc_ctrl >= 0 && rd32(cam + 0x160) != (u32)g_fc_ctrl) return;
    float p[3], l[3], d[3];
    for (int i = 0; i < 3; i++) { p[i] = q12(rd32(cam + 0x260 + 4 * i)); l[i] = q12(rd32(cam + 0x26C + 4 * i)); d[i] = p[i] - l[i]; }
    float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (n < 0.5f || d[1] <= 0.05f * n) return;   /* not a camera looking down at the field */
    const float D2R = 0.0174533f;
    float th0 = asinf(d[1] / n), psi0 = atan2f(d[0], d[2]), h = g_fc_h * g_fc_w;
    /* lower / closer goes ~13° down and to 78% of the distance (lower, the rooms' walls
     * fill the view: dungeons are built for the DS's angle); higher / farther up to
     * 30° more (80° at most) and 130% of it */
    float lo = fmaxf(th0 - 13 * D2R, fminf(th0, 28 * D2R)), hi = fmaxf(th0, fminf(80 * D2R, th0 + 30 * D2R));
    float th = h < 0 ? th0 + h * (th0 - lo) : th0 + h * (hi - th0);
    float nn = n * (1.0f + (h < 0 ? 0.22f : 0.3f) * h), psi = psi0 + g_fc_yaw * g_fc_w;
    float b[3] = {cosf(th) * sinf(psi), sinf(th), cosf(th) * cosf(psi)};          /* back */
    float r[3] = {b[2], 0, -b[0]}, rl = sqrtf(r[0] * r[0] + r[2] * r[2]);          /* right = up × back */
    if (rl < 1e-4f) return;
    r[0] /= rl; r[2] /= rl;
    float u[3] = {b[1] * r[2] - b[2] * r[1], b[2] * r[0] - b[0] * r[2], b[0] * r[1] - b[1] * r[0]};   /* up = back × right */
    for (int i = 0; i < 3; i++) p[i] = l[i] + b[i] * nn;
    const float *ax[3] = {r, u, b};
    for (int i = 0; i < 3; i++)        /* row i: (right[i], up[i], back[i]) */
        for (int j = 0; j < 3; j++) wr32(cam + 0x1C + 12 * i + 4 * j, (u32)(s32)lroundf(ax[j][i] * 4096.0f));
    for (int j = 0; j < 3; j++)        /* the position in camera space */
        wr32(cam + 0x1C + 36 + 4 * j, (u32)(s32)lroundf(-(ax[j][0] * p[0] + ax[j][1] * p[1] + ax[j][2] * p[2]) * 4096.0f));
    for (int i = 0; i < 3; i++) wr32(cam + 0x260 + 4 * i, (u32)(s32)lroundf(p[i] * 4096.0f));
}
static void free_cam_frame(const AssistInput *in, int live, int steer) {
    if (steer) { u32 cam = camera(); if (cam) g_fc_ctrl = (int)rd32(cam + 0x160); }
    if (steer) {
        g_fc_yaw -= in->cam_x * 0.045f;
        if (g_fc_yaw > 3.14159265f) g_fc_yaw -= 6.2831853f; else if (g_fc_yaw < -3.14159265f) g_fc_yaw += 6.2831853f;
        g_fc_h += in->cam_y * 0.025f;
        g_fc_h = g_fc_h < -1 ? -1 : g_fc_h > 1 ? 1 : g_fc_h;
    }
    float want = live ? 1.0f : 0.0f;
    g_fc_w += (want - g_fc_w) * 0.18f;
    if (!g_free_cam) g_fc_w = 0, g_fc_yaw = 0, g_fc_h = 0;
}
static int g_fc_live;
int assist_free_camera(void) { return g_fc_live; }
static int g_sea_view;   /* this frame: at sea, in the ship's view, sailing is ours */
int assist_sea_camera(void) { return g_sea_view; }
/* sailing slowly or stopped (the HUD spells its controls out then) */
int assist_sea_slow(void) { if (!g_game_ph) return 0;   /* Spirit Tracks: not yet */ u32 s = sea_ship(); return s && q12(rd32(s + 0x78)) < 0.03f; }
/* the camera's ground directions: forward and screen-right */
static int sea_cam_dirs(float *fx, float *fz, float *rx, float *rz) {
    u32 cam = g_sea_cam;
    /* (no sailing camera update for a while: the camera in use, by its position and look-at
     * point. After the Massive Eye's fight the game kept the fight's camera and the sailing
     * camera's update never ran again: the stick had no directions and the ship stood still) */
    if (!in_ram(cam) || g_frames - g_sea_cam_frame > 4) cam = camera();
    if (!in_ram(cam)) return 0;
    float x = q12(rd32(cam + 0x26C)) - q12(rd32(cam + 0x260)), z = q12(rd32(cam + 0x274)) - q12(rd32(cam + 0x268));
    float m = sqrtf(x * x + z * z);
    if (m < 1e-4f) return 0;
    *fx = x / m; *fz = z / m; *rx = -*fz; *rz = *fx;
    return 1;
}
/* a world point on the touch screen through the sea camera (its +0x1C matrix isn't
 * kept up to date at sea, so the basis comes from the position and look-at point) */
static int sea_project(float wx, float wy, float wz, float *sx, float *sy) {
    u32 cam = g_sea_cam;
    if (!in_ram(cam)) return 0;
    float t = tanf((float)(s16)rd16(cam + 4) * (6.2831853f / 65536.0f)), asp = q12(rd32(cam + 8));
    if (t <= 0.01f || asp <= 0.01f) return 0;
    float p[3] = {q12(rd32(cam + 0x260)), q12(rd32(cam + 0x264)), q12(rd32(cam + 0x268))};
    float f[3] = {q12(rd32(cam + 0x26C)) - p[0], q12(rd32(cam + 0x270)) - p[1], q12(rd32(cam + 0x274)) - p[2]};
    float fm = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (fm < 1e-4f) return 0;
    for (int i = 0; i < 3; i++) f[i] /= fm;
    float r[3] = {-f[2], 0, f[0]}, rm = sqrtf(r[0] * r[0] + r[2] * r[2]);   /* f x up */
    if (rm < 1e-4f) return 0;
    r[0] /= rm; r[2] /= rm;
    float u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
    float d[3] = {wx - p[0], wy - p[1], wz - p[2]};
    float vx = d[0] * r[0] + d[1] * r[1] + d[2] * r[2], vy = d[0] * u[0] + d[1] * u[1] + d[2] * u[2], vz = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
    if (vz < 0.05f) return 0;
    *sx = 128.0f * (1.0f + vx / vz / (asp * t));
    *sy = (1.0f - vy / vz / t) * (4096.0f / 42.0f);
    return 1;
}
/* the cannon: a tap on the enemy nearest the middle of the view (within 30 units),
 * else straight ahead. targets_only: just the cannon game's targets (SMTL / SMTS),
 * not its buoys */
int g_assist_rumble;   /* a pulse for the controller (frontend_sdl.c rumble_frame): strength 1..100, set by the cannon */
char g_cannon_dbg[96];   /* the last shot's target (harness "cannon") */
/* Is (x, y) on one of the touch screen's own sprites (Menu, Route, the sail panel, ...), within m
 * px? A cannon tap there presses that button instead (as Spirit Tracks' touch_sprite_at): in the
 * Massive Eye's fight an eye seen low on the left took the tap to Menu, the Menu bar came up and
 * the next presses opened the Collection. */
static int touch_obj_at(float x, float y, int m) {
    static const u8 k_w[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, k_h[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    int e = gpu_a_on_top() ? 1 : 0;   /* the touch screen's engine */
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
/* the Massive Eye's eyes move fast and a cannonball takes half a second to reach them: each
 * eye's velocity is kept (boss_track, every frame of the fight) so the cannon can aim where
 * the eye will be (measured: a ball covers about 0.135 units a frame) */
static struct { u32 a; float x, y, z, vx, vy, vz; u64 f; } g_eyes[8];
static void boss_track(void) {
    u32 am = rd32(G_ACTOR_MGR);
    if (!in_ram(am)) return;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    for (int i = 0; i < n && i < 512 && in_ram(tab); i++) {
        u32 a = rd32(tab + 4 * i);
        if (!in_ram(a) || !rd8(a + 0x118) || rd8(a + 7) != 'S' || rd8(a + 6) != 'B' || rd8(a + 5) != 'E' || rd8(a + 4) != 'Y') continue;
        float x = q12(rd32(a + 0x48)), y = q12(rd32(a + 0x4C)), z = q12(rd32(a + 0x50));
        int k, fr = -1;
        for (k = 0; k < 8 && g_eyes[k].a != a; k++) if (fr < 0 && (!g_eyes[k].a || g_frames - g_eyes[k].f > 30)) fr = k;
        if (k == 8) { if (fr < 0) continue; k = fr; g_eyes[k].a = a; g_eyes[k].f = 0; }
        if (g_eyes[k].f && g_frames > g_eyes[k].f && g_frames - g_eyes[k].f < 4) {
            float dt = (float)(g_frames - g_eyes[k].f), w = 0.3f;   /* (eased: the eyes wobble) */
            g_eyes[k].vx += ((x - g_eyes[k].x) / dt - g_eyes[k].vx) * w;
            g_eyes[k].vy += ((y - g_eyes[k].y) / dt - g_eyes[k].vy) * w;
            g_eyes[k].vz += ((z - g_eyes[k].z) / dt - g_eyes[k].vz) * w;
        } else g_eyes[k].vx = g_eyes[k].vy = g_eyes[k].vz = 0;
        g_eyes[k].x = x; g_eyes[k].y = y; g_eyes[k].z = z; g_eyes[k].f = g_frames;
    }
}
static void sea_cannon(float px, float pz, int targets_only) {
    g_assist_rumble = 45;
    float best = 1e9f, bx = 0, by = 0, sx, sy, fx, fz, rx, rz; u32 bt = 0; float bd = 0;
    int boss = sea_boss();
    u32 am = rd32(G_ACTOR_MGR);
    if (in_ram(am)) {
        int n = rd16(am); u32 tab = rd32(am + 0x10);
        for (int i = 0; i < n && i < 256 && in_ram(tab); i++) {
            u32 a = rd32(tab + 4 * i);
            if (!in_ram(a) || rd8(a + 0x12C) != 2 || !rd8(a + 0x118) || !rd8(a + 0x11A)) continue;
            if (targets_only && !(rd8(a + 7) == 'S' && rd8(a + 6) == 'M' && rd8(a + 5) == 'T')) continue;   /* FourCC, stored backwards */
            {   /* not foes, though the game files them with the enemies: seagulls, fishing spots, reefs and
                 * rocks, buoys, and shapes that never show (found with tools/harness/seacombat.py: the cannon
                 * spent whole fights on seagulls while a pirate ship closed in) */
                static const char skip[][5] = {"KMME", "GFIS", "BJFS", "LOND", "BUII", "STND", "CNBL"};   /* (CNBL: a cannonball in flight) */
                char cc[5] = {(char)rd8(a + 7), (char)rd8(a + 6), (char)rd8(a + 5), (char)rd8(a + 4), 0};
                int no = 0;
                for (unsigned k = 0; k < sizeof skip / sizeof skip[0]; k++) if (!memcmp(cc, skip[k], 4)) no = 1;
                if (no) continue;
            }
            float ax = q12(rd32(a + 0x48)), ay = q12(rd32(a + 0x4C)), az = q12(rd32(a + 0x50));
            float dd = sqrtf((ax - px) * (ax - px) + (az - pz) * (az - pz));
            int eye = rd8(a + 7) == 'S' && rd8(a + 6) == 'B' && rd8(a + 5) == 'E' && rd8(a + 4) == 'Y';
            if (boss && eye) {
                if (rd8(a + 0x170) >= 2) continue;   /* (an eye hit twice is closed) */
                for (int k = 0; k < 8; k++) if (g_eyes[k].a == a && g_frames - g_eyes[k].f < 4) {
                    float t = sqrtf(dd * dd + ay * ay) / 0.135f; if (t > 45) t = 45;
                    ax += g_eyes[k].vx * t; ay += g_eyes[k].vy * t; az += g_eyes[k].vz * t;
                }
            }
            /* (the Massive Eye's fight has a camera of its own that keeps its matrix up to date:
             * through the sailing camera's look-at basis the taps landed beside the eyes, 0 of
             * 278 shots hit) */
            if (dd > 30 || !(boss ? project(ax, ay + 0.1f, az, &sx, &sy) : sea_project(ax, ay + 0.1f, az, &sx, &sy)) || sx < 8 || sx > 248 || sy < 8 || sy > 176) continue;
            if (touch_obj_at(sx, sy, 2)) continue;
            float sc = fabsf(sx - 128) + dd * 2 - (boss && eye ? 40 : 0);   /* (in the Massive Eye's fight its eyes first) */
            if (sc < best) { best = sc; bx = sx; by = sy; bt = a; bd = dd; }
        }
    }
    if (best == 1e9f && sea_cam_dirs(&fx, &fz, &rx, &rz) && sea_project(px + fx * 6, 0, pz + fz * 6, &sx, &sy)) { bx = sx; by = sy; best = 0; }
    if (bt) snprintf(g_cannon_dbg, sizeof g_cannon_dbg, "%c%c%c%c %.1f %.0f %.0f", rd8(bt + 7), rd8(bt + 6), rd8(bt + 5), rd8(bt + 4), bd, bx, by);
    else snprintf(g_cannon_dbg, sizeof g_cannon_dbg, "ahead %.0f %.0f", bx, by);
    /* The Go / Stop panel stands at the touch screen's right edge (Go about (240,97), Stop (240,121)):
     * a foe seen behind it took the cannon's tap, which pressed Stop, and the ship stayed braked
     * (reported 2026-12-14). Aim just left of the panel instead; the shot goes the same way. */
    if (bx > 220 && by > 74 && by < 140) bx = 219;
    if (best < 1e9f) tap(fminf(fmaxf(bx, 4), 251), fminf(fmaxf(by, 4), 170));
}
static int g_sea_lock;   /* the camera is on a sea creature (sea_frame) */
/* Manual cannon aim (asked for 2026-12-22: "If LB is free, maybe we could use that as a Manual Firing mode which then
 * brings up the crosshairs while it's held. Otherwise the ship uses its auto aim"). With the setting on, the item bar
 * button held at sea (LB; the DS A key on the keyboard, which does nothing at sea) shows a crosshair on the view: the
 * left stick moves it (the ship keeps its heading meanwhile), the right stick still turns the camera, and Action fires
 * exactly there, as a tap on the DS's touch screen does: no help. Let go and Action picks the foe again. The crosshair
 * stays on the DS's own part of the picture (the game can't take a tap in the widescreen strips; turn the camera) and
 * is kept between holds. */
static struct { int on; float x, y; u64 f; } g_xh = {0, 128, 80, 0};
int assist_sea_aiming(float *x, float *y) {
    if (!g_xh.on || g_frames - g_xh.f > 1) return 0;
    if (x) *x = g_xh.x;
    if (y) *y = g_xh.y;
    return 1;
}
int assist_sea_project_dbg(float x, float y, float z, float *sx, float *sy) { return sea_project(x, y, z, sx, sy); }   /* (harness "sproj") */
static void sea_fire_at(float x, float y) {
    g_assist_rumble = 45;
    /* a touch-screen button under the crosshair (Go / Stop, Menu, Route, the jump arrow) would be pressed instead:
     * the shot goes just beside it, the nearer side */
    if (touch_obj_at(x, y, 1)) {
        int found = 0;
        for (int d = 2; d < 48 && !found; d += 2) {
            if (!touch_obj_at(x - d, y, 1) && x - d >= 4) { x -= d; found = 1; }
            else if (!touch_obj_at(x + d, y, 1) && x + d <= 251) { x += d; found = 1; }
        }
        if (!found) { snprintf(g_cannon_dbg, sizeof g_cannon_dbg, "manual blocked %.0f %.0f", x, y); return; }   /* (no shot rather than a press of the button) */
    }
    snprintf(g_cannon_dbg, sizeof g_cannon_dbg, "manual %.0f %.0f", x, y);
    tap(fminf(fmaxf(x, 4), 251), fminf(fmaxf(y, 4), 186));
}
static void sea_frame(const AssistInput *in_, const AssistInput *prev, u32 ship) {
    float px = q12(rd32(ship + 0x14)), pz = q12(rd32(ship + 0x1C));
    AssistInput aimin;
    const AssistInput *in = in_;
    { static int env = -1; if (env < 0) { const char *e = getenv("PH_CANNONAIM"); env = e ? atoi(e) : 0; if (e) g_sea_aim_mode = env ? 1 : 0; } }   /* (tests) */
    if (g_sea_aim_mode && in_->aim && !sea_boss()) {   /* (also while a shot's tap is still going: else the stick steered for those frames) */
        float wx = in_->walk_x, wy = in_->walk_y, m = sqrtf(wx * wx + wy * wy);
        if (!g_xh.on) g_xh.on = 1;
        if (m > 0.12f) {   /* (up to ~2 DS screen widths a second, gentle near the middle) */
            float sp = 0.8f + 7.2f * m * m;
            g_xh.x += wx / m * sp; g_xh.y += wy / m * sp;
        }
        g_xh.x = fminf(fmaxf(g_xh.x, 6), 250); g_xh.y = fminf(fmaxf(g_xh.y, 6), 178);
        g_xh.f = g_frames;
        aimin = *in_; aimin.walk_x = aimin.walk_y = 0; in = &aimin;   /* (the stick aims: the ship keeps its heading) */
    } else g_xh.on = 0;
    /* camera: the right stick turns it round the ship; once let go it drifts back
     * behind the ship while sailing */
    float cx = in->cam_x;
    if (g_sea_cam_invert) cx = -cx;
    if (fabsf(cx) > 0.15f) { g_sea_yaw -= cx * fabsf(cx) * 0.06f * g_sea_cam_speed / 100.0f; g_sea.idle = 0; }
    else if (++g_sea.idle > 90 && q12(rd32(ship + 0x78)) > 0.01f) g_sea_yaw *= 0.97f;
    {   /* the camera follows behind the ship (see hle_sea_camera) */
        float want = (float)rd16(ship + 0x8C) * (6.2831853f / 65536.0f) + 3.14159265f;
        /* a sea creature the ship has to sail round (the one off Molida that comes with the Sun Key, actor LOND: its
         * body is the one up out of the water): the camera looks past the ship at it, so the stick's left and right
         * circle it and the cannon has it in front. Following the ship's heading kept turning the view away from it
         * while sailing round it ("like I was fighting the camera", a playtest) */
        {   u32 am = rd32(G_ACTOR_MGR); float best = 900.0f, bx = 0, bz = 0; int got = 0;
            int n = in_ram(am) ? rd16(am) : 0; u32 tab = n ? rd32(am + 0x10) : 0;
            for (int i = 0; i < n && i < 512 && in_ram(tab); i++) {
                u32 a = rd32(tab + 4 * i);
                if (!in_ram(a) || !rd8(a + 0x118) || !rd8(a + 0x11A) || rd32(a + 4) != 0x4C4F4E44u) continue;   /* 'LOND' */
                if (q12(rd32(a + 0x4C)) < 0.8f) continue;   /* (the body stands up out of the sea) */
                float dx = q12(rd32(a + 0x48)) - px, dz = q12(rd32(a + 0x50)) - pz, d2 = dx * dx + dz * dz;
                if (d2 < best) { best = d2; bx = dx; bz = dz; got = 1; }
            }
            if (got && best > 1.0f) want = atan2f(bx, bz) + 3.14159265f;
            g_sea_lock = got;
        }
        if (!g_sea_follow_on) { g_sea_follow = want; g_sea_follow_on = 1; }
        float d = want - g_sea_follow;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        g_sea_follow += d * (g_sea_lock ? 0.12f : 0.06f);
        while (g_sea_follow > 6.2831853f) g_sea_follow -= 6.2831853f;
        while (g_sea_follow < 0) g_sea_follow += 6.2831853f;
    }
    while (g_sea_yaw > 3.14159265f) g_sea_yaw -= 6.2831853f;
    while (g_sea_yaw < -3.14159265f) g_sea_yaw += 6.2831853f;
    if (fabsf(g_sea_yaw) < 0.002f) g_sea_yaw = 0;
    u32 rt = sea_route();
    if (!rt) return;
    u32 P = rd32(rt + 4);
    /* a route drawn on the chart since our last write: it is followed until the stick moves */
    if (g_sea.manual && (rd16(rt + 0xC) != 2 || fabsf(q12(rd32(P + 12)) - g_sea.lx) > 0.01f || fabsf(q12(rd32(P + 20)) - g_sea.lz) > 0.01f))
        g_sea.manual = 0;
    float wx = in->walk_x, wy = in->walk_y, m = sqrtf(wx * wx + wy * wy), dx = 0, dz = 0;
    float fx, fz, rx, rz;
    /* the DS's own Stop (the panel's lower button; route +0x24 == 2, +0x1C 0) brakes the ship
     * whatever route is written, until its Go button is pressed: pressed with the mouse (or by
     * a cannon tap, before the aim kept off the panel) it counts as the player's stop */
    int braked = rd16(rt + 0x24) == 2;
    if (braked && g_sea.manual && m <= 0.3f && !(in->slash && !prev->slash)) { g_sea.manual = 0; g_sea.stopped = 1; }
    if (m > 0.3f && sea_cam_dirs(&fx, &fz, &rx, &rz)) {
        dx = fx * -wy + rx * wx; dz = fz * -wy + rz * wx;
        g_sea.manual = 1; g_sea.stopped = 0;
        /* from a standstill the ship only sets off along a route that starts roughly
         * ahead of it (pushed sideways or back it sat still): until it has some way on,
         * the route turns at most 0.5 rad from the bow toward the stick */
        if (q12(rd32(ship + 0x78)) < 0.02f) {
            float h = (float)rd16(ship + 0x8C) * (6.2831853f / 65536.0f), a = atan2f(dx, dz) - h;
            while (a > 3.14159265f) a -= 6.2831853f;
            while (a < -3.14159265f) a += 6.2831853f;
            /* Turned away further than that, the ship is turned on the spot toward the stick
             * (as the DS turns it to follow a route drawn behind it): pushed against a reef or
             * the sea's edge, the half turn alone kept it pressed there and it never set off
             * again. Pulled straight back, the turn keeps one side (the angle's sign flipped
             * from frame to frame and the ship stood still). */
            static float side;
            if (fabsf(a) > 0.5f) {
                if (fabsf(a) > 2.8f && side != 0) a = side * fabsf(a);
                side = a > 0 ? 1.0f : -1.0f;
                float step = a > 0 ? 0.035f : -0.035f;
                h += step;
                wr16(ship + 0x8C, (u16)(s32)lroundf(h * (65536.0f / 6.2831853f)));
                a -= step;
            } else side = 0;
            if (a > 0.5f) a = 0.5f;
            if (a < -0.5f) a = -0.5f;
            dx = sinf(h + a); dz = cosf(h + a);
        }
    } else if (g_sea.manual) {
        float h = (float)rd16(ship + 0x8C) * (6.2831853f / 65536.0f);
        dx = sinf(h); dz = cosf(h);
    }
    /* stop / go */
    if (in->slash && !prev->slash) {
        if (!braked && (g_sea.manual || (s16)rd16(rt + 0xE) >= 0)) {
            g_sea.manual = 0; g_sea.stopped = 1;
            wr16(rt + 0xC, 0); wr16(rt + 0xE, 0xFFFF);
        } else {
            float h = (float)rd16(ship + 0x8C) * (6.2831853f / 65536.0f);
            dx = sinf(h); dz = cosf(h); g_sea.manual = 1; g_sea.stopped = 0;
        }
    }
    /* sailing again (the stick, or Stop / Go) while braked: the DS's Go is pressed for them */
    if (g_sea.manual && braked && !g_nscript) {
        static u64 last;
        if (g_frames - last > 30) { last = g_frames; tap(240, 97); }
    }
    if (g_sea.manual) {
        float d = sqrtf(dx * dx + dz * dz);
        if (d < 1e-3f) return;
        dx /= d; dz /= d;
        g_sea.lx = px + dx * 12.0f; g_sea.lz = pz + dz * 12.0f;
        wr32(P + 0, (u32)(s32)lroundf(px * 4096)); wr32(P + 4, 0); wr32(P + 8, (u32)(s32)lroundf(pz * 4096));
        wr32(P + 12, (u32)(s32)lroundf(g_sea.lx * 4096)); wr32(P + 16, 0); wr32(P + 20, (u32)(s32)lroundf(g_sea.lz * 4096));
        g_sea.lx = q12(rd32(P + 12)); g_sea.lz = q12(rd32(P + 20));
        wr16(rt + 0xC, 2); wr16(rt + 0xE, 1);
    }
    if (g_nscript) return;
    if (in->action && !prev->action) {
        if (g_xh.on) sea_fire_at(g_xh.x, g_xh.y);
        else sea_cannon(px, pz, 0);
    } else if (in->roll && !prev->roll) {
        tap(128, 182);   /* jump: the arrow button at the bottom of the touch screen */
    }
}

/* ---------------------------------------------------------- name entry
 * The file screen's name keyboard (Latin tab) is a background: its keys are not
 * sprites, so their places are listed here (DS touch-screen centres, measured from
 * the screen). On the keyboard, typed characters are tapped on it (Shift first for
 * a capital, tracking Caps and Shift from every tap on them); on pads the keys join
 * the focus targets, so the stick / D-pad moves the ring over the keyboard. The
 * screen is recognised by its five tabs (33x19 at y 29) in the file-select mode. */
typedef struct { char c; s16 x, y, w; } NameKey;
#define NK_CAPS 1
#define NK_SHIFT 2
const NameKey k_name_keys[] = {   /* (Spirit Tracks' keyboard is the same: assist_st.c uses this table) */
    {'1', 16, 62, 18}, {'2', 36, 62, 18}, {'3', 56, 62, 18}, {'4', 76, 62, 18}, {'5', 96, 62, 18}, {'6', 116, 62, 18},
    {'7', 136, 62, 18}, {'8', 156, 62, 18}, {'9', 176, 62, 18}, {'0', 196, 62, 18}, {'-', 216, 62, 18}, {'=', 236, 62, 18},
    {'q', 26, 84, 18}, {'w', 46, 84, 18}, {'e', 66, 84, 18}, {'r', 86, 84, 18}, {'t', 106, 84, 18}, {'y', 126, 84, 18},
    {'u', 146, 84, 18}, {'i', 166, 84, 18}, {'o', 186, 84, 18}, {'p', 206, 84, 18}, {'\b', 231, 84, 26},
    {NK_CAPS, 16, 104, 18}, {'a', 36, 104, 18}, {'s', 56, 104, 18}, {'d', 76, 104, 18}, {'f', 96, 104, 18}, {'g', 116, 104, 18},
    {'h', 136, 104, 18}, {'j', 156, 104, 18}, {'k', 176, 104, 18}, {'l', 196, 104, 18},
    {NK_SHIFT, 19, 124, 24}, {'z', 46, 124, 18}, {'x', 66, 124, 18}, {'c', 86, 124, 18}, {'v', 106, 124, 18}, {'b', 126, 124, 18},
    {'n', 146, 124, 18}, {'m', 166, 124, 18}, {',', 186, 124, 18}, {'.', 206, 124, 18}, {'/', 226, 124, 18},
    {';', 56, 144, 18}, {'\'', 76, 144, 18}, {' ', 126, 144, 76}, {'[', 176, 144, 18}, {']', 196, 144, 18},
    {'\n', 190, 176, 0},   /* OK (already a target) */
};
#define N_NAME_KEYS ((int)(sizeof k_name_keys / sizeof k_name_keys[0]))
const int k_n_name_keys = N_NAME_KEYS;
static int g_name_on, g_caps, g_shift, g_name_steady;   /* steady: frames the keyboard has been up */
static int g_wfc_hidden; static Target g_wfc_rect;
static char g_typeq[64]; static int g_typen;
int assist_st_name_entry(void); void assist_st_type(int c);
int assist_name_entry(void) { return g_game_ph ? g_name_on : assist_st_name_entry(); }
void assist_type(int c) { { int clips_event(int, int); if (clips_event(1, c)) return; } if (!g_game_ph) { assist_st_type(c); return; } if (g_name_on && g_typen < (int)sizeof g_typeq) g_typeq[g_typen++] = (char)c; }
/* Japan's name keyboard has five tabs (32x32 sprites at y 29, x 10 / 60 / 110 / 160 / 210; the open one in palette 8):
 * kana, Latin (the USA keyboard's layout, k_name_keys), accented letters, symbols, faces; it opens on kana, and its
 * "Enter a name" is mainselect 11. The kana grid is a background like the Latin keys: its key centres (DS pixels,
 * measured from the screen, 2026-12-23) are below. The other releases' keyboards open on the Latin keys. */
static int name_tab(void) {
#if defined(PH_JP)
    const u8 *oam = &g_oam[gpu_a_on_top() ? 0x400 : 0];
    for (int i = 0; i < 128; i++) {
        const u8 *q = &oam[i * 8];
        if ((q[1] & 3) == 2 || q[0] != 29 || q[1] >> 6 || q[3] >> 6 != 2) continue;   /* (32x32 at y 29) */
        int x = (q[2] | q[3] << 8) & 0x1FF, pal = q[5] >> 4;
        if (pal == 8 && x >= 10 && x <= 210 && (x - 10) % 50 == 0) return (x - 10) / 50;
    }
    return -1;
#else
    return 1;
#endif
}
#if defined(PH_JP)
static const struct { s16 x, y, h; } k_kana_keys[] = {   /* a column of the grid at a time (あいうえお, かきくけこ, ...) */
#define KCOL(X) {X, 63, 18}, {X, 84, 18}, {X, 104, 18}, {X, 124, 18}, {X, 144, 18}
    KCOL(17), KCOL(40), KCOL(60), KCOL(80), KCOL(99), KCOL(119), KCOL(139), KCOL(159), KCOL(178), KCOL(198), KCOL(218),
#undef KCOL
    {237, 63, 18}, {237, 94, 38}, {237, 134, 38},   /* ー, the back arrow, SPACE */
};
#endif
static int name_screen(void) {
    if (rd32(G_GAME) != 3) return 0;
    int tabs = 0;
    for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 == 29 && g_tg[i].y1 == 47 && g_tg[i].x1 - g_tg[i].x0 == 32) tabs++;
    /* and the message is "Enter a name." (mainselect 12), not "Is this name OK?" (38),
     * which keeps the same sprites up */
    u32 mp = msg_proc(); const char *f = NULL;
    int m = mp ? dialogue_message_at(rd32(mp + 0x12C), &f) : -1;
    return tabs >= 4 && m == RGN(12, 12, 11, 12) && f && !strcmp(f, "mainselect");
}
/* The postman's signature panel (a letter to sign for: Jolene's, and every letter he brings). His request
 * (field 24) stays up while the panel shows the signature pad and two buttons along the bottom, OK on the left and
 * Rewrite on the right, so the game counts as talking and the touch screen's mode stays the field's (1): Action
 * tapped the text box, which does nothing here, and buttons alone could never get past it (only a click on OK).
 * While it is up the focus ring works on the panel and starts on OK. Returns OK's target, or -1. */
static int sign_buttons(int *ok, int *rw) {   /* the panel is up: 1, with OK's and Rewrite's targets (-1 if not shown) */
    *ok = *rw = -1;
    u32 mp = msg_proc(); const char *f = NULL;
    int m = mp ? dialogue_message_at(rd32(mp + 0x12C), &f) : -1;
    if (m != 24 || !f || strcmp(f, "field")) return 0;
    for (int i = 0; i < g_ntg; i++) {
        const Target *t = &g_tg[i]; int w = t->x1 - t->x0, h = t->y1 - t->y0;
        if (t->y0 < 150 || w < 70 || w > 120 || h < 20 || h > 40) continue;
        if (t->x1 <= 128) *ok = i; else if (t->x0 >= 128) *rw = i;
    }
    return *rw >= 0;
}
static int sign_panel(void) { int ok, rw; return sign_buttons(&ok, &rw) ? ok : -1; }
/* An empty pad (the first letter of a new game, or after Rewrite) shows Rewrite alone: OK comes back once something
 * is drawn. The map's pen draws there (draw kind 5): the stick moves it inside the pad, Action held draws, Spin
 * makes straight lines, and roll goes back to the buttons once there is something to send. */
static const NameKey *name_key_at(int x, int y) {
    for (int i = 0; i < N_NAME_KEYS; i++) {
        const NameKey *k = &k_name_keys[i];
        if (k->w && abs(x - k->x) <= k->w / 2 && abs(y - k->y) <= 9) return k;
    }
    return NULL;
}
static const NameKey *name_key(char c) {
    for (int i = 0; i < N_NAME_KEYS; i++) if (k_name_keys[i].c == c) return &k_name_keys[i];
    return NULL;
}
/* the keys as focus targets (the tabs, name field and OK / Cancel are found already) */
static void name_targets(void) {
    int tab = name_tab();
#if defined(PH_JP)
    if (tab == 0) {   /* the kana grid */
        for (int i = 0; i < (int)(sizeof k_kana_keys / sizeof k_kana_keys[0]) && g_ntg < MAX_TG; i++)
            g_tg[g_ntg++] = (Target){(s16)(k_kana_keys[i].x - 9), (s16)(k_kana_keys[i].y - k_kana_keys[i].h / 2),
                                     (s16)(k_kana_keys[i].x + 9), (s16)(k_kana_keys[i].y + k_kana_keys[i].h / 2), 0};
        return;
    }
#endif
    if (tab != 1) return;   /* (Japan's other tabs: their keys aren't listed; the tabs, OK and the mouse still work) */
    for (int i = 0; i < N_NAME_KEYS && g_ntg < MAX_TG; i++) {
        const NameKey *k = &k_name_keys[i];
        if (!k->w) continue;
        g_tg[g_ntg++] = (Target){(s16)(k->x - k->w / 2), (s16)(k->y - 9), (s16)(k->x + k->w / 2), (s16)(k->y + 9), 0};
    }
}
/* a key: 4 frames down, 4 up (quicker taps are sometimes missed) */
static void key_tap(float x, float y) { pen_up_first(); for (int i = 0; i < 4; i++) add(x, y, 1, 0); for (int i = 0; i < 4; i++) add(x, y, 0, 0); }
static void name_backspace(void) { const NameKey *k = name_key('\b'); if (k) key_tap(k->x, k->y); }
/* one typed character: its taps (Shift first when the case needs it) */
static void name_type(char c) {
    if (c == '\b' || c == '\n') { const NameKey *k = name_key(c); key_tap(k->x, k->y); return; }
    int upper = c >= 'A' && c <= 'Z';
    char lc = upper ? (char)(c - 'A' + 'a') : c;
    const NameKey *k = name_key(lc);
    if (!k) return;   /* not on this keyboard */
    int letter = lc >= 'a' && lc <= 'z';
    if (letter && upper != (g_caps ^ g_shift)) { const NameKey *sh = name_key(NK_SHIFT); key_tap(sh->x, sh->y); }
    else if (!letter && g_shift) { const NameKey *sh = name_key(NK_SHIFT); key_tap(sh->x, sh->y); }
    key_tap(k->x, k->y);
}

/* ------------------------------------------------------------ DS gimmicks
 * Kept as gimmicks rather than reduced to one button:
 *  - shouting / blowing into the microphone: after a message that asks for it (a
 *    dialogue rule that names the mic button), the action button is the voice for
 *    a while: every press is a burst, so a loud, steady shout means mashing it. The
 *    blow button still blows at full strength while held.
 *  - closing the DS (pressing a chart against a crest): after a message about the
 *    lid, a prompt shows while the map is up; holding the fold buttons closes the
 *    "lid" and the compositor folds the picture shut. */
static struct { int frames, last_a, level, left; float energy; } g_mic;
static int g_lid_hint;
static int mic_value(const AssistInput *in) {
    if (in->blow || g_act_blow) return 1;
    /* a steady mash is a full voice: full-scale noise, which the breath detector also
     * hears as blowing (the dusty chart asks for a breath and says "mash"; at the
     * graded levels the peak stays under the 126 of 127 the detector needs) */
    if (g_mic.level >= 150) return 1;
    return g_mic.level > 6 ? g_mic.level : 0;
}
void assist_force_gimmick(int k) {
    g_mic.frames = k == 1 ? 1200 : 0; g_mic.left = 0;
    g_lid_hint = k == 2 ? 3600 : 0;
}
/* RUB! sword clashes. Jolene (on her ship; ov027 actor PRLD) and Bellum on the Ghost Ship's deck (ov039, GOCT) each have a
 * clash state (Jolene: state 15, Bellum: 9; the state is the record's +0x130, read by their update through their state
 * tables, ov027 02178D80 / ov039 0x2186304 + 25 entries). Its tick asks PlayerControl::IsTouchingFast (USA ov000 020b12ec)
 * every frame and counts the frames it answers yes down from 30 (Jolene +0x490, Bellum +0x184); 120 frames (Bellum 150)
 * without and Link loses the clash. On the DS the player rubs the stylus fast. Here mashing Action, slash or roll rubs:
 * the pen goes down and sweeps a slanted stroke back and forth (a level sweep isn't read as fast: the facts from the
 * Phantom Tracks port; the counting read in the game's code) while the presses keep coming (20 frames each). */
static u32 g_rub_actor; static int g_rub_off;
static u32 clash_actor(int *cnt_off) {
    static const struct { u32 cc, st; int cnt; } k[] = {{0x50524C44u /* PRLD */, 15, 0x490}, {0x474F4354u /* GOCT */, 9, 0x184}};
    u32 am = rd32(G_ACTOR_MGR), tab = in_ram(am) ? rd32(am + 0x10) : 0;
    if (!in_ram(tab)) return 0;
    int n = rd16(am); if (n > 256) n = 256;
    for (int i = 0; i < n; i++) {
        u32 a = rd32(tab + 4 * (u32)i);
        if (!in_ram(a) || !rd8(a + 0x118)) continue;
        u32 cc = rd32(a + 4);
        for (int j = 0; j < 2; j++) if (cc == k[j].cc && rd32(a + 0x130) == k[j].st) { *cnt_off = k[j].cnt; return a; }
    }
    return 0;
}
static int rub_frame(const AssistInput *in, const AssistInput *prev, int *touch, int *tx, int *ty, int field) {
    static u64 last_press; static int ph;
    g_rub_actor = g_game_ph && field && !*touch ? clash_actor(&g_rub_off) : 0;
    if (getenv("PH_RUBLOG") && g_frames % 20 == 0) fprintf(stderr, "[rub] f%llu actor %08x off %x\n", (unsigned long long)g_frames, g_rub_actor, g_rub_off);
    if (!g_rub_actor) { ph = 0; return 0; }
    if ((in->action && !prev->action) || (in->slash && !prev->slash) || (in->roll && !prev->roll) || (in->spin && !prev->spin)) last_press = g_frames;
    if (g_frames - last_press > 20) { ph = 0; return 1; }   /* (the pen up until the mash: the clash takes no other input) */
    int k = ph++ % 8;   /* a stroke of 4 frames each way (two of the game's ticks), slanted down and right */
    float t = k < 4 ? k / 4.0f : (8 - k) / 4.0f;
    *touch = 1; *tx = 92 + (int)(t * 72); *ty = 66 + (int)(t * 52);
    return 1;
}
/* for the compositor: 1 = "mash to shout" (level 0..1), 2 = "fold to press the chart", 3 = "mash to rub" (the clash won 0..1) */
int assist_gimmick(float *level) { if (!g_game_ph) return 0;   /* Spirit Tracks: not yet */
    if (getenv("PH_FORCERUB")) { *level = 0.4f; return 3; }   /* (tests: the hint's look) */
    if (g_rub_actor) { int c = (int)rd32(g_rub_actor + (u32)g_rub_off); *level = c >= 30 ? 0 : c <= 0 ? 1 : 1 - c / 30.0f; return 3; }
    if (g_mic.frames > 0) { *level = g_mic.level / 255.0f; return 1; }
    if (g_lid_hint > 0) { *level = 0; return 2; }
    return 0;
}
u64 g_mic_read_frame;
int g_salvage, g_fishing;   /* the Salvage Arm is out / fishing (single.c shows the controls) */   /* the last frame the game sampled the microphone (arm7.c) */
static void gimmick_frame(AssistInput *in, int talking, int touch_2d) {
    u32 mp = msg_proc();
    const char *f = NULL;
    int m = mp && talking ? dialogue_message_at(rd32(mp + 0x12C), &f) : -1;
    /* "shout": armed by a message that asks for the voice; lasts until the game answers
     * (another message), Link walks off, or 20 s pass */
    int mic_msg = m >= 0 && dialogue_rule_mentions(f, m, "mic");
    if (mic_msg) { g_mic.frames = 1200; g_mic.left = 0; }
    else if (talking && g_mic.left) g_mic.frames = 0;
    if (!talking) {
        g_mic.left = 1;
        if (g_mic.frames > 0) g_mic.frames--;
        if (fabsf(in->walk_x) > 0.4f || fabsf(in->walk_y) > 0.4f || in->roll) g_mic.frames = 0;
    }
    if (m >= 0 && dialogue_rule_mentions(f, m, "lid")) g_lid_hint = 3600;
    if (g_lid_hint > 0) g_lid_hint--;
    {   /* the sun crest on the Temple of the Ocean King's tablet (B8, map object 143): touched, the tablet's close-up
         * (touch mode 55) offers the Sea Chart; with the Southwestern chart open (modes 44, then 4) closing the lid
         * presses the crest onto it. Ciela's hint (kaitei 107, with the lid rule) may never have come up, so nothing
         * said that the lid keys do it (reported): from the close-up until the chart is put away the prompt shows */
        static int tablet, field_n;
        u32 ui = rd32(0x027E077C);
        if (ui == 55 && course_is("dngn_main")) tablet = 1;
        field_n = ui == 1 ? field_n + 1 : 0;   /* (the chart opens through modes 44, 45, 3, 4: back in the field for a while ends it) */
        if (field_n > 30 || !course_is("dngn_main")) tablet = 0;
        if (tablet && (ui == 55 || ui == 44 || ui == 4) && g_lid_hint < 2) g_lid_hint = 2;
    }
    (void)touch_2d;   /* the prompt shows only with the map up (single.c) */
    int a = in->action;
    if (g_mic.frames > 0 && !(talking && msg_waiting())) {
        if (a && !g_mic.last_a) g_mic.energy = fminf(g_mic.energy + 1.0f, 5.0f);
        in->action = 0;   /* the voice, not an action */
    }
    g_mic.last_a = a;
    g_mic.energy *= 0.95f;
    float lv = fminf(g_mic.energy / 3.0f, 1.0f);
    g_mic.level = (int)(lv * 255);
    if (g_mic.frames <= 0) g_mic.energy = 0, g_mic.level = 0;
}

/* BELLUM'S HOURGLASS (boss_last1, and Bellumbeck in boss_last3): with a Phantom Sphere the game shows an hourglass
 * icon at the bottom of the touch screen; touched, it waits for a figure eight drawn
 * on the screen, and time stops. Here the Map button (D-pad down / Z) while the icon
 * shows touches it and draws the eight at once; touching it with the mouse or pointer
 * draws the eight too. The icon: a sprite group in the bottom band of the touch
 * screen away from the Menu / Items corners. */
static int g_hg_on, g_hg_phase, g_hg_wait;
static Target g_hg_box;
int assist_hourglass(float *x, float *y0) { if (!g_game_ph) return 0;   /* Spirit Tracks: not yet */
    if (!g_hg_on || g_hg_phase) return 0;
    *x = tcx(&g_hg_box); *y0 = g_hg_box.y0;
    return 1;
}
/* the eight (measured on Bellumbeck: 21 of 21 stopped time): inside the frame the game
 * draws (corners at 16,34 and 239,159; a stroke that leaves it is not read), one stroke
 * from the top over 48 frames: down the left, through the middle, round the bottom,
 * back up */
static void figure_eight(void) {
    pen_up_first();
    for (int i = 0; i <= 48; i++) {
        float t = i / 48.0f * 6.2831853f + 1.5707963f;
        add(128 + 40 * sinf(2 * t), 96 - 50 * sinf(t), 1, 0);
    }
    add(128, 46, 0, 0); add(128, 46, 0, 0);
}
/* the drawing frame is up: its four 32x32 corners on the touch screen */
static int eight_frame_up(void) {
    int n = 0;
    for (int i = 0; i < g_ntg; i++) {
        const Target *t = &g_tg[i];
        if (t->x1 - t->x0 >= 24 && t->x1 - t->x0 <= 36 && t->y1 - t->y0 >= 24 && t->y1 - t->y0 <= 36 && (t->x0 <= 24 || t->x1 >= 232) && t->y0 < 170) n++;
    }
    return n >= 4;
}
static int course_is(const char *name);
static int hourglass_frame(u16 *keys, int *touch, int *tx, int *ty, int field, int talking) {
    static int prev_down;
    int down = !(*keys & 0x80);
    g_hg_on = 0;
    if (!g_single || !(course_is("boss_last1") || course_is("boss_last3"))) { g_hg_phase = 0; prev_down = down; return 0; }
    if (field && !talking) {
        int best = -1;
        for (int i = 0; i < g_ntg; i++) {
            const Target *t = &g_tg[i];
            int w = t->x1 - t->x0, h = t->y1 - t->y0; float cx = tcx(t);
            if (t->y1 < 150 || cx < 64 || cx > 192 || w < 8 || w > 48 || h < 8 || h > 48) continue;
            if (best < 0 || t->y1 > g_tg[best].y1) best = i;
        }
        if (best >= 0) {
            /* usable: its 32x32 hourglass sprite in its own colours (palette 0); with no
             * sphere left the game greys it (palette 1). And no message up meanwhile. */
            int e = gpu_a_on_top() ? 1 : 0, ready = 0;
            const u8 *oam = &g_oam[e ? 0x400 : 0];
            for (int i = 0; i < 128; i++) {
                u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8), a2 = (u16)(oam[i * 8 + 4] | oam[i * 8 + 5] << 8);
                if ((a0 & 0x300) == 0x200 || (a0 >> 14) != 0 || (a1 >> 14) != 2) continue;
                int x = a1 & 0x1FF, y = a0 & 0xFF;
                if (x + 16 < g_tg[best].x0 || x + 16 > g_tg[best].x1 || y + 16 < g_tg[best].y0 - 4 || y + 16 > g_tg[best].y1 + 8) continue;
                if ((a2 >> 12) == 0) ready = 1;
            }
            u32 mp = msg_proc(); const char *f = NULL;
            int msg_up = mp && dialogue_message_at(rd32(mp + 0x12C), &f) >= 0;
            if (ready && !msg_up) { g_hg_on = 1; g_hg_box = g_tg[best]; }
        }
    }
    { static int lg = -1; if (lg < 0) lg = getenv("PH_HGLOG") != NULL;
      if (lg && (down || g_hg_phase)) fprintf(stderr, "[hg] f%llu on %d down %d prev %d phase %d script %d/%d touch %d\n", (unsigned long long)g_frames, g_hg_on, down, prev_down, g_hg_phase, g_pos, g_nscript, *touch); }
    if (g_hg_on && down) *keys |= 0x80;   /* (the button isn't the map here) */
    if (!g_hg_phase && g_hg_on) {
        if (down && !prev_down && !g_nscript) { script_clear(); tap(tcx(&g_hg_box), tcy(&g_hg_box)); g_hg_phase = 1; g_hg_wait = 0; }
        else if (*touch && !g_nscript && *tx >= g_hg_box.x0 - 4 && *tx <= g_hg_box.x1 + 4 && *ty >= g_hg_box.y0 - 4 && *ty <= g_hg_box.y1 + 4) { g_hg_phase = 1; g_hg_wait = 0; }
    }
    static int tries;
    if (g_hg_phase == 1 && g_pos >= g_nscript && !*touch) {   /* touched and let go: the eight once the frame is up */
        if (++g_hg_wait >= 30) { script_clear(); figure_eight(); g_hg_phase = 2; g_hg_wait = 0; tries++; }
    } else if (g_hg_phase == 2 && g_pos >= g_nscript) {
        ++g_hg_wait;
        if (g_hg_wait == 30 && eight_frame_up() && tries < 8) { g_hg_phase = 1; g_hg_wait = 0; }   /* not read (early in a fight the game can ignore it): again */
        else if (g_hg_wait >= 120) { g_hg_phase = 0; tries = 0; }   /* (then a pause before the next) */
    }
    if (!g_hg_phase) tries = 0;
    prev_down = down;
    /* its own taps and strokes are played here, one step every frame (the rest of
     * the frame's logic would let other branches skip frames and break the stroke) */
    if (g_hg_phase && g_pos < g_nscript && !*touch) {
        Step st = g_script[g_pos++];
        if (st.touch) { *touch = 1; *tx = st.x; *ty = st.y; }
        return 1;
    }
    return 0;
}


/* THE SHOOTING RANGE (Molida Island, Romanos: brave 77/81): 70 seconds of cut-outs
 * sliding along the stage, ghosts (actor HGTM, 10 points, more in a row) and girls
 * (RGTM, -50). On the DS the stage is on the upper screen and Link on the lower one;
 * a tap on the touch screen fires an arrow in that direction. Here the stick moves a
 * sight along the stage, the sight settles on a ghost near it, Action (or the item
 * button) fires. The mouse still fires where it clicks. */
#define T_HGTM ('H' | 'G' << 8 | 'T' << 16 | 'M' << 24)
#define T_RGTM ('R' | 'G' << 8 | 'T' << 16 | 'M' << 24)
int g_range, g_range_warn;   /* the game is on (single.c: the legend); a girl in the line of fire */
static struct { float x, z, dx, dz; int have, ready; u32 lock; float lx, lz, vx, vz; } g_rs;
float g_range_lead = -1; int g_range_hold = 5;
int assist_range_text(char *b, int n) { return snprintf(b, n, "%d %.2f %.2f %08x %.3f %.3f", g_range, g_rs.x, g_rs.z, g_rs.lock, g_rs.vx, g_rs.vz); }
int assist_range_sight(float *x, float *y) {
    if (!g_range || !g_rs.ready) return 0;
    return project(g_rs.dx, 0.6f, g_rs.dz, x, y);
}
static int range_frame(const AssistInput *in, const AssistInput *prev, int *touch, int *tx, int *ty, int field, int talking) {
    g_range = 0;
    if (!field || !course_is("isle_pluck")) { g_rs.have = g_rs.ready = 0; return 0; }
    u32 am = rd32(G_ACTOR_MGR);
    if (!in_ram(am)) return 0;
    int n = rd16(am); u32 tab = rd32(am + 0x10);
    if (!in_ram(tab) || n <= 0 || n > 512) return 0;
    float px, pz; player_pos(&px, &pz);
    int cut = 0, live = 0; float zsum = 0;
    u32 ghost[24]; float gx[24], gz[24]; int girl[24], ng = 0;
    for (int i = 0; i < n; i++) {
        u32 a = rd32(tab + 4 * i), t;
        if (!in_ram(a) || ((t = rd32(a + 4)) != T_HGTM && t != T_RGTM)) continue;
        cut++;
        float x = q12(rd32(a + 0x48)), z = q12(rd32(a + 0x50));
        if (fabsf(x - px) > 30 || !rd8(a + 0x118) || !rd8(a + 0x11A)) continue;   /* (waiting off the stage) */
        live++; zsum += z;
        /* +0x204 its state: 1 sliding in edge-on, 2 turning to face, 3 standing, 4
         * sliding facing, 5/6 turning away and leaving, 9 hit; +0x78 its turn (0 facing) */
        u32 stt = rd32(a + 0x204); s16 rot = (s16)rd16(a + 0x78);
        int open = stt == 3 || stt == 4 || (stt == 2 && rot > -0x1800 && rot < 0x1800);
        if (!open) continue;
        if (ng < 24) { ghost[ng] = a; gx[ng] = x; gz[ng] = z; girl[ng] = t == T_RGTM; ng++; }
    }
    if (!cut || talking) { g_rs.have = g_rs.ready = 0; return 0; }
    g_range = 1;
    if (g_range_lead < 0) { const char *e = getenv("PH_RANGELEAD"); g_range_lead = e ? (float)atof(e) : 0.0f; }
    if (!g_rs.have) { g_rs.have = 1; g_rs.x = px; g_rs.z = pz - 10.0f; g_rs.lock = 0; }
    if (live) g_rs.z += (zsum / live - g_rs.z) * 0.2f;   /* the sight runs along the stage */
    /* the stick moves it; the angle from Link is what counts */
    float sx = in->walk_x;
    if (fabsf(sx) > 0.15f) g_rs.x += sx * 0.16f;
    if (g_rs.x < px - 7) g_rs.x = px - 7; if (g_rs.x > px + 7) g_rs.x = px + 7;
    /* it settles on the ghost nearest its line from Link */
    float sa = atan2f(g_rs.x - px, pz - g_rs.z);
    int best = -1; float bd = 0.11f;
    for (int i = 0; i < ng; i++) {
        if (girl[i]) continue;
        float d = fabsf(atan2f(gx[i] - px, pz - gz[i]) - sa);
        if (ghost[i] == g_rs.lock) d *= 0.6f;   /* (keeps the one it is on) */
        if (d < bd) { bd = d; best = i; }
    }
    float ax = g_rs.x, az = g_rs.z;
    if (best >= 0) {
        if (ghost[best] != g_rs.lock) { g_rs.lock = ghost[best]; g_rs.vx = g_rs.vz = 0; }
        else { g_rs.vx += (gx[best] - g_rs.lx - g_rs.vx) * 0.3f; g_rs.vz += (gz[best] - g_rs.lz - g_rs.vz) * 0.3f; }
        g_rs.lx = gx[best]; g_rs.lz = gz[best];
        ax = gx[best]; az = gz[best];
    } else g_rs.lock = 0;
    /* a girl standing in the line of fire, nearer than the sight: the sight turns red */
    g_range_warn = 0;
    {   float aa = atan2f(ax - px, pz - az), ad = hypotf(ax - px, pz - az);
        for (int i = 0; i < ng; i++)
            if (girl[i] && fabsf(atan2f(gx[i] - px, pz - gz[i]) - aa) < 0.07f && hypotf(gx[i] - px, pz - gz[i]) < ad + 0.5f) g_range_warn = 1; }
    if (!g_rs.ready) { g_rs.dx = ax; g_rs.dz = az; g_rs.ready = 1; }
    g_rs.dx += (ax - g_rs.dx) * 0.45f; g_rs.dz += (az - g_rs.dz) * 0.45f;   /* (drawn: eased) */
    /* fire: a short tap on the line from Link toward the sight (ahead of a moving ghost) */
    if (((in->action && !prev->action) || (in->item && !prev->item)) && !*touch && g_pos >= g_nscript) {
        float fx = ax, fz = az;
        /* the arrow lands about 12 frames after the tap with the bow already up, 33
         * when Link still has to raise it (measured on moving ghosts: hits from 20 to 40) */
        static u64 last_fire;
        float lead = g_range_lead >= 0 && getenv("PH_RANGELEAD") ? g_range_lead : (g_frames - last_fire > 45 ? 28.0f : 13.0f);
        last_fire = g_frames;
        if (best >= 0) { fx += g_rs.vx * lead; fz += g_rs.vz * lead; }
        float lx, ly, qx, qy;
        if (project(px, q12(rd32(G_PLAYER_POS + 4)), pz, &lx, &ly) && project(fx, 0, fz, &qx, &qy) && ly - qy > 4) {
            float k = (ly - 20.0f) / (ly - qy);
            if (k > 1) k = 1;
            float x = lx + (qx - lx) * k, y = ly + (qy - ly) * k;
            if (x < 1) x = 1; if (x > 254) x = 254;
            script_clear(); pen_up_first();
            for (int i = 0; i < g_range_hold; i++) add(x, y, 1, 0);
            add(x, y, 0, 0); add(x, y, 0, 0);
            if (getenv("PH_RANGELOG")) fprintf(stderr, "[range] f%llu fire %.1f %.1f (link %.1f %.1f, aim %.2f %.2f, lock %08x)\n", (unsigned long long)g_frames, x, y, lx, ly, fx, fz, g_rs.lock);
        }
    }
    if (g_pos < g_nscript && !*touch) {
        Step st = g_script[g_pos++];
        if (st.touch) { *touch = 1; *tx = st.x; *ty = st.y; }
    }
    return 1;
}

/* ------------------------------------------------------------- switching character
 * Goron Temple (and Dongorongo's fight): once Gongoron has joined, the touch screen shows a
 * round button at the top centre (Link's or Gongoron's face in a ring, DS pixels 112..143 x
 * 0..31: 32x16 sprites at x 112, y 0 and 16). Tapping it hands control to the other one; the
 * game decides whether that is allowed right now (func_ov023_02177fb8) and plays the hand-over.
 * The port's key / button taps that button, so every rule of the game's own stays in force.
 * Who is played: gPlayerControlData (027E0FCC) is Link's record (*gPlayerControlDatas[0],
 * *(*027E0FD8)) or Gongoron's. */
int assist_partner_icon(int *partner_now) {
    if (!g_game_ph || !adventure() || game_ui_mode() != 1) return 0;
    if (!course_is("dngn_power") && !course_is("boss_power")) return 0;
    const u8 *oam = &g_oam[gpu_a_on_top() ? 0x400 : 0];
    int top = 0, low = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *q = &oam[i * 8];
        if ((q[1] & 3) == 2) continue;                       /* hidden */
        int shape = q[1] >> 6, size = q[3] >> 6, x = (q[2] | q[3] << 8) & 0x1FF, y = q[0];
        if (shape != 1 || size != 2 || x != 112) continue;   /* 32x16 at the centre column */
        if (y == 0) top = 1; else if (y == 16) low = 1;
    }
    if (!(top && low)) return 0;
    if (partner_now) { u32 ds = rd32(0x027E0FD8u); *partner_now = in_ram(ds) && rd32(0x027E0FCCu) != rd32(ds); }
    return 1;
}

/* A remark the port shows from its text (single.c remark_text: PH Linebeck's at sea, ST Zelda's on the
 * train): the DS's box on the top screen is hidden, so the corner map stays clear. The box is sprites
 * in the screen's lower third: palette 15 (the words, priority 0) and 14 (the box: PH priority 0, ST
 * priority 1; the maps' own icons use other palettes at priority 2-3). Released when the port's caption
 * isn't up, when the box is gone or when the game looks up another line (that frame shows the box,
 * to be matched again). */
void assist_remark_box_hide(void) {
    extern int g_remark_latch, g_remark_shown; extern u64 g_remark_latch_at; extern u32 g_obj_hide[2][4]; extern const char *g_remark_fname;
    if (g_remark_latch && (u64)g_frames - (u64)(unsigned)g_remark_shown > 2) g_remark_latch = 0;   /* (the port's caption isn't up: the
                                                                     * full map view, another layout; the DS's box stays) */
    if (!g_remark_latch) return;
    int e = gpu_a_on_top() ? 0 : 1, idx[128], n = 0;
    for (int i = 0; i < 128; i++) {
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int a0 = o[0] | o[1] << 8, a2 = o[4] | o[5] << 8;
        if (!(a0 & 0x100) && (a0 & 0x200)) continue;   /* (not shown) */
        int y = o[0]; if (y >= 192) y -= 256;
        int pal = a2 >> 12, pr = (a2 >> 10) & 3;
        if ((pal == 15 ? pr == 0 : pal == 14 && pr <= (g_game_ph ? 0 : 1)) && (y >= 120 || !g_game_ph)) idx[n++] = i;   /* (ST: anywhere, beside its speaker) */
    }
    if (!n || dialogue_recent_frame(g_remark_fname) != g_remark_latch_at) g_remark_latch = 0;
    else for (int k = 0; k < n; k++) g_obj_hide[e][idx[k] >> 5] |= 1u << (idx[k] & 31);
}


/* Sun shadows (gl3d.c, Settings > Display > Sun shadows): at sea PH steers the sun. A fixed direction in the world (from the
 * left and a little from behind the camera, high: shadows fall to the right and a little away; PH_SUNW=x,y,z) is
 * turned into the camera's space with the game's camera (+0x1C rotation) and then into clip space with its lens
 * (+4 half field of view, +8 aspect): x / (aspect tan), y / tan, w = -z. So shadows stay put in the world when the
 * camera turns (at sea, the free camera). Their reach is 1.7 times the camera's distance to the point it looks at. */
static float cam_dist(u32 cam) {   /* the game camera's distance to the point it looks at */
    float d = 0;
    for (int i = 0; i < 3; i++) { float k = q12(rd32(cam + 0x26C + 4 * i)) - q12(rd32(cam + 0x260 + 4 * i)); d += k * k; }
    return sqrtf(d);
}
static void sun_frame(void) {
    extern float g_sun_clip[3], g_sun_reach, g_sun_reach_own; extern int g_sun_game;
    /* (on land Spirit Tracks' own sun, gl3d.c's default, chosen after comparing the two; at sea this one) */
    int sea = g_game_ph && (course_sea() || course_is("sea_salvage") || course_is("sea_fishing") || course_is("sea_minigame"));
    u32 cam = camera();
    /* On land the default sun had no reach: its view was fitted out to whatever was drawn, the sky and clouds of a
     * cutscene too, which took long shadows of near things (playtest 2026-12-21, his graphics card: "weird shadow
     * geometry in the sky, clouds having weird looking shadows"; Spirit Tracks found the same, twin item 139). Now
     * 1.7 times the camera's distance (35 on the islands: 60), 40 to 70: the sky lies past it. */
    if (g_game_ph) { float d = cam ? cam_dist(cam) : 0; g_sun_reach_own = d > 1 && d < 500 ? fminf(fmaxf(d * 1.7f, 40), 70) : 60; }
    if (!sea) cam = 0;
    if (!cam) { g_sun_game = 0; return; }
    static float w[3] = {2, 0, 0};
    if (w[0] > 1) { const char *e = getenv("PH_SUNW"); float a = 0.72f, b = -1.0f, c = -0.22f;
                    if (e) sscanf(e, "%f,%f,%f", &a, &b, &c);
                    float n = sqrtf(a * a + b * b + c * c); w[0] = a / n; w[1] = b / n; w[2] = c / n; }
    float v[3];
    for (int j = 0; j < 3; j++) {
        v[j] = 0;
        for (int i = 0; i < 3; i++) v[j] += q12(rd32(cam + 0x1C + 12 * i + 4 * j)) * w[i];
    }
    float t = tanf((float)(s16)rd16(cam + 4) * (6.2831853f / 65536.0f)), asp = q12(rd32(cam + 8));
    if (t <= 0.01f || asp <= 0.01f) { g_sun_game = 0; return; }
    g_sun_clip[0] = v[0] / (asp * t); g_sun_clip[1] = v[1] / t; g_sun_clip[2] = -v[2];
    float d = cam_dist(cam);
    g_sun_reach = d > 1 && d < 500 ? d * 1.7f : 0;
    g_sun_game = 1;
}

/* Item icons from the game's 3D models (itemicons.c, Settings > Display > Item icons): the DS's own item pictures
 * on the touch screen (the Items bar, the item button) are found by what they look like (a hash of the sprite's
 * picture: each item's icon is one sprite), hidden, and single.c draws the model's picture in their place. The
 * table pairs each picture with its item's model and the turn that poses the model like the DS's drawing. */
typedef struct { u64 hash; const char *model; float yaw, pitch, roll, fit; } IconPose;
static const IconPose k_icon_poses[] = {
#include "itemicons_ph.inc"
};
IconHit g_icon_hits[ICON_HITS_MAX]; int g_icon_nhits; IconHit g_icon_over[ICON_HITS_MAX]; int g_icon_nover;
static void icons_frame(void) {
    extern int g_item_icons; extern u32 g_obj_hide[2][4];
    static int dump = -1; if (dump < 0) dump = getenv("PH_ICONDUMP") != NULL;
    { static int e = -2; if (e == -2) { const char *v = getenv("PH_ITEMICONS"); e = v ? atoi(v) : -1; if (e >= 0) g_item_icons = e; } }
    g_icon_nhits = 0; g_icon_nover = 0;
    if (!g_game_ph || (!g_item_icons && !dump)) return;
    int e = gpu_a_on_top() ? 1 : 0;
    int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph);
    static u32 img[64 * 64];
    for (int i = 0; i < 128 && g_icon_nhits < ICON_HITS_MAX; i++) {
        int x0, y0, x1, y1;
        if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
        int tw = x1 - x0, th = y1 - y0;
        if (tw < 8 || th < 8 || tw > 32 || th > 32) continue;
        int w, h;
        if (!gpu2d_obj_image(e, i, img, 64, 64, &w, &h)) continue;
        u64 hh = 1469598103934665603ull;
        for (int k = 0; k < w * h; k++) { u32 c = img[k] >> 24 ? img[k] : 0; hh = (hh ^ c) * 1099511628211ull; }
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x = (o[2] | (o[3] & 1) << 8); if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        if (dump && g_frames % 30 == 0) fprintf(stderr, "[iconhash] 0x%016llxull obj %d at %d,%d tight %d,%d-%d,%d (%dx%d) f%llu\n", (unsigned long long)hh, i, x, y, x0, y0, x1, y1, w, h, (unsigned long long)g_frames);
        if (!g_item_icons) continue;
        for (size_t k = 0; k < sizeof k_icon_poses / sizeof k_icon_poses[0]; k++) {
            if (k_icon_poses[k].hash != hh) continue;
            IconHit *t = &g_icon_hits[g_icon_nhits++];
            t->engine = e; t->obj = i; t->x = x + x0; t->y = y + y0; t->w = tw; t->h = th; t->pose = (int)k;
            t->model = k_icon_poses[k].model; t->yaw = k_icon_poses[k].yaw; t->pitch = k_icon_poses[k].pitch; t->roll = k_icon_poses[k].roll; t->fit = k_icon_poses[k].fit;
            memcpy(t->attr, o, 6);
            g_obj_hide[e][i >> 5] |= 1u << (i & 31);
            break;
        }
    }
    /* what the DS draws over an item's picture (the count of bombs and arrows): drawn again over the model */
    g_icon_nover = 0;
    for (int i = 0; i < 128 && g_icon_nhits && g_icon_nover < ICON_HITS_MAX; i++) {
        int x0, y0, x1, y1, hit = 0;
        for (int k = 0; k < g_icon_nhits; k++) if (g_icon_hits[k].obj == i) hit = 1;
        if (hit || !gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1) || x1 - x0 > 16 || y1 - y0 > 16) continue;
        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
        int x = (o[2] | (o[3] & 1) << 8); if (x >= 256) x -= 512;
        int y = o[0]; if (y >= 192) y -= 256;
        for (int k = 0; k < g_icon_nhits; k++) {
            const IconHit *t = &g_icon_hits[k];
            if (x + x1 <= t->x || x + x0 >= t->x + t->w || y + y1 <= t->y || y + y0 >= t->y + t->h) continue;
            if (i > t->obj) continue;   /* (a later sprite is drawn under it on the DS: the slot behind it) */
            IconHit *v = &g_icon_over[g_icon_nover++];
            memset(v, 0, sizeof *v); v->engine = e; v->obj = i; v->x = x; v->y = y; memcpy(v->attr, o, 6);
            g_obj_hide[e][i >> 5] |= 1u << (i & 31);
            break;
        }
    }
}

/* Right before the screens are drawn (frontend_headless.c): the sprites found above were found in the last frame's
 * sprite table, and the game may have rearranged it since (a message's arrow blinking on or off moves the sprites
 * after it to other slots). A slot whose sprite changed is shown again, and the item's sprite is looked for in the
 * other slots by its words; drawn by the old slots, a piece of the message box was hidden and the box's white text
 * sprite drawn over the item button as its count (playtest videos, 2026-12-20). */
/* (in two steps, the second after both lists: every moved or gone sprite's old slot shown, then every sprite hidden where
 * it is now. Done one by one, a sprite moved into the next one's old slot was shown again when that next one was looked
 * at, the flicker this was for; review 2026-12-21) */
static void icons_refresh_list(IconHit *L, int *n) {
    extern u32 g_obj_hide[2][4];
    int k2 = 0;
    for (int k = 0; k < *n; k++) {
        IconHit h = L[k];
        const u8 *o = &g_oam[(h.engine ? 0x400 : 0) + h.obj * 8];
        if (memcmp(o, h.attr, 6)) {
            g_obj_hide[h.engine][h.obj >> 5] &= ~(1u << (h.obj & 31));
            int j = 0;
            for (; j < 128; j++) if (!memcmp(&g_oam[(h.engine ? 0x400 : 0) + j * 8], h.attr, 6)) break;
            if (j == 128) continue;   /* (gone: found again next frame, if it is still there) */
            h.obj = j;
        }
        L[k2++] = h;
    }
    *n = k2;
}
static void icons_hide_list(const IconHit *L, int n) {
    extern u32 g_obj_hide[2][4];
    for (int k = 0; k < n; k++) g_obj_hide[L[k].engine][L[k].obj >> 5] |= 1u << (L[k].obj & 31);
}
void assist_icons_refresh(void) {
    if (!g_game_ph) { void assist_st_counters_refresh(void); assist_st_counters_refresh(); return; }   /* (ST: its tears / keys) */
    if (!g_icon_nhits && !g_icon_nover) return;
    icons_refresh_list(g_icon_hits, &g_icon_nhits);
    icons_refresh_list(g_icon_over, &g_icon_nover);
    icons_hide_list(g_icon_hits, g_icon_nhits);
    icons_hide_list(g_icon_over, g_icon_nover);
    if (!g_icon_nhits) g_icon_nover = 0;   /* (after hiding, as before) */
}

static void assist_apply_inner(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    (void)ext;
    sun_frame();
    mapobj_frame();
    locate_link();
    if (*touch) { g_ring = 0; g_prompt_on = 0; g_appr.on = 0; g_act.on = 0; }   /* the mouse / pointer: no focus ring, no prompts */
    static AssistInput prev;
    AssistInput in = g_assist;
    {   /* the shout key's cry (shout_frame): on a press, at most every half second */
        static int was; static u64 last;
        if (in.blow && !was && g_frames - last >= 30 && !paused()) { g_shout_at = g_frames; last = g_frames; }
        was = in.blow;
    }
    if (in.action || in.walk_x || in.walk_y || in.slash || in.roll || in.spin || in.item) g_prompt_on = 1;
    int field = adventure();
    int talking = field && halted();
    {   /* the touch screen shows 2D (a map) rather than 3D */
        u32 dca = rd32(0x04000000);
        gimmick_frame(&in, talking, gpu_a_on_top() || !((dca & 8) && (dca & 0x100)));
    }
    /* the free camera: live in plain play on land (not at sea, in scenes, menus, the pause screen) */
    {   /* kept through dialogue (the game's camera stays the field's; easing out and back for
         * every line was a swing back and forth), steered only in plain play */
        int on = g_free_cam && field && !course_sea() && !paused() && rd32(0x027E077C) == 1 && !course_is("demo_title");
        g_fc_live = on && !talking;
        free_cam_frame(&in, on, g_fc_live);
    }
    int lstate = link_state();
    if (field && !talking && (lstate == 0 || lstate == 3)) choose_target(); else if (!field || talking) g_tgt.verb = V_NONE;
    {   /* Action held on a burning candle is a breath (a tap is a short one: long enough for the game to hear) */
        static int latch;
        if (field && !talking && in.action && g_tgt.verb == V_BLOW) latch = 20; else if (latch > 0) latch--;
        g_act_blow = latch > 0;
    }
    float ox = 0, oz = 0; u32 type = 0;
    int target = field && !talking && find_target(2.6f, &ox, &oz, &type);
    static int was_choice;
    if (talking) find_choices(); else g_nchoice = 0;
    if (g_nchoice && !was_choice) { g_choice_sel = 0; g_choice_since = g_frames; }
    was_choice = g_nchoice;
    if (g_nchoice) {   /* up / down (stick or D-pad) moves between the answers */
        static int prev_dir;
        int dir = in.walk_y < -0.5f || !(*keys & 0x40) ? -1 : in.walk_y > 0.5f || !(*keys & 0x80) ? 1 : 0;
        if (dir && dir != prev_dir) {
            g_choice_sel += dir;
            if (g_choice_sel < 0) g_choice_sel = 0;
            if (g_choice_sel >= g_nchoice) g_choice_sel = g_nchoice - 1;
        }
        prev_dir = dir;
        *keys |= 0xC0;
        in.walk_x = in.walk_y = 0;
    }
    find_targets();
    shipyard_targets();
    {   /* the shipyard board (Customize as one board, single.c): its own keys; the game's screen is the port's taps */
        static u16 pkeys = 0xFFFF;
        u16 dn = (u16)(pkeys & ~*keys); pkeys = *keys;
        if (g_yard_board && !*touch && sb_where()) {
            sb_step(&in, &prev, dn);
            *keys |= 0x03FF; *ext |= 3;
            g_nav = 0; g_focus = -1; g_nchoice = 0; g_tgt.verb = V_NONE; g_prompt_verb = NULL; g_hint = NULL;
            if (g_pos >= g_nscript) script_clear();
            if (g_pos < g_nscript) { Step st = g_script[g_pos++]; if (st.touch) { *touch = 1; *tx = st.x; *ty = st.y; } }
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
    }
    g_ship_view = field && game_ui_mode() == 31 && g_ntg <= 4;
    if (g_ship_view)   /* (the zoom's slider knob is no button) */
        for (int i = g_ntg - 1; i >= 0; i--)
            if (g_tg[i].x0 >= 218 && g_tg[i].y1 < 172) { memmove(&g_tg[i], &g_tg[i + 1], sizeof(Target) * (size_t)(g_ntg - 1 - i)); g_ntg--; }
    if (rub_frame(&in, &prev, touch, tx, ty, field) || hourglass_frame(keys, touch, tx, ty, field, talking) || range_frame(&in, &prev, touch, tx, ty, field, talking)) {
        g_assist_mic = mic_value(&in);
        prev = in;
        g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
        return;
    }
    {   /* the file screen without Nintendo WFC Setup (the wireless setup needs a DS's
         * wireless hardware; here it only stopped the game): its sprites are hidden,
         * it is no focus target and a touch on it goes nowhere */
        extern u32 g_obj_hide[2][4];
        memset(g_obj_hide, 0, sizeof g_obj_hide);
        int wfc = -1;
        static int keep_wfc = -1;   /* PH_WFC=1 (debug): leave the button alone, to test the setup itself */
        if (keep_wfc < 0) keep_wfc = getenv("PH_WFC") != NULL;
        if (rd32(G_GAME) == 3 && !keep_wfc)
            for (int i = 0; i < g_ntg; i++) {
                const Target *t = &g_tg[i];
                /* (by its size and height: it slides in from the side with the files) */
                if (abs(t->y0 - 157) <= 4 && abs(t->y1 - 189) <= 4 && (abs((t->x1 - t->x0) - 160) <= 6 || (t->x1 >= 250 && t->x1 - t->x0 >= 8))) wfc = i;   /* (cut by the screen's edge while it slides) */
            }
        g_wfc_hidden = wfc >= 0;
        if (wfc >= 0) {
            Target r = g_tg[wfc];
            g_tg[wfc] = g_tg[--g_ntg];
            int e = gpu_a_on_top() ? 1 : 0;
            for (int i = 0; i < 128; i++) {
                int x0, y0, x1, y1;
                if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
                const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
                int x = (o[2] | (o[3] & 1) << 8); if (x >= 256) x -= 512;
                int y = o[0]; if (y >= 192) y -= 256;
                if (x + x0 >= r.x0 - 4 && x + x1 <= r.x1 + 4 && y + y0 >= r.y0 - 4 && y + y1 <= r.y1 + 4) g_obj_hide[e][i >> 5] |= 1u << (i & 31);
            }
            g_wfc_rect = r;
            if (*touch && *tx >= r.x0 && *tx < r.x1 && *ty >= r.y0 && *ty < r.y1) *touch = 0;
        }
        /* at sea, sailing: the DS's jump button (the arrow at the bottom middle of the touch
         * screen, DS 128,182) is the roll / jump key's job here, which taps it for the player
         * (sea_frame). Its sprites are hidden and a click where it was goes nowhere; the
         * port's own taps come later (the script) and still reach it. */
        if (g_game_ph && course_sea() && game_ui_mode() == 1 && assist_sea_camera()) {
            int e = gpu_a_on_top() ? 1 : 0, any = 0;
            for (int i = 0; i < 128; i++) {
                int x0, y0, x1, y1;
                if (!gpu2d_obj_tight(e, i, &x0, &y0, &x1, &y1)) continue;
                const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
                int x = (o[2] | (o[3] & 1) << 8); if (x >= 256) x -= 512;
                int y = o[0]; if (y >= 192) y -= 256;
                int cx = x + (x0 + x1) / 2;
                if (cx >= 104 && cx <= 152 && y + y0 >= 160) { g_obj_hide[e][i >> 5] |= 1u << (i & 31); any = 1; }
            }
            if (any && *touch && *tx >= 104 && *tx < 152 && *ty >= 164) *touch = 0;
        }
        icons_frame();
        assist_remark_box_hide();
        /* a dungeon's small keys: the DS shows them at the bottom right of the map screen
         * (a small one per key, and for a while after one is picked up a large one, all one
         * sprite tile); single.c draws them
         * under the hearts, so here they are left out of the corner map. Only when the
         * sprites match the game's own count (Course +0x260: keys, or keys + 1 of them) and while
         * single.c draws the row (another layout, a cutscene: they stay as they are). */
        {
            extern int g_keys_n, g_keys_obj, g_keys_drawn;
            g_keys_n = 0; g_keys_obj = -1;
            u32 mm = rd32(0x027E0E60u), crs = in_ram(mm) ? rd32(mm) : 0;
            int keys = g_game_ph && in_ram(crs) ? (int)rd32(crs + 0x260) : 0;
            static int key_k = -1, key_last = -1, key_held;   /* the key's tile + palette once known; the last good frame's count */
            if (keys > 0 && keys <= 8) {
                int e = gpu_a_on_top() ? 0 : 1;
                /* the key sprite: the tile + palette in that corner that appears as many times
                 * as Link has keys (or one more: the large key shown for a while after one is
                 * picked up). Taking the first sprite there as the key made the row blink:
                 * whatever else passed through the corner first (Ciela's sparkle, a marker)
                 * spoiled the count for that frame */
                int ks[128], cnt[128], nk = 0;
                for (int i = 0; i < 128; i++) {
                    const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
                    int a0 = o[0] | o[1] << 8; if (!(a0 & 0x100) && (a0 & 0x200)) continue;
                    int y = o[0], x = (o[2] | (o[3] & 1) << 8); if (x >= 256) x -= 512;
                    if (y < 150 || y > 180 || x < 100) continue;
                    int k = (o[4] | o[5] << 8) & 0xF3FF, j;
                    for (j = 0; j < nk && ks[j] != k; j++) ;
                    if (j == nk) { ks[nk] = k; cnt[nk] = 0; nk++; }
                    cnt[j]++;
                }
                int key = -1;
                for (int j = 0; j < nk; j++) if (ks[j] == key_k && (cnt[j] == keys || cnt[j] == keys + 1)) key = key_k;
                for (int j = 0; j < nk && key < 0; j++) if (cnt[j] == keys || cnt[j] == keys + 1) key = ks[j];
                int idx[128], n = 0, rx = -999;
                if (key >= 0)
                    for (int i = 0; i < 128; i++) {
                        const u8 *o = &g_oam[(e ? 0x400 : 0) + i * 8];
                        int a0 = o[0] | o[1] << 8; if (!(a0 & 0x100) && (a0 & 0x200)) continue;
                        int y = o[0], x = (o[2] | (o[3] & 1) << 8); if (x >= 256) x -= 512;
                        if (y < 150 || y > 180 || x < 100 || ((o[4] | o[5] << 8) & 0xF3FF) != key) continue;
                        idx[n++] = i; if (x > rx) { rx = x; g_keys_obj = i; }
                    }
                if (key >= 0 && n) {
                    key_k = key; key_last = g_keys_obj; key_held = 0;
                    g_keys_n = keys;
                    if ((int)g_frames - g_keys_drawn <= 2)
                        for (int k = 0; k < n; k++) g_obj_hide[e][idx[k] >> 5] |= 1u << (idx[k] & 31);
                } else if (key_last >= 0 && ++key_held <= 20) {   /* a frame or two without it (the game redrawing
                                                                     * its sprites): the row stays, drawn from the
                                                                     * picture single.c kept (-2) */
                    g_keys_n = keys; g_keys_obj = -2;
                } else { g_keys_obj = -1; key_last = -1; }
            } else { key_last = -1; }
        }
        /* the files: each is one button. They are built of sprites (the number tab on
         * the left, the name, hearts, gems, the sword), found as separate targets; all
         * in line with a number tab (12x24 at the left edge) become the one file. */
        if (rd32(G_GAME) == 3 && !name_screen()) {
            Target tabs[4]; int nt = 0;
            for (int i = 0; i < g_ntg && nt < 4; i++) {
                const Target *t = &g_tg[i]; int w = t->x1 - t->x0, h = t->y1 - t->y0;
                if (w >= 9 && w <= 16 && h >= 20 && h <= 28 && t->x0 < 48) tabs[nt++] = *t;
            }
            if (nt < 2) nt = 0;   /* (the list shows both files; one tab alone is the chosen file's banner over Adventure / Battle) */
            /* a file chosen: Copy / Erase / Start along the bottom. The files are no
             * buttons then (B goes back to them) and Start comes first: the ring starts there */
            int start = -1;
            static int chosen_frames;
            for (int i = 0; i < g_ntg; i++) if (g_tg[i].y0 >= 140 && g_tg[i].x0 >= 150 && (start < 0 || g_tg[i].x0 > g_tg[start].x0)) start = i;
            if (start >= 0 && nt) {
                if (chosen_frames++ < 30) g_focus = -1;   /* (while its buttons slide in: the ring goes to Start, the biggest, when they settle) */
                Target st = g_tg[start];
                for (int i = 0; i < g_ntg; ) { if (g_tg[i].y1 <= 150) g_tg[i] = g_tg[--g_ntg]; else i++; }
                for (int i = 0; i < g_ntg; i++) if (!memcmp(&g_tg[i], &st, sizeof st)) { g_tg[i] = g_tg[0]; g_tg[0] = st; break; }
                nt = 0;
            } else chosen_frames = 0;
            if (nt)   /* the file list: the "File Selection" sign at the top is no button */
                for (int i = 0; i < g_ntg; ) { if (g_tg[i].y1 <= 44 && g_tg[i].y0 <= 8) g_tg[i] = g_tg[--g_ntg]; else i++; }
            for (int k = 0; k < nt; k++) {
                Target u = tabs[k]; int cy0 = tabs[k].y0 - 12, cy1 = tabs[k].y1 + 12, n = 0;
                for (int i = 0; i < g_ntg; ) {
                    const Target *t = &g_tg[i]; int my = (t->y0 + t->y1) / 2;
                    if (my >= cy0 && my < cy1 && t->x0 >= tabs[k].x0 - 2 && t->y1 - t->y0 <= 60) {
                        if (t->x0 < u.x0) u.x0 = t->x0; if (t->y0 < u.y0) u.y0 = t->y0;
                        if (t->x1 > u.x1) u.x1 = t->x1; if (t->y1 > u.y1) u.y1 = t->y1;
                        g_tg[i] = g_tg[--g_ntg]; n++;
                    } else i++;
                }
                if (n && g_ntg < MAX_TG) {   /* the slot's panel: from its tab to the screen's right part, its tab's height and a bit */
                    if (u.x1 < 236) u.x1 = 236;
                    if (u.y0 > tabs[k].y0 - 6) u.y0 = (s16)(tabs[k].y0 - 6);
                    if (u.y1 < tabs[k].y1 + 6) u.y1 = (s16)(tabs[k].y1 + 6);
                    g_tg[g_ntg++] = u;
                }
            }
        }
    }
    {   /* the pause screen dims the field with stripes: twelve 64x64 sprites of one
         * tile over the whole screen, every other line dark. On the DS's own small
         * screen that reads as a dim; scaled up it was rows of broken lines. They are
         * hidden and the 3D picture is darkened instead (the buttons are backgrounds
         * and stay bright). */
        extern u32 g_obj_hide[2][4]; extern int g_dim3d[2];
        g_dim3d[0] = g_dim3d[1] = 0;
        /* (not at sea: the Salvage Arm's pause screen is built through the display
         * capture, its button sprites a few frames after the stripes; hidden even for
         * those frames, the capture kept the button without half its pieces) */
        int sea_screen = course_sea() || course_is("sea_salvage") || course_is("sea_fishing") || course_is("sea_minigame");
        if (getenv("PH_PAUSELOG") && g_frames % 10 == 0) fprintf(stderr, "[pause] f%llu paused %d stripesA %d stripesB %d flag %d game %d\n", (unsigned long long)g_frames, paused(), pause_stripes(0, NULL), pause_stripes(1, NULL), rd8(RGN(0x02058EFCu, 0x02058F5Cu, 0x02058BFCu, 0x020599BCu)), (int)rd32(G_GAME));
        /* (from the stripes' first frame, before the pause flag settles: in a scene the game shows on both
         * screens through a display capture, a copy taken in those frames kept the stripes for the whole
         * pause; a boss fight's pause was striped) */
        int pausing = paused() || (rd32(G_GAME) == 2 && !course_is("demo_title") && (pause_stripes(0, NULL) || pause_stripes(1, NULL)));
        if (pausing && !sea_screen && !getenv("PH_NOPAUSEDIM"))
            for (int e = 0; e < 2; e++) {
                int idx[128], n = pause_stripes(e, idx);
                for (int k = 0; k < n; k++) g_obj_hide[e][idx[k] >> 5] |= 1u << (idx[k] & 31);
                if (n) g_dim3d[e] = 8;
            }
    }
    {   /* the name keyboard */
        int on = name_screen();
        if (on && !g_name_on) { g_caps = g_shift = 0; g_typen = 0; }
        g_name_on = on;
        g_name_steady = on ? g_name_steady + 1 : 0;
        if (on) name_targets(); else g_typen = 0;
    }
    /* (the game's touch-screen mode: 25 the counter coming up, 26 the counter, 27 a
     * ware picked; 28 bought, the ware about to be shown off: no longer the shop's) */
    int shop_ui = game_ui_mode() >= 25 && game_ui_mode() <= 27;
    if (field && talking && shop_ui) shop_targets(); else { g_shop = 0; g_shop_picked = 0; g_nwares = 0; g_nhome = 0; g_shop_age = 0; }   /* only once the shopkeeper is serving */
    g_tap_frames = g_shop || talking ? 6 : 3;
    u32 dca; memcpy(&dca, &g_io9[0], 4);
    /* touch screen without the 3D view. A fight across both screens (Cyclok's arena, its Heart Container chest) draws
     * the 3D on each screen in turn: on the top screen's frames the field looked like a 2D screen, so nothing was
     * prompted there (nor the Heart Container chest's "Open", nor "Lift" over a bomb flower). The 3D on the touch screen
     * in the last few frames counts */
    static u64 bottom3d = ~0ull;
    if (!gpu_a_on_top() && (dca & 8) && (dca & 0x100)) bottom3d = g_frames;
    int touch_2d = bottom3d == ~0ull || g_frames - bottom3d > 2;
    /* (a panel of the game's own up while it holds the field: the shipyard's, with or
     * without a line from the shipwright waiting on it; not a page to turn) */
    g_sign_pref = talking && !g_nchoice ? sign_panel() : -1;
    int panel_talk = talking && !g_nchoice && ((ui_panel() && !msg_waiting()) || g_sign_pref >= 0);
    int nav_on = (!talking || (g_shop && !g_nchoice) || panel_talk) && g_nscript == 0 && (!field || touch_2d || g_bar || g_shop || ui_panel() || paused() || g_sign_pref >= 0);
    if (getenv("PH_NAVLOG") && g_frames % 30 == 0) fprintf(stderr, "[nav] f%llu field %d talking %d choice %d shop %d t2d %d bar %d panel %d ui %d nav_on %d script %d\n", (unsigned long long)g_frames, field, talking, g_nchoice, g_shop, touch_2d, g_bar, ui_panel(), game_ui_mode(), nav_on, g_nscript);
    if (field && !talking && !nav_on && in.menu && !prev.menu && !*touch && g_nscript == 0) tap(24, 184);   /* the Menu button */
    {   /* the switch-character key / button taps the game's own Link / Gongoron button. On a
         * controller it shares D-pad up, which goes to the game as the DS's Up only while
         * there is no such button */
        int now = in.partner && !prev.partner;
        if (assist_partner_icon(NULL)) {
            if (in.partner) *keys |= 1u << 6;
            if (now && field && !talking && !nav_on && !*touch && g_nscript == 0) tap(128, 16);
        }
    }
    static char hint[16];
    if (g_tgt.verb) snprintf(hint, sizeof hint, "%s", k_verb[g_tgt.verb]);
    else if (target) snprintf(hint, sizeof hint, "act:%c%c%c%c", (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type);
    g_hint = !field ? NULL : talking ? (g_nchoice ? "choose" : "next") : (g_tgt.verb || target) ? hint : "ahead";

    /* the prompt: above the target, or "Throw" above Link while he carries something */
    g_prompt_verb = NULL;
    /* only while the player controls Link (PlayerControl +0x7C): not in menus such as
     * the Collection, which leave the field's 3D enabled underneath, nor in banners */
    u32 pcl = rd32(G_PLAYER_CTRL);
    int controls = in_ram(pcl) && rd8(pcl + 0x7C);
    g_prompt_why = field | talking << 1 | nav_on << 2 | controls << 3 | (g_nscript != 0) << 4 | (g_appr.on != 0) << 5 | (touch_2d != 0) << 8 | (g_bar != 0) << 9 | (ui_panel() != 0) << 10 | (paused() != 0) << 11 | (g_shop != 0) << 12;   /* (tgt) */
    if (field && !talking && !nav_on && controls && g_nscript == 0 && !g_appr.on) {
        float sx, sy;
        if (g_grab.on) {
            float px, pz; player_pos(&px, &pz);
            float ax, ay; int arrow = pull_arrow(&ax, &ay);
            if ((link_state() == 2 || (arrow && link_state() == 3)) && world_screen(px, q12(rd32(G_PLAYER_POS + 4)) + 2.1f, pz, &sx, &sy)) { g_prompt_x = sx; g_prompt_y = sy; g_prompt_verb = arrow ? "Pull|Let go" : "Let go"; }
        } else if (carrying()) {
            float px, pz, gx, gy, gz; player_pos(&px, &pz);
            if (gem_pedestal(&gx, &gy, &gz)) { if (world_screen(gx, gy + 1.3f, gz, &sx, &sy)) { g_prompt_x = sx; g_prompt_y = sy; g_prompt_verb = "Place"; } }
            else if (world_screen(px, q12(rd32(G_PLAYER_POS + 4)) + 2.1f, pz, &sx, &sy)) { g_prompt_x = sx; g_prompt_y = sy; g_prompt_verb = "Throw|Place"; }   /* (roll sets it down at his feet) */
        } else if (g_tgt.verb && g_tgt.verb != V_ATTACK && g_tgt_frames >= 2 && (lstate == 0 || lstate == 3)) {
            if (world_screen(g_tgt.x, g_tgt.y + g_tgt.head, g_tgt.z, &sx, &sy)) { g_prompt_x = sx; g_prompt_y = sy; g_prompt_verb = k_verb[g_tgt.verb]; }
        }
    }

    if (g_pos >= g_nscript) script_clear();
    talk_frame(talking && !g_nchoice);
    {   /* marking the torch painting (see mark_pen) */
        int marking = 0, scene = assist_mark_scene(NULL, &marking);
        if (scene && !talking) {
            g_nav = 0; g_tgt.verb = V_NONE; g_prompt_verb = NULL;
            if (*touch || !marking) { if (g_pen.on == 2) g_pen.on = 0; }
            else mark_pen(&in, &prev);
            if (g_pos < g_nscript && !*touch) {
                Step st = g_script[g_pos++];
                if (st.touch) { *touch = 1; *tx = st.x; *ty = st.y; }
            }
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
        if (g_pen.on == 2 && !(scene && marking)) g_pen.on = 0;
    }
    /* a tap that made Link take hold of something: keep holding */
    static int letting_go;   /* frames: the let-go tap is not a new hold */
    if (letting_go > 0) letting_go--;
    if (field && !talking && !g_grab.on && !letting_go && g_nscript && g_prev_touch && !*touch && link_state() == 2 && !carrying() && !g_hg_phase) {   /* (not the hourglass's eight) */
        script_clear(); grab_start((float)g_prev_tx, (float)g_prev_ty);
    }
    {   /* holding a pull handle (its arrow is up): its own hold, whichever tap took it */
        float ax, ay;
        if (field && !talking && !g_grab.on && !letting_go && !*touch && (link_state() == 2 || link_state() == 3) && pull_arrow(&ax, &ay)) { script_clear(); grab_start(ax, ay); }
    }
    if (g_grab.on) {
        int st = link_state();
        g_grab.frames++;
        if (st == 2 || st == 3) g_grab.away = 0; else g_grab.away++;
        float arx = 0, ary = 0; int arrow = !*touch && field && pull_arrow(&arx, &ary);
        float sm = sqrtf(in.walk_x * in.walk_x + in.walk_y * in.walk_y), toward = 0;
        if (arrow && sm > 0.3f) {
            float ux = arx - g_lsx, uy = ary - g_lsy, ul = sqrtf(ux * ux + uy * uy);
            if (ul > 1) toward = (in.walk_x * ux + in.walk_y * uy) / (sm * ul);
        }
        /* a pull handle: the stick pushed well away from the arrow for a moment lets go too (the way out) */
        if (arrow && sm > 0.6f && toward < 0.3f) g_grab.leave++; else g_grab.leave = 0;
        int let_go = *touch || !field || talking || carrying() ||
                     (in.action && !prev.action && g_grab.frames > 8 && !arrow) || (in.roll && !prev.roll) ||
                     g_grab.leave > 6 ||
                     (g_grab.frames > 45 && g_grab.away > 8);
        if (let_go) {
            g_grab.on = 0;
            /* lifting the pen isn't enough: the game lets go on a fresh touch
             * somewhere else, so tap a spot just behind Link, to one side */
            if (!*touch && field && !talking && (st == 2 || (g_grab.seen && st == 3)) && !carrying()) {
                float dx = g_lsx - g_grab.ax, dy = g_lsy - g_grab.ay, d = sqrtf(dx * dx + dy * dy);
                if (d < 1) { dx = 0; dy = 1; d = 1; }
                /* to the side (a tap behind him is read as a pull), well clear of both */
                float ux = -dy / d, uy = dx / d;
                if ((g_lsx + ux * 64 < 12 || g_lsx + ux * 64 > 244) || (g_lsy + uy * 64 < 12 || g_lsy + uy * 64 > 180)) { ux = -ux; uy = -uy; }
                float x = fminf(fmaxf(g_lsx + ux * 64, 12), 244), y = fminf(fmaxf(g_lsy + uy * 64, 12), 180);
                script_clear();
                for (int i = 0; i < 3; i++) add(0, 0, 0, 0);
                for (int i = 0; i < 3; i++) add(x, y, 1, 0);
                add(0, 0, 0, 0); add(0, 0, 0, 0);
                letting_go = 20;
            }
            prev = in;
            if (!*touch) { g_prev_touch = 0; }
            g_assist_mic = mic_value(&in);
            return;   /* the pen comes up this frame */
        }
        if (arrow) g_grab.seen = 1;
        if (!arrow && g_grab.seen) {   /* (a pull handle: between its arrows, or let go by the game: the pen stays up) */
            if (g_grab.away > 8) g_grab.on = 0;
            *touch = 0;
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = 0;
            return;
        }
        if (arrow) {   /* a pull handle held: Action (or the stick the arrow's way) touches the arrow; otherwise the pen is up */
            int want = in.action || toward > 0.6f;
            if (want && g_grab.pull == 0) g_grab.pull = 3;   /* (a lift first: a new touch, not a drag from the handle) */
            if (!want) g_grab.pull = 0;
            int down = want && g_grab.pull < 0;
            if (want && g_grab.pull > 0 && --g_grab.pull == 0) g_grab.pull = -1;
            *touch = down; *tx = (int)lroundf(arx); *ty = (int)lroundf(ary);
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
        /* the stick slides the pen from the grab point, at most 3 px a frame */
        float wx = in.walk_x, wy = in.walk_y, m = sqrtf(wx * wx + wy * wy);
        float gx = g_grab.ax, gy = g_grab.ay;
        if (m > 0.25f) { if (m > 1) m = 1; gx += wx / sqrtf(wx * wx + wy * wy) * 40 * m; gy += wy / sqrtf(wx * wx + wy * wy) * 40 * m; }
        float ddx = gx - g_grab.px, ddy = gy - g_grab.py, dd = sqrtf(ddx * ddx + ddy * ddy);
        if (dd > 3) { ddx *= 3 / dd; ddy *= 3 / dd; }
        g_grab.px = fminf(fmaxf(g_grab.px + ddx, 10), 245); g_grab.py = fminf(fmaxf(g_grab.py + ddy, 10), 181);
        *touch = 1; *tx = (int)lroundf(g_grab.px); *ty = (int)lroundf(g_grab.py);
        g_assist_mic = mic_value(&in);
        prev = in;
        g_prev_touch = 1; g_prev_tx = *tx; g_prev_ty = *ty;
        return;
    }
    /* at sea, in the ship's view: steering, the cannon and jumping (see sea_frame) */
    {   /* leaving port: the game opens the chart for a route. With the stick steering,
         * it is closed straight away (its Back button), once per arrival at sea, and
         * only while no route exists and nobody is talking */
        static int was_sea, closed, chart_frames; static u64 enter;
        int sea = course_sea();
        if (sea && !was_sea) { enter = g_frames; closed = 0; chart_frames = 0; }
        was_sea = sea;
        u32 rt = sea ? sea_route() : 0;
        if (sea && !closed && touch_2d && !talking && rt && rd16(rt + 0xC) == 0 && g_frames - enter < 1200 && !g_keep_chart && !getenv("PH_KEEPCHART")) {
            /* the Back button, 30 frames in; again every 40 frames, three tries at most */
            ++chart_frames;
            if (chart_frames >= 30 && (chart_frames - 30) % 40 == 0 && g_nscript == 0 && !*touch) tap(14, 182);
            if (chart_frames > 30 + 40 * 3) closed = 1;
        } else if (sea && !closed && !touch_2d && chart_frames >= 30) closed = 1;
    }
    /* the Salvage Arm: the arm follows the handle on the slider along the bottom of
     * the touch screen, and the knob on the handle sets its speed (up: climb, down:
     * drop fast). The stick drags the handle (held while the stick is pushed): left /
     * right steer, up / down move the knob. Roll presses the Back button beside it. */
    {
        static int on; static float vx;
        int salv = field && !talking && course_is("sea_salvage") && !paused();   /* (paused: the menu's buttons) */
        if (salv && !on) vx = 128;
        on = salv; g_salvage = salv;
        if (salv && !*touch && g_nscript == 0) {
            g_nav = 0; g_focus = -1; g_ntg = 0;   /* (as fishing's: no stale ring from the pause screen) */
            float sx = in.walk_x, sy = in.walk_y;
            if (fabsf(sx) > 0.12f || fabsf(sy) > 0.12f) {
                if (!g_prev_touch) {   /* take hold where the handle is: a 32x32 sprite with a 16x16 one in its middle */
                    const u8 *oam = &g_oam[gpu_a_on_top() ? 0x400 : 0];
                    for (int i = 0; i < 128; i++) {
                        u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8);
                        if ((a0 & 0x300) == 0x200 || (a0 >> 14) != 0 || (a1 >> 14) != 2) continue;
                        int x = a1 & 0x1FF, y = a0 & 0xFF;
                        if (y < 145 || y > 170 || x >= 256) continue;
                        for (int j = 0; j < 128; j++) {
                            u16 b0 = (u16)(oam[j * 8] | oam[j * 8 + 1] << 8), b1 = (u16)(oam[j * 8 + 2] | oam[j * 8 + 3] << 8);
                            if ((b0 & 0x300) == 0x200 || (b0 >> 14) != 0 || (b1 >> 14) != 1) continue;
                            int bx = b1 & 0x1FF, by = b0 & 0xFF;
                            if (bx >= x + 4 && bx <= x + 12 && by >= y + 4 && by <= y + 14) vx = (float)(x + 16);
                        }
                    }
                } else vx += sx * fabsf(sx) * 4.0f;
                vx = vx < 30 ? 30 : vx > 226 ? 226 : vx;
                /* up / down move the knob on the handle: the arm climbs / drops faster */
                *touch = 1; *tx = (int)lroundf(vx); *ty = 172 + (int)lroundf(sy * 15.0f);
            }
            if (in.roll && !prev.roll) tap(25, 170);
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
    }
    /* fishing: the touch screen looks down the line. The stick is the stylus held
     * there: pull it down (away from the fish) to raise the gauge, circle it to reel
     * in, let go when the fish jumps. Roll presses the Back button. */
    {
        int fish = field && !talking && course_is("sea_fishing") && !paused();
        g_fishing = fish;
        if (fish && !*touch && g_nscript == 0) {
            g_nav = 0; g_focus = -1; g_ntg = 0;   /* (the pause screen's targets went stale here and its ring stayed on Continue) */
            float sx = in.walk_x, sy = in.walk_y, m = sqrtf(sx * sx + sy * sy);
            if (m > 0.2f) { *touch = 1; *tx = 128 + (int)lroundf(sx * 52.0f); *ty = 100 + (int)lroundf(sy * 52.0f); }
            if (in.roll && !prev.roll) tap(22, 176);
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
    }
    /* the cannon game (Bannan Island): the ship sails itself; Action fires at the
     * target nearest the middle of the view */
    {
        int cg = field && !talking && course_is("sea_minigame");
        g_cannon_game = cg;
        if (cg && !*touch && g_nscript == 0) {
            if (in.action && !prev.action) sea_cannon(q12(rd32(G_PLAYER_POS)), q12(rd32(G_PLAYER_POS + 8)), 1);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
    }
    /* (not while the game has the controls: docking, events at sea) */
    u32 ship = field && !talking && !touch_2d && !nav_on && controls ? sea_ship() : 0;
    { static int dbg = -1; if (dbg < 0) dbg = getenv("PH_SEALOG") != NULL;
      if (dbg && course_sea() && g_frames % 15 == 0) { u32 s = sea_ship(), rt = sea_route(); extern int g_remark_shown;
          fprintf(stderr, "[sea] f%llu pos %.1f %.1f speed %.3f talking %d t2d %d nav %d controls %d steer %d route %d/%d remark %d\n", (unsigned long long)g_frames,
                  q12(rd32(G_PLAYER_POS)), q12(rd32(G_PLAYER_POS + 8)), s ? q12(rd32(s + 0x78)) : -1.0f, talking, touch_2d, nav_on, controls, ship != 0,
                  rt ? (s16)rd16(rt + 0xE) : -9, rt ? rd16(rt + 0xC) : -9, (int)(g_frames - (u64)(unsigned)g_remark_shown) < 5); } }
    g_sea_view = ship != 0;
    if (course_sea() && sea_boss()) boss_track();
    sail_boost(ship != 0);
    if (!ship && g_sea_yaw != 0) { g_sea_yaw *= 0.9f; if (fabsf(g_sea_yaw) < 0.01f) g_sea_yaw = 0; }
    if (!ship) g_sea_follow_on = 0;
    if (ship && !*touch) { sea_frame(&in, &prev, ship); in.walk_x = in.walk_y = 0; }
    else if (!ship && !course_sea()) { g_sea_yaw = 0; g_sea.manual = 0; }
    /* a bombchu path drawn: the game asks GO! / CANCEL; press GO! (the left of the two
     * big buttons along the bottom) as soon as they are up */
    if (g_aim.go > 0) {
        g_aim.go--;
        int a = -1, b = -1;
        for (int i = 0; i < g_ntg; i++) {
            const Target *t = &g_tg[i];
            if (t->y0 < 110 || t->x1 - t->x0 < 40 || t->y1 - t->y0 < 16) continue;
            if (a < 0 || t->x0 < g_tg[a].x0) { b = a; a = i; } else b = i;
        }
        if (a >= 0 && b >= 0 && g_nscript == 0 && !*touch) {
            float x = tcx(&g_tg[a]), y = tcy(&g_tg[a]);
            for (int i = 0; i < 6; i++) add(x, y, 1, 0);
            add(0, 0, 0, 0);
            g_aim.go = 0;
        }
    }
    /* bombchus put away without a path: the map's Back once the map is up (tapped while it was still coming up,
     * the tap was lost) */
    if (g_aim.back > 0) {
        g_aim.back--;
        if (g_nscript == 0 && !*touch && game_ui_mode() == 13) { map_back_tap(); g_aim.back = 0; }
    }
    /* aiming with the item button held (see g_aim) */
    if (g_aim.on || (in.item && !prev.item && field && !talking && !ship && !g_grab.on && !carrying() && g_nscript == 0 && !*touch)) {
        const u16 key_r = 1u << 8;
        if (!g_aim.on) {
            int it = equipped_item();
            g_aim.on = 1; g_aim.frames = 0; g_aim.down = 0; g_aim.item = it; g_aim.flat = 0; g_aim.seen = 0; g_aim.back = 0; g_aim.go = 0;
            g_aim.path = it == 2 || it == 7;
            float px, pz; player_pos(&px, &pz);
            g_aim.y = q12(rd32(G_PLAYER_POS + 4));
            float ox = 0, oz = 0; u32 t;
            if (it == 7) item_icon_tap();   /* bombchus: taken out by a tap on the item icon (see item_icon_tap) */
            g_aim.act = 0;
            if (!g_aim.path && find_target(6.0f, &ox, &oz, &t)) {
                g_aim.x = px + ox; g_aim.z = pz + oz;
                if (it == 6) { g_aim.act = g_ft_actor; g_aim.atype = t; }
            }
            else if (!g_aim.path) { float f = facing(); g_aim.x = px + sinf(f) * 2.5f; g_aim.z = pz + cosf(f) * 2.5f; }
            else { g_aim.x = px; g_aim.z = pz; }
        }
        g_aim.frames++;
        /* the bow is drawn at once (playtest: "notched and ready to fire as soon as the player hits a button"): its reticle
         * shows from the first frame and letting go always shoots at it (it starts on the target in front, so a quick press
         * still hits that); the others keep the short press's use at once and the reticle after 12 frames */
        int ready = g_aim.item == 5 ? 1 : 12;
        int cancel = *touch || !field || talking || in.roll;
        if (cancel || !in.item) {
            g_aim.on = 0;
            if (g_aim.item == 5) { g_pan_hold = cancel ? 0 : 40; g_pan_tx = g_pan_x; g_pan_tz = g_pan_z; }   /* (the camera stays,
                                                                                  * not easing on, until the arrow is away) */
            if (g_aim.item == 7) {   /* bombchus: a path drawn goes with GO!; none, the map's Back (bottom left) puts them away */
                if (!cancel && g_aim.flat && g_aim.drawn) g_aim.go = 90;
                else if (!*touch) g_aim.back = 120;
            }
            else if (!cancel && g_aim.frames < ready) use_item();   /* a short press: at once */
            else if (!cancel && g_aim.item == 5) {          /* the bow: drawn while held (the pen on the reticle), so
                                                             * letting go is the shot: the pen comes up with R still held */
                int more = 12 - g_aim.frames;               /* (the game shoots only a bow drawn ~10 frames: a quick press
                                                             * holds it that long, then shoots) */
                if (more > 0 && g_aim.seen)
                    for (int i = 0; i < more; i++) add(fminf(fmaxf(g_aim.rx, 4), 251), fminf(fmaxf(g_aim.ry, 4), 187), 1, key_r);
                for (int i = 0; i < 6; i++) add(0, 0, 0, key_r);   /* the pen up, R still held: the shot */
                add(0, 0, 0, 0);
            }
            else if (!cancel && !g_aim.path) {              /* the reticle: tap there, R still held */
                float sx, sy;
                aim_follow();
                if (project(g_aim.x, aim_y(), g_aim.z, &sx, &sy)) {
                    for (int i = 0; i < 2; i++) add(0, 0, 0, key_r);
                    for (int i = 0; i < 4; i++) add(fminf(fmaxf(sx, 4), 251), fminf(fmaxf(sy, 4), 187), 1, key_r);
                    for (int i = 0; i < 24; i++) add(0, 0, 0, key_r);   /* R until it has fired */
                    add(0, 0, 0, 0);
                }
            } else if (!cancel) {                              /* a path: the pen comes up, then R */
                for (int i = 0; i < 24; i++) add(0, 0, 0, key_r); add(0, 0, 0, 0);   /* R until it is thrown */
            }
            if (cancel && !*touch) { add(0, 0, 0, 0); }
        } else {
            if (g_aim.item != 7) *keys &= (u16)~key_r;   /* (R held: the item ready; the bow's drawn with the pen down) */
            float wx = in.walk_x, wy = in.walk_y, m = sqrtf(wx * wx + wy * wy);
            if (g_aim.frames >= ready && g_aim.path && touch_2d) {   /* drawn on the map */
                if (!g_aim.flat && game_ui_mode() == 13) {
                    /* wait for the map to settle (it zooms in on Link for about a second), then the pen starts on
                     * Link's icon (a 16x16 sprite, tile 4), where the bombchu sets off from */
                    static int lx = -1, ly = -1, still;
                    const u8 *oam = &g_oam[gpu_a_on_top() ? 0x400 : 0];
                    int x = -1, y = -1;
                    for (int i = 0; i < 128; i++) {
                        u16 a0 = (u16)(oam[i * 8] | oam[i * 8 + 1] << 8), a1 = (u16)(oam[i * 8 + 2] | oam[i * 8 + 3] << 8), a2 = (u16)(oam[i * 8 + 4] | oam[i * 8 + 5] << 8);
                        if ((a0 & 0x300) == 0x200 || (a0 >> 14) != 0 || (a1 >> 14) != 1 || (a2 & 0x3FF) != 4) continue;
                        if ((a1 & 0x1FF) < 256 && (a0 & 0xFF) < 192) { x = a1 & 0x1FF; y = a0 & 0xFF; break; }
                    }
                    still = x >= 0 && x == lx && y == ly ? still + 1 : 0; lx = x; ly = y;
                    if (still >= 6) { g_aim.sx = (float)(x + 8); g_aim.sy = (float)(y + 8); g_aim.flat = 1; g_aim.drawn = 0; still = 0; lx = -1; }
                }
                if (g_aim.flat) {
                    if (m > 0.2f) {
                        float sp = 2.2f * fminf(m, 1.0f);
                        g_aim.drawn = 1;
                        g_aim.sx = fminf(fmaxf(g_aim.sx + wx / m * sp, 4), 251); g_aim.sy = fminf(fmaxf(g_aim.sy + wy / m * sp, 4), 187);
                    }
                    *touch = 1; *tx = (int)lroundf(g_aim.sx); *ty = (int)lroundf(g_aim.sy);
                    g_aim.down = 1;
                }
            } else if (g_aim.item == 7) {
                /* (bombchus: nothing until the map is up) */
            } else if (g_aim.frames >= ready) {
                g_aim.flat = 0;
                if (m > 0.2f) g_aim.act = 0; else aim_follow();
                if (m > 0.2f) {
                    float sp = (g_aim.item == 2 ? 0.13f : g_aim.item == 5 ? 0.16f : g_aim.path ? 0.10f : 0.12f) * fminf(m, 1.0f);   /* (the boomerang's head 30% quicker: playtest) */
                    float nx = g_aim.x + wx / m * sp, nz = g_aim.z + wy / m * sp, sx, sy;
                    float px, pz; player_pos(&px, &pz);
                    float rx = nx - px, rz = nz - pz, rl = sqrtf(rx * rx + rz * rz);
                    if (g_aim.item == 5 && rl > 14.0f) { nx = px + rx / rl * 14.0f; nz = pz + rz / rl * 14.0f; }   /* (the bow's reach) */
                    if (project(nx, g_aim.y, nz, &sx, &sy) && sx > 4 && sx < 251 && sy > 4 && sy < 187) { g_aim.x = nx; g_aim.z = nz; }
                }
                if (g_aim.item == 5) {   /* the camera follows the reticle: it eases toward 70% of the way there */
                    float px, pz; player_pos(&px, &pz);
                    g_pan_tx = (g_aim.x - px) * 0.7f; g_pan_tz = (g_aim.z - pz) * 0.7f;
                }
                float sx, sy;
                g_aim.seen = project(g_aim.x, aim_y(), g_aim.z, &sx, &sy);
                if (g_aim.seen) { g_aim.rx = sx; g_aim.ry = sy; }
                if (g_aim.seen && (g_aim.path || (g_aim.item == 5 && g_aim.frames >= 2))) {
                    /* the pen on the path's head; the bow's on the reticle, with R held: the game draws the bow
                     * and turns Link to the pen while it is down (playtest, 2026-12-21: "the arrow should be
                     * notched" on the press, "Link should rotate in the direction the reticle is pointing") */
                    *touch = 1; *tx = (int)lroundf(fminf(fmaxf(sx, 4), 251)); *ty = (int)lroundf(fminf(fmaxf(sy, 4), 187));
                    g_aim.down = 1;
                }
            }
            if (g_pos < g_nscript && !*touch) {   /* (the tap on the item icon that takes bombchus out) */
                Step st = g_script[g_pos++];
                if (st.touch) { *touch = 1; *tx = st.x; *ty = st.y; }
                *keys &= (u16)~(st.keys & 0x3FF);
            }
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
    }
    if (g_appr.on && g_nscript == 0 && !*touch) {
        float px, pz; player_pos(&px, &pz);
        if (g_appr.way) {   /* round the side first (a sign from behind) */
            float wd = sqrtf((g_appr.wx - px) * (g_appr.wx - px) + (g_appr.wz - pz) * (g_appr.wz - pz));
            if (wd < 0.35f || g_appr.frames > 90) g_appr.way = 0;
        }
        float gx = g_appr.way ? g_appr.wx : g_appr.x, gz = g_appr.way ? g_appr.wz : g_appr.z;
        float d = sqrtf((gx - px) * (gx - px) + (gz - pz) * (gz - pz));
        int steer = fabsf(in.walk_x) > 0.3f || fabsf(in.walk_y) > 0.3f;
        if (g_appr.held && fabsf(in.walk_x) <= 0.2f && fabsf(in.walk_y) <= 0.2f) g_appr.held = 0;   /* (let go: a push is the player's again) */
        if (g_appr.held) steer = 0;
        if (steer || talking || !field || ++g_appr.frames > 220) g_appr.on = 0;
        else if (g_appr.turn > 0 || ((d < 0.07f || (g_appr.frames > 110 && d < 0.8f)) && g_appr.then.verb == V_GRAB && g_appr.turn == 0)) {
            /* face the block: a few frames of the pen just past it (he can't walk
             * into it), then the pen up */
            if (g_appr.turn == 0) g_appr.turn = 10;
            if (--g_appr.turn <= 0) { g_appr.on = 0; g_appr.turn = 0; tap_cand(&g_appr.then); }
            else if (g_appr.turn > 3) {
                float bx = g_appr.then.x - px, bz = g_appr.then.z - pz, bd = sqrtf(bx * bx + bz * bz);
                if (bd < 0.01f) bd = 0.01f;
                float sx, sy; to_screen(bx / bd * 1.2f, bz / bd * 1.2f, &sx, &sy);
                *touch = 1; *tx = (int)lroundf(fminf(fmaxf(sx, 12), 244)); *ty = (int)lroundf(fminf(fmaxf(sy, 12), 180));
            }
            in.walk_x = in.walk_y = 0;
        }
        else if (g_appr.then.verb != V_GRAB && !g_appr.way && (d < 0.25f || (g_appr.frames > 100 && d < 0.8f))) {
            g_appr.on = 0;
            for (int i = 0; i < 8; i++) add(0, 0, 0, 0);   /* a clear break before the tap (8 frames:
                                                               * after this long a touch the game can miss
                                                               * a shorter lift, see pen_up_first) */
            tap_cand(&g_appr.then);
            if (g_appr.held) { g_act.on = 1; g_act.wait = 0; g_act.c = g_appr.then; g_act.until = g_frames + 90; }   /* (the stick waits) */
        } else {
            /* the pen in the spot's direction, far enough from Link that he walks
             * (slowing down as he gets close) */
            float ux = (gx - px) / d, uz = (gz - pz) / d;
            float dist_u = 1.1f + fminf(d, 1.0f) * 1.2f;
            float sx, sy; to_screen(ux * dist_u, uz * dist_u, &sx, &sy);
            *touch = 1; *tx = (int)lroundf(fminf(fmaxf(sx, 12), 244)); *ty = (int)lroundf(fminf(fmaxf(sy, 12), 180));
            in.walk_x = in.walk_y = 0;
        }
    }
    {   /* the map opened by the player in the middle of a conversation (D-pad down, or the DS B
         * key; the game allows it, e.g. at a mailbox's "What do you have for delivery?"). The
         * pen stays off while anyone talks (Action has to move the talk on), so Back did
         * nothing there and Action's tap to move the talk on drew on the map: only the map
         * button again closed it. Now Back or Action closes it and the talk goes on. Only a
         * map the player opened: one the game shows itself in a scene is left alone. */
        static int asked, opened, prev_dsmap, pend;
        int dsmap = !(*keys & 0x80) || !(*keys & 0x02);
        if (dsmap && !prev_dsmap && talking) asked = 90;   /* (the map takes a moment to come up) */
        else if (asked > 0) asked--;
        prev_dsmap = dsmap;
        if (!talking || !map_screen()) opened = pend = 0;
        else if (asked > 0) opened = 1;
        /* Back / Action close it; the map takes taps only once it is fully open (touch-screen
         * mode 4: it slides in through 2 and 3), so a press made while it is still coming up
         * waits for that, and it stays closable until it has really gone (a tap the game
         * didn't take left it open for good) */
        if (opened && !g_nchoice && !*touch && g_nscript == 0 && (pend || (in.roll && !prev.roll) || (in.action && !prev.action))) {
            if (rd8(0x027E077C) == 4) { map_back_tap(); pend = 0; } else pend = 1;
            asked = 0;
            if (g_pos < g_nscript) { Step st = g_script[g_pos++]; if (st.touch) { *touch = 1; *tx = st.x; *ty = st.y; } }
            g_assist_mic = mic_value(&in);
            prev = in;
            g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
            return;
        }
    }
    int door = field && crest_door();
    {   /* the postman's signature pad, empty: the pen (sign_buttons) */
        int sok, srw, sign = field && talking && !g_nchoice && sign_buttons(&sok, &srw);
        if (!sign) g_sign_draw = 0; else if (sok < 0 && !g_sign_draw) { g_sign_draw = 1; g_pen.x = 125; g_pen.y = 122; }
    }
    g_draw_kind = door ? 4 : g_sign_draw ? 5 : draw_scene_now(field, talking);   /* (4: a crested door; it has no Back of its own) */
    int pen_on = field && (door || g_sign_draw || (!talking && (map_screen() || g_draw_kind)));
    if (*touch) g_pen.on = 0;   /* the mouse draws itself */
    else if (!pen_on) { g_pen.on = 0; g_pen.line = 0; }
    if (!*touch && pen_on) {
        g_nav = 0;
        map_pen(keys, touch, tx, ty, &in, &prev);
        if (g_pos < g_nscript && !*touch) {
            Step st = g_script[g_pos++];
            if (st.touch) { *touch = 1; *tx = st.x; *ty = st.y; }
        }
        g_assist_mic = mic_value(&in);
        prev = in;
        g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
        return;
    }
    /* the file screen asks on the top screen ("Is this name OK?", copy / erase
     * confirmations): the DS answers those with its buttons, so Action is A, roll
     * is B and the stick is the D-pad while a message is up there */
    int fs_msg = 0;
    if (rd32(G_GAME) == 3 && msg_proc() != 0 && !g_name_on) {
        /* the file screen's questions (mainselect messages with answer choices) */
        u32 mp = msg_proc(); const char *f = NULL;
        int m = mp ? dialogue_message_at(rd32(mp + 0x12C), &f) : -1;
        static const int ask[] = { 0, 3, 4, 5, 6, 9, 19, 38 };
        /* and the notes that wait for a tap ("Copy complete.", "A file has been deleted.",
         * the damaged-file notices ...): Action makes it (it did nothing). Not the lines
         * shown beside buttons ("Choose a mode to play.", "Enter a name.": 11-16, 34, 39-42)
         * nor "Copying..." / "Saving..." (1, 20, 29), where the buttons keep Action */
        static const int page[] = { 2, 8, 17, 18, 21, 22, 23, 24, 25, 26, 27, 28, 30, 31, 32, 33, 35, 36, 37 };
        if (m >= 0 && f && !strcmp(f, "mainselect")) {
            for (unsigned i = 0; i < sizeof ask / sizeof *ask; i++) if (ask[i] == m) fs_msg = 1;
            for (unsigned i = 0; i < sizeof page / sizeof *page; i++) if (page[i] == m) fs_msg = 1;
        }
        if (getenv("PH_FSMSG")) { static int lastm = -2; if (m != lastm) { fprintf(stderr, "FSMSG %s %d frame %llu\n", f ? f : "-", m, (unsigned long long)g_frames); lastm = m; } }
    }
    if (fs_msg) {   /* the answers are bubbles on the touch screen, as in dialogue */
        static int prev_dir, was;
        find_choices_in(&g_oam[gpu_a_on_top() ? 0x400 : 0]);
        if (g_nchoice && !was) g_choice_sel = 0;
        was = g_nchoice;
        int dir = in.walk_y < -0.5f || !(*keys & 0x40) ? -1 : in.walk_y > 0.5f || !(*keys & 0x80) ? 1 : 0;
        if (g_nchoice && dir && dir != prev_dir) {
            g_choice_sel += dir;
            if (g_choice_sel < 0) g_choice_sel = 0;
            if (g_choice_sel >= g_nchoice) g_choice_sel = g_nchoice - 1;
        }
        prev_dir = dir;
        *keys |= 0xC0;
        if (g_nchoice && !*touch && in.action && !prev.action) { if (CHOICE_READY()) tap(g_cx[g_choice_sel], g_cy[g_choice_sel]); }
        else if (g_nchoice && !*touch && in.roll && !prev.roll) { if (CHOICE_READY()) tap(g_cx[g_nchoice - 1], g_cy[g_nchoice - 1]); }   /* back: the last answer (No) */
        else if (!g_nchoice && !*touch && g_nscript == 0 && in.action && !prev.action) tap(TALK_X, TALK_Y);   /* a page with no answers: on (a tap on its box) */
    }
    /* no buttons to move between here: no ring (at sea the branch below that clears it is
     * skipped for the ship, so a ring from the pause screen stayed on the sailing screen) */
    if (!nav_on) g_nav = 0;
    if (fs_msg) {}
    else if (g_name_on && !*touch && g_nscript == 0 && g_typen && g_name_steady >= RGN(30, 30, 75, 30)) {   /* typed on the keyboard (Japan's takes no tap for its first second or so) */
        static u64 tab_at; static int tab_tries;
        if (name_tab() != 1 && g_typeq[0] != '\b' && g_typeq[0] != '\n' && tab_tries < 3) {   /* (Japan: typed letters go on the Latin tab; it is opened first; the back arrow and OK are in the same places on every tab) */
            if (g_frames - tab_at > 40) {
                tab_at = g_frames; key_tap(76, 38);
                if (++tab_tries == 3) fprintf(stderr, "[assist] the name keyboard's Latin tab wasn't seen: typing on the tab shown\n");
            }
        } else {
            if (name_tab() == 1) tab_tries = 0;
            char c = g_typeq[0];
            memmove(g_typeq, g_typeq + 1, (size_t)--g_typen);
            if (!g_typen) tab_tries = 0;   /* (the next typing tries the tab again) */
            name_type(c);
        }
    }
    else if (!*touch && g_nscript == 0 && nav_on && g_shop && talking && in.action && !prev.action && (msg_waiting() || shop_page_btn() >= 0)) {
        int b = shop_page_btn();
        if (b >= 0) { pen_up_first(); tap(tcx(&g_tg[b]), tcy(&g_tg[b])); } else talk_tap(1);
    }
    else if (!*touch && g_nscript == 0 && g_shop && g_shop_req) {   /* a click on the ledger */
        int w = g_shop_req - 1, b = -1;
        g_shop_req = 0;
        if (w == 102) { b = shop_page_btn(); if (b < 0) talk_tap(1); }   /* Continue / the words: turn the page */
        else if (w >= 100) b = shop_btn(w == 101);
        else if (w < g_nwares && !g_shop_picked) { b = g_wares[w].tg; g_pick_actor = g_wares[w].actor; g_pick_frame = g_frames; }
        if (b >= 0 && b < g_ntg) { g_focus = b; g_focus_rect = g_tg[b]; tap(tcx(&g_tg[b]), tcy(&g_tg[b])); }
    }
    else if (!*touch && g_nscript == 0 && nav_on && g_shop && in.roll && !prev.roll) {   /* Quit (or put the picked ware back) */
        int b = shop_btn(1);
        if (b >= 0) tap(tcx(&g_tg[b]), tcy(&g_tg[b]));
    }
    else if (!*touch && g_nscript == 0 && nav_on && g_bar && g_bar_bx >= 0 && !talking &&
             ((in.roll && !prev.roll) || (in.menu && !prev.menu))) tap(g_bar_bx, g_bar_by);   /* close the bar: B, or Menu again */
    else if (!*touch && g_nscript == 0 && nav_on && g_ship_view && ship_view_frame(keys, &in, &prev, touch, tx, ty)) g_nav = 1;
    else if (!*touch && g_nscript == 0 && nav_on) assist_nav(keys, &in, &prev, 1);
    else if (!*touch && g_nscript == 0 && !ship) {
        g_nav = 0;
        player_pos(&g_script_px, &g_script_pz);
        if (g_act.on && g_act.wait > 0 && --g_act.wait == 0) {   /* (stood for the tap: aimed now) */
            if (field && !talking) tap_cand(&g_act.c); else g_act.on = 0;
        }
        if (((in.slash && !prev.slash) || (in.spin && !prev.spin) || (in.roll && !prev.roll)) && g_act.on) g_act.on = 0;
        if (g_act.on && !g_act.wait && fabsf(in.walk_x) <= 0.2f && fabsf(in.walk_y) <= 0.2f) g_act.on = 0;   /* (let go) */
        if (in.action && !prev.action && field) {
            if (talking && g_nchoice) { if (CHOICE_READY()) tap(g_cx[g_choice_sel], g_cy[g_choice_sel]); }
            else if (talking) talk_tap(1);
            else if (carrying()) {   /* throw: a Force Gem onto its pedestal, else at an enemy in front, or well ahead */
                float sx, sy, f = facing(), ex = 0, ez = 0, gx, gy, gz;
                int gp = gem_pedestal(&gx, &gy, &gz), ws = gp && world_screen(gx, gy, gz, &sx, &sy);
                if (getenv("PH_GEMLOG")) { float px, pz; player_pos(&px, &pz); fprintf(stderr, "[gem] held %08x ped %d at %.2f %.2f %.2f screen %d %.0f %.0f link %.2f %.2f s %.0f %.0f\n", carried_actor() ? rd32(carried_actor() + 4) : 0, gp, gx, gy, gz, ws, sx, sy, px, pz, g_lsx, g_lsy); }
                if (ws) { tap(sx, sy); }
                else if (find_enemy(6.0f, &ex, &ez)) { to_screen(ex, ez, &sx, &sy); tap(sx, sy - 6); }
                else {
                    /* the DS throws as far as the tap is from Link, up to the screen's edge (measured in the
                     * Temple of Wind: a tap 2 units ahead lands 1.1 units out, 3 units 1.7, the screen's top
                     * edge 2.5, then it rolls on): the first puzzle there needs a bomb thrown over a gap to
                     * a row of bomb flowers, which a tap 3 units ahead dropped into the gap (reported
                     * 2026-12-14). So the tap goes as far ahead as the touch screen reaches, up to 8 units,
                     * kept off its edges and the item icon in the top right corner. */
                    float bx, by; throw_point(f, &bx, &by);
                    tap(bx, by);
                }
            }
            else if (g_tgt.verb) {
                Cand c = g_tgt;
                float px, pz; player_pos(&px, &pz);
                if (c.verb == V_READ && c.has_front) {
                    /* signs are read from the front: walk round first if Link isn't there */
                    float rx = px - c.x, rz = pz - c.z;
                    float along = rx * c.front_x + rz * c.front_z, side = fabsf(rx * c.front_z - rz * c.front_x);
                    if (along < 0.45f || side > along * 1.2f + 0.3f) {
                        g_appr.on = 1; g_appr.frames = 0; g_appr.turn = 0; g_appr.then = c; g_appr.held = fabsf(in.walk_x) > 0.2f || fabsf(in.walk_y) > 0.2f;
                        g_appr.x = c.x + c.front_x * 1.1f; g_appr.z = c.z + c.front_z * 1.1f;
                        /* from behind (or level with it) the straight way to the front runs into
                         * the sign itself, and Link pushed against its back until the walk gave
                         * up: so round its side first, the side he is on */
                        g_appr.way = 0;
                        if (along < 0.3f) {
                            float qx = c.front_z, qz = -c.front_x, sgn = rx * qx + rz * qz >= 0 ? 1.0f : -1.0f;
                            g_appr.way = 1;
                            g_appr.wx = c.x + sgn * qx * 1.3f + c.front_x * 0.4f; g_appr.wz = c.z + sgn * qz * 1.3f + c.front_z * 0.4f;
                        }
                    } else act_tap(&c);
                } else if (c.verb == V_GRAB && c.mt != 71) {   /* (a pull handle: a tap, the game walks Link to it) */
                    /* blocks are held from the middle of a face: line up first */
                    float rx = px - c.x, rz = pz - c.z;
                    float fx = fabsf(rx) > fabsf(rz) ? (rx > 0 ? 1.0f : -1.0f) : 0, fz = fx ? 0 : (rz > 0 ? 1.0f : -1.0f);
                    float side = fabsf(fx ? rz : rx), along = fx ? fabsf(rx) : fabsf(rz);
                    if (side > 0.22f || along > 1.35f) {
                        g_appr.on = 1; g_appr.frames = 0; g_appr.turn = 0; g_appr.then = c; g_appr.held = fabsf(in.walk_x) > 0.2f || fabsf(in.walk_y) > 0.2f;
                        g_appr.x = c.x + fx * 0.95f; g_appr.z = c.z + fz * 0.95f;
                    } else tap_cand(&c);
                } else if (c.verb == V_BLOW) {
                    /* (nothing to tap: holding the button is the breath, see g_act_blow) */
                } else act_tap(&c);
            }
            else if (target) { float sx, sy; to_screen(ox, oz, &sx, &sy); tap(sx, sy - 6); }
            else {   /* other map objects (doors, switches, ...): probe ahead with
                      * short taps (a tap on bare ground does nothing) until the
                      * game reacts */
                float f = facing(), sx, sy;
                pen_up_first();
                static const float dist[] = {0.8f, 1.4f, 2.0f, 2.6f};
                for (int k = 0; k < 4; k++) {
                    to_screen(sinf(f) * dist[k], cosf(f) * dist[k], &sx, &sy);
                    add(sx, sy - 6, 1, 0); add(sx, sy - 6, 1, 0); add(sx, sy - 6, 1, 0);
                    add(sx, sy, 0, 0); add(sx, sy, 0, 0); add(sx, sy, 0, STEP_STOP_IF_REACTED);
                }
            }
        } else if (in.slash && !prev.slash && field && !talking) slash();
        else if (in.spin && !prev.spin && field && !talking) spin();
        else if (in.roll && !prev.roll && field && !talking && carrying()) {   /* set it down: a tap by Link (a Force Gem: on its pedestal) */
            float sx, sy, f = facing(), gx, gy, gz;
            if (gem_pedestal(&gx, &gy, &gz) && world_screen(gx, gy, gz, &sx, &sy)) tap(sx, sy);
            else { to_screen(sinf(f) * 0.4f, cosf(f) * 0.4f, &sx, &sy); tap(sx, sy); }
        }
        else if (in.roll && !prev.roll && field && !talking) roll(in.walk_x, in.walk_y);

    }
    if (g_pos < g_nscript && !*touch) {
        Step s = g_script[g_pos++];
        if ((s.keys & STEP_STOP_IF_REACTED) && (halted() || rd32(G_GAME) != 2 || g_reacted())) script_clear();
        if ((s.keys & STEP_STOP_IF_ROLLING) && link_state() == 4) { script_clear(); s.touch = 0; s.keys = 0; }
        if (s.touch) { *touch = 1; *tx = s.x; *ty = s.y; }
        *keys &= (u16)~(s.keys & 0x3FF);
    } else if (!*touch && (in.walk_x || in.walk_y) && field && act_holding(&in, talking)) {
        g_walk_down = 0;   /* (the stick waits: Link is on his way to act, see act_tap) */
    } else if (!*touch && (in.walk_x || in.walk_y) && field && direct_move() &&
               /* only while the player has Link (PlayerControl +0x7C): in a scene (a locked door
                * opening) the game keeps asking his move state, and the stick made him run on
                * the spot */
               ({ u32 pcx = rd32(G_PLAYER_CTRL); in_ram(pcx) && rd8(pcx + 0x7C); }) &&
               /* nor while he is caught (LinkStateDamage: swallowed by a sandworm, stuck in a gel,
                * frozen): the game wants the stylus rubbed over him ("RUB!"), which the pen walk
                * below does as the stick is shaken; with no pen there was no way out */
               link_state() != 5 && link_state() != 6) {
        /* direct movement (above): no pen. The same ground direction and speed curve as the pen walk
         * below (the stick's x / y are the ground's x / z there too; the pen stood 34 + 56 * tilt px
         * from Link and the game's speed is (distance / 80)^2) */
        float m = sqrtf(in.walk_x * in.walk_x + in.walk_y * in.walk_y);
        float wx = in.walk_x / m, wz = in.walk_y / m;
        if (m > 1) m = 1;
        float d = (34.0f + 56.0f * m) / 80.0f, sp = d * d;
        if (sp > 1) sp = 1;
        g_dm_on = 1; g_dm_speed = (u32)lrintf(sp * 4096.0f); g_walk_last = g_frames;
        g_dm_ang = (u16)(s32)lrintf(atan2f(wx, wz) * (65536.0f / 6.2831853f));
        g_walk_down = 0;
    } else if (!*touch && (in.walk_x || in.walk_y) && field) {
        /* walking: Link walks toward the ground point under the stylus, and his speed
         * comes from how far the stylus is from him ON THE SCREEN (measured: speed
         * grows from ~30 px and is full from ~82 px). So the stylus goes in the
         * direction of the ground point the stick points at, at a screen distance set
         * by how far the stick is pushed: the same speed in every direction (before,
         * a ground distance was used, and north, being farther away in perspective
         * and near the screen's top, came out ~20% slower). */
        float m = sqrtf(in.walk_x * in.walk_x + in.walk_y * in.walk_y);
        float wx = in.walk_x / m, wz = in.walk_y / m;
        if (m > 1) m = 1;
        float sx, sy; to_screen(wx * 3.0f, wz * 3.0f, &sx, &sy);
        float dx = sx - g_lsx, dy = sy - g_lsy, r = sqrtf(dx * dx + dy * dy);
        if (r < 1) r = 1;
        dx /= r; dy /= r;
        float t = 34.0f + 56.0f * m;   /* 90 px at full tilt */
        /* keep the point on the screen without bending the direction, off the corners
         * where the Menu / Items / item buttons are (the top edge is free in the middle) */
        /* upward the room is short (Link stands ~94 px down and runs from ~82 px), so
         * the pen may go right up to the top edge: holding it 30 px clear (as before)
         * left ~65 px, a walk that took seconds to become a run as the camera drew
         * ahead (measured: a touch at y 2 runs within ~15 frames, at y 30 ~85). Only
         * the Menu / Items corners up there are kept clear. */
        if (dx > 0.01f) t = fminf(t, (250 - g_lsx) / dx); else if (dx < -0.01f) t = fminf(t, (5 - g_lsx) / dx);
        if (dy > 0.01f) t = fminf(t, (180 - g_lsy) / dy);
        else if (dy < -0.01f) t = fminf(t, (2 - g_lsy) / dy);
        while (t > 8) {   /* the corner buttons */
            float qx = g_lsx + dx * t, qy = g_lsy + dy * t;
            if (qy < 34 && (qx < 46 || qx > 210)) t -= 2; else break;
        }
        if (t < 8) t = 8;
        { static float fx = -1; if (fx < 0) { const char *e = getenv("PH_WALKPX"); fx = e ? (float)atof(e) : 0; } if (fx > 0 && t > fx) t = fx; }
        *touch = 1; *tx = (int)lroundf(g_lsx + dx * t); *ty = (int)lroundf(g_lsy + dy * t);
        *tx = *tx < 0 ? 0 : *tx > 255 ? 255 : *tx; *ty = *ty < 0 ? 0 : *ty > 191 ? 191 : *ty;
        /* The pen stays down while walking, so a turn of the stick makes it jump. To the
         * game (PlayerControl, ov000 020b0b0c) a stylus that moves fast after being held
         * more than 21 frames is a slash (CheckTouchFast and mTouchSlowDuration > 21), and
         * one released within 21 frames is a tap: so Link swung his sword when the stick
         * changed direction during a walk. A big jump therefore goes: straight there while
         * the touch is young (no slash yet), as a lift and a fresh touch once it is old
         * enough that lifting is no tap, and in between the pen waits a few frames. */
        {   static int ppx, ppy, qx, qy, lift; static u64 ppf, qf;   /* (the pen a frame and two frames ago: the game samples it every other frame) */
            static int jump = -1, nl; if (jump < 0) { const char *e = getenv("PH_JUMPPX"); jump = e ? atoi(e) : 20; e = getenv("PH_LIFTN"); nl = e ? atoi(e) : 4; }
            u32 pc = rd32(G_PLAYER_CTRL); int age = in_ram(pc) ? (s16)rd16(pc + 0x60) : 0;
            int cont = g_walk_down > 0 && g_prev_touch && ppf + 1 == g_frames;
            int dxp = *tx - ppx, dyp = *ty - ppy, dxq = *tx - qx, dyq = *ty - qy;
            int big = dxp * dxp + dyp * dyp > jump * jump || (qf + 2 == g_frames && dxq * dxq + dyq * dyq > jump * jump);
            static int mode = -1; if (mode < 0) { const char *e = getenv("PH_JUMPMODE"); mode = e ? atoi(e) : 0; }
            if (lift > 0) { lift--; *touch = 0; }
            else if (jump > 0 && cont && mode == 1 && (age > 12 || g_walk_down > 12) && (dxp * dxp + dyp * dyp > jump * jump)) {
                /* (tried, PH_JUMPMODE=1: the point slides round Link at most `jump` px a frame,
                 * no new touch. It brought the swings back (12 and 15 in the random-stick test,
                 * 0 with the lift): the game's pen speed reads a back-and-forth of 15 px as 0.9,
                 * so its fast-stroke rule is about direction, not distance) */
                float lx = g_lsx, ly = g_lsy, ax = ppx - lx, ay = ppy - ly, bx = *tx - lx, by = *ty - ly;
                float r0 = sqrtf(ax * ax + ay * ay), r1 = sqrtf(bx * bx + by * by);
                float nx, ny;
                if (r0 < 6 || r1 < 6) {   /* (through the middle: a straight step) */
                    float d = sqrtf((float)(dxp * dxp + dyp * dyp)), t = jump / d;
                    nx = ppx + dxp * t; ny = ppy + dyp * t;
                } else {
                    float a0 = atan2f(ay, ax), da = atan2f(by, bx) - a0;
                    while (da > 3.14159265f) da -= 6.2831853f;
                    while (da < -3.14159265f) da += 6.2831853f;
                    float dist = sqrtf((r1 - r0) * (r1 - r0) + (0.5f * (r0 + r1) * da) * (0.5f * (r0 + r1) * da)), t = dist > jump ? jump / dist : 1;
                    float r = r0 + (r1 - r0) * t, a = a0 + da * t;
                    nx = lx + cosf(a) * r; ny = ly + sinf(a) * r;
                }
                *tx = (int)lroundf(nx); *ty = (int)lroundf(ny);
            }
            else if (jump > 0 && cont && big && mode == 0) {
                /* (the pen's own frames down, g_walk_down, as well as the game's timer: for a frame
                 * or two after a new touch the timer still holds the last touch's age) */
                if (age >= 21 && g_walk_down >= WALK_MIN_DOWN) { lift = nl - 1; *touch = 0; }
                else if (age > 12 || g_walk_down > 12) { *tx = ppx; *ty = ppy; }   /* (wait: too old to jump, too young to lift) */
            }
            if (*touch) { qx = ppx; qy = ppy; qf = ppf; ppx = *tx; ppy = *ty; ppf = g_frames; g_pen_x = *tx; g_pen_y = *ty; } else { g_walk_down = 0; ppf = qf = 0; goto walk_lifted; }
        }
        /* and the game's stroke history (PlayerControl +0xD0 -> TouchGesture: +4 "a circle was
         * drawn", 14 samples at +0x10 / +0x2C / +0x48) is cleared as its ResetTouchHistory
         * (ov000 020a929c) does while the stick walks: a stick spun round fast draws a circle
         * round Link, which is the spin attack. The spin has its own button. */
        {   static int on = -1; if (on < 0) { const char *e = getenv("PH_GESTRESET"); on = !(e && *e == '0'); }
            u32 pc = rd32(G_PLAYER_CTRL), gp = in_ram(pc) ? rd32(pc + 0xD0) : 0, tg = in_ram(gp) ? rd32(gp) : 0;
            if (on && in_ram(tg)) {
                wr8(tg + 4, 0);
                for (int i = 0; i < 14; i++) { wr16(tg + 0x10 + 2 * i, 0); wr16(tg + 0x2C + 2 * i, 0x80); wr16(tg + 0x48 + 2 * i, 0x60); }
            }
        }
        g_walk_down++; g_walk_mark = 1;
        { static int lg = -1; if (lg < 0) lg = getenv("PH_WALKLOG") != NULL;
          if (lg && g_frames % 10 == 0) { u32 pc = rd32(G_PLAYER_CTRL); fprintf(stderr, "[walk] link %.1f,%.1f want %.1f,%.1f r %.1f t %.1f pen %d,%d m %.1f %.1f %.1f %.1f gamedist %.1f\n", g_lsx, g_lsy, sx, sy, r, t, *tx, *ty, g_m[0], g_m[1], g_m[2], g_m[3], in_ram(pc) ? q12(rd32(pc + 0x58)) : -1.0f); } }
        walk_lifted:;
    } else if (!*touch && field && g_walk_down > 0 && g_walk_down < WALK_MAX_HOLD && g_prev_touch &&
               (g_walk_down < WALK_MIN_DOWN || walk_touch_young())) {
        /* the stick let go soon after it began a walk (a flick): lifting the pen now
         * would be a tap, and the game answers a touch released within 21 frames
         * (PlayerControl::IsTappedNow and its kin) by thrusting the sword at that
         * point, throwing what Link carries, picking up or talking. So the pen comes
         * back onto Link (inside his 20 px dead zone: he stops) and stays down until
         * it is no longer a tap; touch actions only come from their buttons. */
        *touch = 1; *tx = (int)lroundf(g_lsx); *ty = (int)lroundf(g_lsy);
        *tx = *tx < 0 ? 0 : *tx > 255 ? 255 : *tx; *ty = *ty < 0 ? 0 : *ty > 191 ? 191 : *ty;
        g_walk_down++; g_walk_mark = 1;
    } else g_walk_down = 0;
    if (!*touch) g_walk_down = 0;
    if (*touch) g_pen_last = g_frames;
    { static int lg = -1; if (lg < 0) lg = getenv("PH_TAPLOG") != NULL;
      if (lg && (*touch || g_prev_touch || g_nscript)) { u32 pc = rd32(0x027E0FB8u); fprintf(stderr, "[pen] f%llu %d %d,%d script %d/%d walk %d age %d lstate %d link %.0f,%.0f speed %.2f slow %d fastt %d fast %d\n", (unsigned long long)g_frames, *touch, *tx, *ty, g_pos, g_nscript, g_walk_down, in_ram(pc) ? (s16)rd16(pc + 0x60) : -1, link_state(), g_lsx, g_lsy, in_ram(pc) ? q12(rd32(pc + 0x5C)) : -1.0f, in_ram(pc) ? (s16)rd16(pc + 0x62) : -1, in_ram(pc) ? (s16)rd16(pc + 0x64) : -1, in_ram(pc) ? rd8(pc + 0x76) : -1); } }
    if (g_name_on && *touch && !g_prev_touch) {   /* Caps and Shift, whoever pressed them */
        const NameKey *k = name_key_at(*tx, *ty);
        if (k && k->c == NK_CAPS) g_caps ^= 1;
        else if (k && k->c == NK_SHIFT) g_shift ^= 1;
        else if (k) g_shift = 0;
    }
    g_assist_mic = mic_value(&in);
    prev = in;
    g_prev_touch = *touch; g_prev_tx = *tx; g_prev_ty = *ty;
}

/* debug: the current targets as text */
int assist_targets_text(char *out, int n) {
    int k = snprintf(out, (size_t)n, "focus %d nav %d:", g_focus, g_nav);
    if (g_pen.on) k += snprintf(out + k, (size_t)(n - k), " pen%d %.0f,%.0f", g_pen.on, g_pen.x, g_pen.y);
    for (int i = 0; i < g_ntg && k < n - 32; i++) k += snprintf(out + k, (size_t)(n - k), " [%d,%d-%d,%d]", g_tg[i].x0, g_tg[i].y0, g_tg[i].x1, g_tg[i].y1);
    return k;
}

/* debug: the target and nearby typed map objects */
int assist_target_text(char *out, int n) {
    int k = snprintf(out, (size_t)n, "tgt %s %08x %.1f,%.1f frames %d state %d prompt %s on %d at %.0f,%.0f why %x", k_verb[g_tgt.verb], g_tgt.ref, g_tgt.x, g_tgt.z, g_tgt_frames, link_state(),
                     g_prompt_verb ? g_prompt_verb : "-", g_prompt_on, g_prompt_x, g_prompt_y, g_prompt_why);
    float px, pz; player_pos(&px, &pz);
    u32 mgr = rd32(0x027E0F68u);
    if (in_ram(mgr)) {
        u32 arr = rd32(mgr + 0xC), cnt = rd32(mgr + 0x10);
        for (u32 i = 0; in_ram(arr) && i < cnt && k < n - 48; i++) {
            u32 o = rd32(arr + 4 * i);
            if (!in_ram(o)) continue;
            float x = q12(rd32(o + 0x18)), z = q12(rd32(o + 0x20));
            if (fabsf(x - px) + fabsf(z - pz) < 4) k += snprintf(out + k, (size_t)(n - k), getenv("PH_OBJALL") ? " [T%d %.1f,%.1f s%u]" : " [T%d %.1f,%.1f]", mapobj_type(o), x, z, rd32(o + 8));
            else if (getenv("PH_OBJALL")) k += snprintf(out + k, (size_t)(n - k), " [T%d s%u %.1f,%.1f]", mapobj_type(o), rd32(o + 8), x, z);   /* (tests: every object, its state) */
            else if (getenv("PH_TGTALL")) {   /* (tests: every readable object on the map, with its facing) */
                int t = mapobj_type(o);
                if (t == 31 || t == 35 || t == 148) k += snprintf(out + k, (size_t)(n - k), " [T%d %.2f,%.2f,%.2f a%d %08x]", t, x, q12(rd32(o + 0x1C)), z, rd8(o + 0x2E) & 15, o);
            }
        }
    }
    return k;
}

/* the port's touch layer for this frame (assist_apply_inner), and whose pen is down (g_walk_pen, above) */
/* No dizziness (Settings > Gameplay, off by default). The game keeps one dizziness meter in Link's roll state
 * (LinkStateRoll +0x12, s16): each roll adds 2 and each spin attack 2 (`LinkStateRoll::func_ov00_020aee58`, USA ov000
 * 020aedf8: a new kind of move starts it again from 0; +0x14 waits 15 frames, then the meter drops by 1 a frame), a
 * chain of spins that reaches its last turn adds 5, and once it is 7 or more the next move makes Link dizzy (the roll
 * state's mode +0x0C 1, `vfunc_20` 020aebb0). A held chain of spins counts its turns at LinkStateItem +0x22 (15 for
 * one spin, 17 for a chain: ov005 02105de8 / 02105e5c) and then ends dizzy. With the setting on, the meter is held
 * at 0 and the turn count under 13 every frame, so rolls and spins go on as long as the buttons are pressed. Both
 * objects are in gLinkStates (re-read each frame: they move between areas). */
int g_no_dizzy;
static void no_dizzy_frame(void) {
    static int env = -1; if (env == -1) { const char *e = getenv("PH_NODIZZY"); env = e ? atoi(e) != 0 : -2; }   /* (tests: 0 / 1) */
    if (env >= 0) g_no_dizzy = env;
    if (!g_no_dizzy || !g_game_ph || gs_mode() != GS_ADVENTURE) return;
    u32 tab = rd32(G_LINK_STATES); if (!in_ram(tab)) return;
    u32 item = rd32(tab + 4 * 1), roll = rd32(tab + 4 * 4);
    if (in_ram(roll) && (s16)rd16(roll + 0x12) > 0) wr16(roll + 0x12, 0);
    if (in_ram(item) && (s16)rd16(item + 0x22) > 12) wr16(item + 0x22, 12);
}
/* Text speed. The player's choice is g_text_speed_pick (the menu's); g_text_speed is what the step's wrap in hle_enh.c
 * reads (core: it stays as it is, so save states carry). Fast / Faster run the message window's step (which writes a
 * few letters a call and goes on over line breaks by itself) again in the same frame. At a page's end the extra calls
 * went on into the next page and wrote its first letters on a fourth line under the full page (a stray mark there), lost
 * when the page turned: "I'll" came out "ll" at Faster and "'ll" at Fast, "The number" "e number" (playtest, the Temple
 * of Courage's tablets and statues). So the gate counts the page's lines (a page starts when the window starts typing,
 * MsgProc +0x122; +0x12C is the next character, in main RAM or in the port's copy of a message with PC wording,
 * mem9.c), and when a line break that can end the page, a code or the text's end is within reach of a frame's extra
 * letters, the window types at the game's own pace until it is passed. The speech boxes (most talk: Tetra, Ciela, the
 * people) hold 2 lines a page, the tablets' and statues' 3; the gate first waited for a third break, so at Faster the
 * talk boxes still lost two letters a page ("ere's no such thing as", "u weren't moving": playtest 2026-12-21, found in
 * 13 of the opening's pages). Any break after a page's first line now counts: on a 3-line page its second line's last
 * letters come at the game's pace too. Skipping a page by a press or a tap was the other way in: see assist_apply. */
extern int g_text_speed;
int g_text_speed_pick;
static int text_ch(u32 p) {   /* a character of the message text, or -1 */
    if (in_ram(p)) return rd16(p);
    if (p - PORTMEM_BASE < PORTMEM_SIZE - 1) return g_portmem[p - PORTMEM_BASE] | g_portmem[p - PORTMEM_BASE + 1] << 8;
    return -1;
}
static void text_speed_frame(void) {
    static int was, lines; static u32 lastp;
    static int env = -2; if (env == -2) { const char *e = getenv("PH_TEXTSPEED"); env = e ? atoi(e) : -1; }   /* (tests) */
    if (env >= 0) g_text_speed_pick = env;
    int sp = g_text_speed_pick;
    u32 mp = msg_proc();
    int typing = mp && rd8(mp + 0x122);
    if (typing) {
        u32 p = rd32(mp + 0x12C);
        if (!was || p < lastp || p - lastp > 0x800) { lines = 0; lastp = p; }   /* a new page (or a jump: start over) */
        for (u32 q = lastp; q < p; q += 2) if (text_ch(q) == 0x0A) lines++;
        lastp = p;
        if (sp) {   /* what this frame's extra calls could reach (typing writes ~2 letters a call; kept wide) */
            int reach = 8 * (sp + 1) + 2, n = lines;
            for (int i = 0; i < reach; i++) {
                int c = text_ch(p + 2u * (u32)i);
                if (c < 0) break;
                if (c == 0x0A) { if (n >= 1) { sp = 0; break; } n++; continue; }   /* (a page can end after its 2nd line) */
                if (c < 0x20 || c == 0x1A) { sp = 0; break; }   /* a code (a page break, a pause, a colour) or the end */
            }
        }
    }
    /* (not typing as the frame starts: a page that starts during it types its first frame at the game's pace; that
     * frame's extra calls would run before any of the page was seen here) */
    if (!typing) sp = 0;
    was = typing;
    g_text_speed = sp;
}
static void aim_pan_frame(void) {   /* (see hle_camera_update) */
    aim_pan_undo();
    if (!(g_aim.on && g_aim.item == 5)) { if (g_pan_hold > 0) g_pan_hold--; else g_pan_tx = g_pan_tz = 0; }
    if (!adventure() || paused()) g_pan_tx = g_pan_tz = 0, g_pan_hold = 0;
    if (g_pan_hold > 0) return;
    g_pan_x += (g_pan_tx - g_pan_x) * 0.12f; g_pan_z += (g_pan_tz - g_pan_z) * 0.12f;
}
static void assist_apply_live(u16 *keys, u16 *ext, int *touch, int *tx, int *ty);
void assist_apply(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {   /* (clips.c: a clip records what this did; a replay puts that in instead) */
    int clips_assist(int phase, u16 *, u16 *, int *, int *, int *);
    if (clips_assist(0, keys, ext, touch, tx, ty)) return;
    assist_apply_live(keys, ext, touch, tx, ty);
    clips_assist(1, keys, ext, touch, tx, ty);
}
static void assist_apply_live(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    int user = *touch;   /* (the mouse or the pointer, before the port's own) */
    text_speed_frame();
    aim_pan_frame();
    no_dizzy_frame();
    g_walk_mark = 0; g_dm_on = 0;
    assist_apply_inner(keys, ext, touch, tx, ty);
    /* (a press or a tap while a page types fills the page at once, in the step's first call, and that frame's extra
     * calls then typed on into the next page: its first letters lost, as the gate above prevents for typing. Seen as
     * the player skips through talk with Action: "ship disappears." then "d it's all because", 32 letters in one frame,
     * 3 frames after a 3-frame tap was let go. So from a button or the pen down until 12 frames after, the window types
     * at the game's pace.) */
    { static u64 input_at; if (*touch || (*keys & 0x3FF) != 0x3FF) input_at = g_frames;
      if (g_text_speed && input_at && g_frames - input_at < 12) g_text_speed = 0; }
    if (*touch) g_walk_pen = !user && g_walk_mark;
    else if (g_pos < g_nscript) g_walk_pen = 0;   /* (a button's script: its lift and strokes are its own) */
}
/* a save state was loaded (state.c): the button layer's memory isn't in states (runtime/link_order.mk), so what
 * was under way here (a gesture half played, the focus) belongs to the moment before the load and goes */
void assist_st_state_loaded(void);
void assist_state_loaded(void) {
    g_nscript = 0; g_pos = 0;
    g_focus = -1;
    g_pan_x = g_pan_z = g_pan_tx = g_pan_tz = 0; g_pan_hold = 0; g_pan_cam = 0; g_pan_dx = g_pan_dz = 0;   /* (the bow's camera pan) */
    memset(&g_sb, 0, sizeof g_sb);   /* (the shipyard board: found again, from its start) */
    /* the sea camera's and the free camera's own state lives here, not in the save state: left as it was, a load (and
     * a clip's replay, which starts with one) went on from the angle of whatever was played after the save */
    {   /* (the follow goes on from the angle in the camera itself, which the state holds: no jump) */
        u32 cam = g_game_ph && course_sea() && in_ram(g_sea_cam) ? g_sea_cam : 0;
        g_sea_follow = cam ? (float)(u16)rd16(cam + 0x226) / 10430.378f : 0; g_sea_follow_on = cam != 0;
    }
    g_sea_yaw = 0; g_sea_cam_turned = 0; g_sea_wrote = g_sea_game = 0;
    g_sea_cam = 0; g_sea_cam_frame = 0; memset(&g_sea, 0, sizeof g_sea); g_sea_lock = 0;
    g_xh.on = 0; g_xh.x = 128; g_xh.y = 80; g_xh.f = 0;
    g_fc_yaw = g_fc_h = g_fc_w = 0; g_fc_ctrl = -1;
    { void tf_state_loaded(void); tf_state_loaded(); }   /* (the text font's place cache: its frames are from later) */
    if (!g_game_ph) assist_st_state_loaded();
}

