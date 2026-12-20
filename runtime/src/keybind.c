/* Keyboard bindings: which key does what (keybind.h). The frontend looks keys up
 * here; the port's prompts (single.c) and the in-game text (dialogue.c) name the
 * keys from here, so a changed key shows up everywhere it is mentioned. */
#include <ctype.h>
#include "rt.h"
#include "keybind.h"
#include "settings.h"
#ifdef PH_SDL
#include <SDL2/SDL.h>
#define K_SPACE SDLK_SPACE
#define K_LSHIFT SDLK_LSHIFT
#define K_RSHIFT SDLK_RSHIFT
#define K_BACKSPACE SDLK_BACKSPACE
#define K_RETURN SDLK_RETURN
#define K_TAB SDLK_TAB
#define K_UP SDLK_UP
#define K_DOWN SDLK_DOWN
#define K_LEFT SDLK_LEFT
#define K_RIGHT SDLK_RIGHT
#define K_BACKQUOTE SDLK_BACKQUOTE
#else   /* the same values as SDL's keycodes */
#define K_SPACE ' '
#define K_LSHIFT ((1 << 30) | 225)
#define K_RSHIFT ((1 << 30) | 229)
#define K_BACKSPACE '\b'
#define K_RETURN '\r'
#define K_TAB '\t'
#define K_UP ((1 << 30) | 82)
#define K_DOWN ((1 << 30) | 81)
#define K_LEFT ((1 << 30) | 80)
#define K_RIGHT ((1 << 30) | 79)
#define K_BACKQUOTE '`'
#endif

int g_keybind[KB_COUNT][2];
static int g_gen = 1;   /* bumped whenever a key changes: the in-game text is rebuilt */
int keybind_generation(void) { return g_gen; }

static const struct { const char *label, *ini; int k0, k1; const char *word; } k_def[KB_COUNT] = {
    [KB_UP] = {"Walk up", "up", K_UP, 0, "Up"},
    [KB_DOWN] = {"Walk down", "down", K_DOWN, 0, "Down"},
    [KB_LEFT] = {"Walk left", "left", K_LEFT, 0, "Left"},
    [KB_RIGHT] = {"Walk right", "right", K_RIGHT, 0, "Right"},
    [KB_ACTION] = {"Action (talk, open, lift)", "action", K_SPACE, 0, "Space"},
    [KB_ROLL] = {"Roll / back", "roll", K_LSHIFT, 0, "Shift"},
    [KB_SLASH] = {"Sword slash", "slash", 'f', 0, "F"},
    [KB_SPIN] = {"Spin attack", "spin", 'g', 0, "G"},
    [KB_ITEM] = {"Use the item", "item", 'e', 0, "E"},
    [KB_MENU] = {"Menu", "menu", K_TAB, 0, "Tab"},
    [KB_BLOW] = {"Blow (microphone)", "blow", 'b', 0, "B"},
    [KB_LID] = {"Close the DS lid", "lid", 'c', 0, "C"},
    [KB_MAP] = {"Corner map / map peek", "map_peek", 'm', 0, "M"},
    [KB_FAST] = {"Fast-forward (hold)", "fast_forward", K_BACKQUOTE, 0, "`"},
    [KB_DSA] = {"DS A (item bar)", "ds_a", 'x', 0, "X"},
    [KB_DSB] = {"DS B (map)", "ds_b", 'z', 0, "Z"},
    [KB_DSX] = {"DS X", "ds_x", 's', 0, "S"},
    [KB_DSY] = {"DS Y", "ds_y", 'a', 0, "A"},
    [KB_DSL] = {"DS L (sea camera)", "ds_l", 'q', 0, "Q"},
    [KB_DSR] = {"DS R (sea camera)", "ds_r", 'w', 0, "W"},
    [KB_START] = {"DS Start", "ds_start", K_RETURN, 0, "Enter"},
    [KB_SELECT] = {"DS Select", "ds_select", K_RSHIFT, K_BACKSPACE, "Select"},
    [KB_CAML] = {"Free camera left", "camera_left", 'j', 0, "J"},
    [KB_CAMR] = {"Free camera right", "camera_right", 'l', 0, "L"},
    [KB_CAMU] = {"Free camera lower / closer", "camera_up", 'i', 0, "I"},
    [KB_CAMD] = {"Free camera higher / farther", "camera_down", 'k', 0, "K"},
    [KB_PARTNER] = {"Switch character (Gongoron)", "partner", 'r', 0, "R"},
    [KB_TR_FAST] = {"Lever up (faster)", "train_faster", 0, 0, ""},
    [KB_TR_SLOW] = {"Lever down (slower, reverse)", "train_slower", 0, 0, ""},
    [KB_TR_LEFT] = {"Switch the track left", "train_left", 0, 0, ""},
    [KB_TR_RIGHT] = {"Switch the track right", "train_right", 0, 0, ""},
    [KB_TR_WHISTLE] = {"Whistle (hold)", "train_whistle", 0, 0, ""},
    [KB_TR_CANNON] = {"Cannon", "train_cannon", 0, 0, ""},
    [KB_TR_ROUTE] = {"Route (rail map)", "train_route", 0, 0, ""},
};
/* The train's own keys (Spirit Tracks): unbound, the on-foot keys drive the train as before; bound, that key does the
 * train's job while the train is driven and its on-foot job everywhere else. So binding a train key takes nothing
 * from the on-foot keys, and the other way round (keybind_assign swaps only within one group). Phantom Tracks has
 * the same; asked for 2026-12-19. */
