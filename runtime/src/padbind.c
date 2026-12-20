/* Controller bindings (padbind.h). The defaults are the layout the port came with:
 * A action, B roll, X slash, Y spin, RB item, LB item bar, Back menu, Start start,
 * L3 blow, R3 map, LT fast-forward, RT pointer tap, LB+RB the lid, the D-pad the DS's. */
#include "rt.h"
#include "padbind.h"
#include "settings.h"

int g_padbind[PB_COUNT][2];
static int g_gen = 1;
int g_pad_ns_layout;   /* Switch pads: face buttons by label (A right) instead of by place */
void padbind_set_ns_layout(int on) { if (on != g_pad_ns_layout) { g_pad_ns_layout = on; g_gen++; } }   /* (the text names them again) */

static const struct { const char *label, *ini; int b0, b1; } k_def[PB_COUNT] = {
    [PB_ACTION] = {"Action (talk, open, lift)", "action", PS_A, -1},
    [PB_ROLL] = {"Roll / back", "roll", PS_B, -1},
    [PB_SLASH] = {"Sword slash", "slash", PS_X, -1},
    [PB_SPIN] = {"Spin attack", "spin", PS_Y, -1},
    [PB_ITEM] = {"Use the item", "item", PS_RB, -1},
    [PB_ITEMBAR] = {"Item bar (DS A)", "item_bar", PS_LB, -1},
    [PB_MENU] = {"Menu", "menu", PS_BACK, -1},
    [PB_START] = {"DS Start (pause, save)", "start", PS_START, -1},
    [PB_BLOW] = {"Blow (microphone)", "blow", PS_LS, -1},
    [PB_MAP] = {"Corner map / map peek", "map_peek", PS_RS, -1},
    [PB_FAST] = {"Fast-forward (hold)", "fast_forward", PS_LT, -1},
    [PB_TAP] = {"Pointer tap", "pointer_tap", PS_RT, -1},
    [PB_LID] = {"Close the DS lid", "lid", PS_LB, PS_RB},
    [PB_UP] = {"D-pad up", "up", PS_DUP, -1},
    [PB_DOWN] = {"D-pad down (map)", "down", PS_DDOWN, -1},
    [PB_LEFT] = {"D-pad left", "left", PS_DLEFT, -1},
    [PB_RIGHT] = {"D-pad right", "right", PS_DRIGHT, -1},
    [PB_PARTNER] = {"Switch character (Gongoron)", "partner", PS_DUP, -1},
    [PB_TR_FAST] = {"Lever up (faster)", "train_faster", -1, -1},
    [PB_TR_SLOW] = {"Lever down (slower, reverse)", "train_slower", -1, -1},
    [PB_TR_LEFT] = {"Switch the track left", "train_left", -1, -1},
    [PB_TR_RIGHT] = {"Switch the track right", "train_right", -1, -1},
    [PB_TR_WHISTLE] = {"Whistle (hold)", "train_whistle", -1, -1},
    [PB_TR_CANNON] = {"Cannon", "train_cannon", -1, -1},
    [PB_TR_ROUTE] = {"Route (rail map)", "train_route", -1, -1},
};
/* the train's own buttons (as keybind.c's train keys: unbound, the on-foot buttons drive the train) */
int padbind_is_train(int a) { return a >= PB_TR_FAST && a <= PB_TR_ROUTE; }
void padbind_defaults_train(int train) {
    for (int i = 0; i < PB_COUNT; i++) if (padbind_is_train(i) == !!train) { g_padbind[i][0] = k_def[i].b0; g_padbind[i][1] = k_def[i].b1; }
    g_gen++;
}

void padbind_defaults(void) {
    for (int i = 0; i < PB_COUNT; i++) { g_padbind[i][0] = k_def[i].b0; g_padbind[i][1] = k_def[i].b1; }
    g_gen++;
}
static void init_once(void) { static int done; if (!done) { done = 1; padbind_defaults(); } }
int padbind_generation(void) { init_once(); return g_gen; }
const char *padbind_label(int a) {
    extern int g_game_ph;   /* (the partner key: Phantom Hourglass's Gongoron, Spirit Tracks' Phantom Zelda) */
    if (a == PB_PARTNER && !g_game_ph) return "Phantom Zelda";
    return a >= 0 && a < PB_COUNT ? k_def[a].label : "";
}

