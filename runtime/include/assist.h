/* Playing without a pointer (runtime/src/assist.c): stick walking anchored on
 * Link, a contextual action button, and stylus gestures / DS gimmicks on buttons. */
#pragma once

typedef struct {
    float walk_x, walk_y;   /* walking direction, -1..1 (screen: +x right, +y down); 0,0 = none */
    int action;             /* talk / check / lift / open / attack; advances dialogue */
    int slash;              /* sword slash forward */
    int roll;
    int spin;               /* spin attack */
    int item;               /* use the equipped item toward the target / facing */
    int blow;               /* microphone (blow out candles, ...) while held */
    int menu;               /* the Menu button */
    float cam_x;            /* camera orbit (at sea), -1..1: right stick / Q, W */
    float cam_y;            /* the free camera on land: up / down (higher-farther / lower-closer) */
    int partner;            /* switch character (PH: Link <-> Gongoron) */
    /* Spirit Tracks' train, by its own keys and buttons (Settings > Controls > Train keys / Train buttons; none
     * bound: the on-foot ones do these): lever up / down, switch left / right, whistle, cannon, Route */
    int tr_fast, tr_slow, tr_left, tr_right, tr_whistle, tr_cannon, tr_route;
} AssistInput;

extern AssistInput g_assist;          /* frontends write it every frame (held state) */
extern int g_assist_mic;              /* read by the ARM7 touch controller (mic channel) */

/* at sea, in the ship's view: the right stick (and Q/W) turn the camera there */
int assist_sea_camera(void);
/* on land with the free camera on (settings), in play: the right stick (and I J K L) move it */
int assist_free_camera(void);
int assist_ship_view(void);   /* View Ship is up: the right stick / camera keys zoom it */
int assist_sea_slow(void);
/* a DS gimmick to prompt for: 1 = mash to shout (level 0..1), 2 = fold to press the chart; 0 none */
int assist_gimmick(float *level);
int assist_tok_timer(u32 *frames_left);   /* the Temple of the Ocean King's sand timer */
/* the file screen's name keyboard is up: typed characters go to it */
int assist_name_entry(void);
void assist_type(int c);   /* a character, '\b' backspace, '\n' OK */

/* called once per frame after the frontends: may replace the touch and add keys */
void assist_apply(unsigned short *keys, unsigned short *ext, int *touch, int *tx, int *ty);
/* Link's position on the touch screen (DS pixels), as last measured */
void assist_link_screen(float *x, float *y);
/* what the action button would do now, for display: "talk", "attack", ... or NULL */
const char *assist_action_hint(void);
/* the answer the action button would pick in a question, as a DS touch point */
int assist_choice(int *x, int *y);
/* the focused thing in a menu (DS rect, and its shift in the widescreen picture) */
int assist_focus(int *x0, int *y0, int *x1, int *y1, int *dx);
/* shops (the ledger, single.c): the wares in list order, the game's own prices
 * (-1: none, sold out), which one is focused / was picked, and whether Buy / Quit
 * are up (focus_btn: 0 Buy, 1 Quit, -1 neither). Returns 0 when not in a shop. */
typedef struct {
    int n, id[16], price[16];
    float sx[16], sy[16];
    u32 actor[16];
    int picked, pick, focus, focus_btn, rupees, talking, still;   /* still: every ware rests in its place */
    int going;   /* a pick on its way (pick is the ware; picked not yet: Buy / Quit aren't up) */
} ShopView;
int assist_shop_view(ShopView *v);
/* Phantom Hourglass's Cyclone Slate by the chart (assist.c): the Golden Frogs on the whole sea (chart pixels of
 * each quadrant, 256 x 192; quadrants 0 SW, 1 NW, 2 SE, 3 NE), which are found, which is chosen; the islands of
 * the quadrants whose chart Link has. Returns 0 when the chooser isn't up. */
typedef struct {
    int n, found[6], sel, quad[6], charts;   /* charts: bit q = that quadrant's chart */
    float x[6], y[6];
    const char *name[6];
    int ni; u8 iq[32], ix[32], iy[32];       /* islands */
    int drawing;                             /* the chooser is put away: the pen (Draw it yourself) */
    int playing;                             /* the chosen frog's symbol is being drawn (or just was) */
} FrogView;
int assist_frog_view(FrogView *v);
int assist_frog_glyph(int i, short (*pts)[2], int max);   /* frog i's symbol, 64 x 64, (-1, -1) lifts the pen */
void assist_frog_click(int what);   /* 0..5: that frog; -1: Draw it yourself / Choose a frog */
void assist_shop_click(int what);   /* 0..15: that ware; 100 Buy; 101 Quit / put back */
extern int g_shop_ledger;           /* the ledger is on screen (single.c, each frame) */
int assist_nav_active(void);   /* menu focus is on (the compositor renders backgrounds for it) */
/* what Action would do and where: the anchor above the target (DS touch-screen
 * pixels; may lie in the widescreen margins) and the verb ("Speak", "Lift", ...) */
int assist_prompt(float *x, float *y, const char **verb);
/* the game's switch-character button is on the touch screen (PH: the Gongoron / Link icon at
 * the top of the screen in the Goron Temple): 1, and *partner_now = 1 while Gongoron is played */
int assist_partner_icon(int *partner_now);
/* aiming an item (item button held): the reticle or the path's head on the touch
 * screen (DS pixels); path = the boomerang / bombchu path being drawn */
int assist_aim(float *x, float *y, int *path);
/* the torch painting (Isle of Ember) is up close: 1, with the marks made so far
 * (0..3) and whether it waits for another */
int assist_mark_scene(int *made, int *marking);
/* the map pen (drawing on the map without a pointer): cursor, pen down, a straight
 * line being placed (from lx,ly); DS touch-screen pixels */
int assist_pen(float *x, float *y, int *drawing, int *line, float *lx, float *ly);