int keybind_is_train(int a) { return a >= KB_TR_FAST && a <= KB_TR_ROUTE; }
void keybind_defaults_train(int train) {
    g_gen++;
    for (int i = 0; i < KB_COUNT; i++) if (keybind_is_train(i) == !!train) { g_keybind[i][0] = k_def[i].k0; g_keybind[i][1] = k_def[i].k1; }
}

void keybind_defaults(void) {
    g_gen++;
    for (int i = 0; i < KB_COUNT; i++) { g_keybind[i][0] = k_def[i].k0; g_keybind[i][1] = k_def[i].k1; }
}
static void init_once(void) { static int done; if (!done) { done = 1; keybind_defaults(); } }

const char *keybind_label(int a) {
    extern int g_game_ph;   /* (the partner key: Phantom Hourglass's Gongoron, Spirit Tracks' Phantom Zelda) */
    if (a == KB_PARTNER && !g_game_ph) return "Phantom Zelda";
    return a >= 0 && a < KB_COUNT ? k_def[a].label : "";
}
const char *keybind_default_word(int a) { return a >= 0 && a < KB_COUNT ? k_def[a].word : ""; }

const char *keybind_key_name(int k) {
    static char b[8][24]; static int r;
    char *o = b[r++ & 7];
    if (!k) return "(none)";
    if (k >= 'a' && k <= 'z') { o[0] = (char)toupper(k); o[1] = 0; return o; }
    if (k > ' ' && k < 127) { o[0] = (char)k; o[1] = 0; return o; }
    if (k == K_SPACE) return "Space";
    if (k == K_LSHIFT) return "Shift";
    if (k == K_RSHIFT) return "Right Shift";
    if (k == K_BACKSPACE) return "Backspace";
    if (k == K_RETURN) return "Enter";
    if (k == K_TAB) return "Tab";
    if (k == K_UP) return "Up";
    if (k == K_DOWN) return "Down";
    if (k == K_LEFT) return "Left";
    if (k == K_RIGHT) return "Right";
#ifdef PH_SDL
    if (k == SDLK_LCTRL) return "Ctrl";
    if (k == SDLK_RCTRL) return "Right Ctrl";
    if (k == SDLK_LALT) return "Alt";
    if (k == SDLK_RALT) return "Right Alt";
    const char *n = SDL_GetKeyName((SDL_Keycode)k);
    if (n && *n) { snprintf(o, 24, "%s", n); if (!strncmp(o, "Keypad ", 7)) { memmove(o + 3, o + 7, strlen(o + 7) + 1); memcpy(o, "Num", 3); } return o; }
#endif
    snprintf(o, 24, "key %d", k);
    return o;
}
const char *keybind_name(int a) { init_once(); return a >= 0 && a < KB_COUNT ? keybind_key_name(g_keybind[a][0]) : ""; }
const char *keybind_names(int a) {
    static char b[2][64]; static int r; char *o = b[r++ & 1];
    init_once();
    if (g_keybind[a][1]) snprintf(o, 64, "%s / %s", keybind_key_name(g_keybind[a][0]), keybind_key_name(g_keybind[a][1]));
    else snprintf(o, 64, "%s", keybind_key_name(g_keybind[a][0]));
    return o;
}
int keybind_is_default(int a) { init_once(); return g_keybind[a][0] == k_def[a].k0 && g_keybind[a][1] == k_def[a].k1; }
int keybind_changed(void) { for (int i = 0; i < KB_COUNT; i++) if (!keybind_is_default(i)) return 1; return 0; }
const char *keybind_move_name(void) {
    init_once();
    int u = g_keybind[KB_UP][0], d = g_keybind[KB_DOWN][0], l = g_keybind[KB_LEFT][0], r = g_keybind[KB_RIGHT][0];
    if (u == K_UP && d == K_DOWN && l == K_LEFT && r == K_RIGHT) return "Arrows";
    if (u == 'w' && l == 'a' && d == 's' && r == 'd') return "WASD";
    static char b[48];
    snprintf(b, sizeof b, "%s %s %s %s", keybind_key_name(u), keybind_key_name(l), keybind_key_name(d), keybind_key_name(r));
    return b;
}
int keybind_bindable(int k) {
#ifdef PH_SDL
    if (k == SDLK_ESCAPE || (k >= SDLK_F1 && k <= SDLK_F12)) return 0;
#endif
    return k != 0;
}
void keybind_assign(int a, int k) {
    init_once();
    if (a < 0 || a >= KB_COUNT || !keybind_bindable(k)) return;
    int old = g_keybind[a][0];
    for (int i = 0; i < KB_COUNT; i++) {
        if (i == a || keybind_is_train(i) != keybind_is_train(a)) continue;   /* (the train's keys and the on-foot ones apart) */
        if (g_keybind[i][0] == k) {   /* the action that had the key gets this one's old key */
            g_keybind[i][0] = old ? old : g_keybind[i][1];
            if (g_keybind[i][1] == g_keybind[i][0]) g_keybind[i][1] = 0;
        }
        if (g_keybind[i][1] == k) g_keybind[i][1] = 0;
    }
    g_keybind[a][0] = k; g_keybind[a][1] = 0;
    g_gen++;
}