const char *padbind_button_name(int b, int ps) {
    static const char *xb[PS_COUNT] = {"A", "B", "X", "Y", "Back", "Guide", "Start", "L3", "R3", "LB", "RB", "Up", "Down", "Left", "Right", "LT", "RT"};
    static const char *pl[PS_COUNT] = {"\xc3\x97", "\xe2\x97\x8b", "\xe2\x96\xa1", "\xe2\x96\xb3", "Create", "PS", "Options", "L3", "R3", "L1", "R1",
                                       "Up", "Down", "Left", "Right", "L2", "R2"};
    /* Nintendo: the port reads buttons by place (SDL's positional mapping), so the bottom
     * face button, Xbox's A, is the one labelled B on a Switch pad, and so on round */
    static const char *ns[PS_COUNT] = {"B", "A", "Y", "X", "-", "Home", "+", "LS", "RS", "L", "R",
                                       "Up", "Down", "Left", "Right", "ZL", "ZR"};
    /* with the Nintendo layout on (frontend_sdl.c swaps a Switch pad's face buttons), the
     * button doing Xbox A's job is the one printed A, and so on */
    static const char *nsl[4] = {"A", "B", "X", "Y"};
    if (b < 0 || b >= PS_COUNT) return "-";
    if (ps == 2 && g_pad_ns_layout && b <= PS_Y) return nsl[b];
    return ps == 2 ? ns[b] : ps ? pl[b] : xb[b];
}
const char *padbind_name(int a, int ps) {
    static char buf[4][32]; static int r; char *o = buf[r++ & 3];
    init_once();
    if (a < 0 || a >= PB_COUNT) return "";
    if (g_padbind[a][1] >= 0) snprintf(o, 32, "%s+%s", padbind_button_name(g_padbind[a][0], ps), padbind_button_name(g_padbind[a][1], ps));
    else snprintf(o, 32, "%s", padbind_button_name(g_padbind[a][0], ps));
    return o;
}
int padbind_face(int a) {
    init_once();
    return a >= 0 && a < PB_COUNT && g_padbind[a][1] < 0 && g_padbind[a][0] >= PS_A && g_padbind[a][0] <= PS_Y ? g_padbind[a][0] : -1;
}
int padbind_changed(void) {
    init_once();
    for (int i = 0; i < PB_COUNT; i++) if (g_padbind[i][0] != k_def[i].b0 || g_padbind[i][1] != k_def[i].b1) return 1;
    return 0;
}
/* the dialogue's button tokens name a job by its default button: {A} is the action
 * button, {RB} the item button ... */
const char *padbind_token(const char *tok, int n, int ps) {
    static const struct { const char *t; int a; } m[] = {
        {"A", PB_ACTION}, {"B", PB_ROLL}, {"X", PB_SLASH}, {"Y", PB_SPIN}, {"LB", PB_ITEMBAR}, {"RB", PB_ITEM},
        {"LT", PB_FAST}, {"RT", PB_TAP}, {"BACK", PB_MENU}, {"START", PB_START}, {"L3", PB_BLOW}, {"R3", PB_MAP}, {"PARTNER", PB_PARTNER},
    };
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++)
        if ((int)strlen(m[i].t) == n && !strncmp(tok, m[i].t, (size_t)n)) {
            int b0 = g_padbind[m[i].a][0];
            if (g_padbind[m[i].a][1] < 0 && b0 >= PS_DUP && b0 <= PS_DRIGHT) {   /* "Up" alone reads oddly in a sentence */
                static char d[24]; snprintf(d, sizeof d, "D-pad %s", padbind_button_name(b0, ps)); return d;
            }
            return padbind_name(m[i].a, ps);
        }
    return NULL;
}
void padbind_assign(int a, int b) {
    init_once();
    if (a < 0 || a >= PB_COUNT || b < 0 || b >= PS_COUNT || b == PS_GUIDE) return;
    int o0 = g_padbind[a][0], o1 = g_padbind[a][1];
    for (int i = 0; i < PB_COUNT; i++) {   /* the single-button action that had it gets this one's old button (in its own group:
                                            * the train's buttons and the on-foot ones apart) */
        if (i == a || g_padbind[i][1] >= 0 || padbind_is_train(i) != padbind_is_train(a)) continue;
        if (g_padbind[i][0] == b) { g_padbind[i][0] = o1 >= 0 ? -1 : o0; }
    }
    g_padbind[a][0] = b; g_padbind[a][1] = -1;
    g_gen++;
}
void padbind_resolve(const int *held, const int *reserved, int *on) {
    init_once();
    int used[PS_COUNT];
    for (int b = 0; b < PS_COUNT; b++) used[b] = reserved && reserved[b];
    for (int a = 0; a < PB_COUNT; a++) on[a] = 0;
    for (int a = 0; a < PB_COUNT; a++) {
        int b0 = g_padbind[a][0], b1 = g_padbind[a][1];
        if (b1 < 0 || b0 < 0) continue;
        if (held[b0] && held[b1] && !used[b0] && !used[b1]) { on[a] = 1; used[b0] = used[b1] = 2; }
    }
    for (int a = 0; a < PB_COUNT; a++) {
        int b0 = g_padbind[a][0];
        if (g_padbind[a][1] >= 0 || b0 < 0) continue;
        if (held[b0] && !used[b0]) on[a] = 1;
    }
}
void padbind_load(void) {
    init_once();
    for (int i = 0; i < PB_COUNT; i++) {
        char key[40]; snprintf(key, sizeof key, "pad_%s", k_def[i].ini);
        const char *v = setting_get(key, NULL);
        if (!v || !*v) continue;
        int a = -1, b = -1;
        if (sscanf(v, "%d,%d", &a, &b) >= 1 && a >= -1 && a < PS_COUNT && b >= -1 && b < PS_COUNT) { g_padbind[i][0] = a; g_padbind[i][1] = b; g_gen++; }
    }
}
void padbind_store(void) {
    init_once();
    for (int i = 0; i < PB_COUNT; i++) {
        char key[40], val[24]; snprintf(key, sizeof key, "pad_%s", k_def[i].ini);
        snprintf(val, sizeof val, "%d,%d", g_padbind[i][0], g_padbind[i][1]);
        setting_set(key, val);
    }
}
