/* Keyboard bindings (runtime/src/keybind.c): which key does what, changed on the
 * settings menu's Controls page and kept in settings.ini. The names are what the
 * port's prompts and the in-game text show. */
#pragma once

enum {
    KB_UP, KB_DOWN, KB_LEFT, KB_RIGHT,
    KB_ACTION, KB_ROLL, KB_SLASH, KB_SPIN, KB_ITEM, KB_MENU,
    KB_BLOW, KB_LID, KB_MAP, KB_FAST,
    KB_DSA, KB_DSB, KB_DSX, KB_DSY, KB_DSL, KB_DSR, KB_START, KB_SELECT,
    KB_CAML, KB_CAMR, KB_CAMU, KB_CAMD,   /* the free camera (settings) */
    KB_PARTNER,                           /* switch character (PH: Link / Gongoron) */
    KB_TR_FAST, KB_TR_SLOW, KB_TR_LEFT, KB_TR_RIGHT, KB_TR_WHISTLE, KB_TR_CANNON, KB_TR_ROUTE,   /* Spirit Tracks' train (none: as on foot) */
    KB_COUNT
};

extern int g_keybind[KB_COUNT][2];   /* SDL keycodes, two per action (0 = none) */

void keybind_defaults(void);
void keybind_defaults_train(int train);     /* the on-foot keys (0) or the train's (1) back to how the game came */
int keybind_is_train(int action);
const char *keybind_label(int action);       /* "Walk up", "Action", ... */
const char *keybind_name(int action);        /* the key, short: "Space", "F", "Shift" */
const char *keybind_names(int action);       /* both keys: "Right Shift / Backspace" */
const char *keybind_key_name(int keycode);   /* any key, short */
int keybind_is_default(int action);
int keybind_changed(void);                   /* any action off its default */
const char *keybind_default_word(int action);/* the default key's name as the text says it */
const char *keybind_move_name(void);         /* "Arrows", "WASD", or "I J K L" */
void keybind_assign(int action, int keycode);/* swaps with the action that had the key */
int keybind_bindable(int keycode);           /* not Esc or a function key */
/* settings.ini: "key_<action> = <code>[,<code>]" */
const char *keybind_text(const char *tok, int n, int upper);   /* dialogue.txt {K:..} tokens */
int keybind_generation(void);                 /* changes whenever a key does */
void keybind_load(void);
void keybind_store(void);