void keybind_load(void) {
    init_once();
    for (int i = 0; i < KB_COUNT; i++) {
        char key[40]; snprintf(key, sizeof key, "key_%s", k_def[i].ini);
        const char *v = setting_get(key, NULL);
        if (!v || !*v) continue;
        int a = 0, b = 0;
        if (sscanf(v, "%d,%d", &a, &b) >= 1 && (keybind_bindable(a) || (a == 0 && keybind_is_train(i)))) { g_keybind[i][0] = a; g_keybind[i][1] = keybind_bindable(b) ? b : 0; g_gen++; }
    }
}
void keybind_store(void) {
    init_once();
    for (int i = 0; i < KB_COUNT; i++) {
        char key[40], val[40]; snprintf(key, sizeof key, "key_%s", k_def[i].ini);
        if (g_keybind[i][1]) snprintf(val, sizeof val, "%d,%d", g_keybind[i][0], g_keybind[i][1]);
        else snprintf(val, sizeof val, "%d", g_keybind[i][0]);
        setting_set(key, val);
    }
}

/* the in-game text's key tokens (dialogue.txt): {K:slash} -> "F", {KU:action} -> "SPACE",
 * and phrases for the walking keys */
const char *keybind_text(const char *tok, int n, int upper) {
    static char b[64];
    init_once();
    const char *r = NULL;
    int arrows = !strcmp(keybind_move_name(), "Arrows");
    if (n == 8 && !strncmp(tok, "movekeys", 8)) {
        if (arrows) r = "arrow keys";
        else { snprintf(b, sizeof b, "%s keys", keybind_move_name()); r = b; }
    } else if (n == 7 && !strncmp(tok, "movekey", 7)) r = arrows ? "arrow key" : "key";
    else if (n == 7 && !strncmp(tok, "downkey", 7)) {
        if (g_keybind[KB_DOWN][0] == K_DOWN) r = "Down arrow key";
        else { snprintf(b, sizeof b, "%s key", keybind_name(KB_DOWN)); r = b; }
    } else
        for (int i = 0; i < KB_COUNT; i++)
            if ((int)strlen(k_def[i].ini) == n && !strncmp(tok, k_def[i].ini, (size_t)n)) { r = keybind_name(i); break; }
    if (!r) return NULL;
    if (r != b) { snprintf(b, sizeof b, "%s", r); r = b; }
    if (upper) for (char *q = b; *q; q++) *q = (char)toupper((unsigned char)*q);
    return b;
}
