/* Controller bindings (runtime/src/padbind.c): which button does what, changed on the
 * settings menu's Controls page and kept in settings.ini. The port's prompts and the
 * in-game text name the buttons from here. */
#pragma once

/* buttons: SDL_GameControllerButton values 0..14, then the two triggers */
enum { PS_A, PS_B, PS_X, PS_Y, PS_BACK, PS_GUIDE, PS_START, PS_LS, PS_RS, PS_LB, PS_RB,
       PS_DUP, PS_DDOWN, PS_DLEFT, PS_DRIGHT, PS_LT, PS_RT, PS_COUNT };

enum {
    PB_ACTION, PB_ROLL, PB_SLASH, PB_SPIN, PB_ITEM, PB_ITEMBAR, PB_MENU, PB_START,
    PB_BLOW, PB_MAP, PB_FAST, PB_TAP, PB_LID, PB_UP, PB_DOWN, PB_LEFT, PB_RIGHT,
    PB_PARTNER,   /* switch character (PH: Link / Gongoron); shares D-pad up, which it takes only while the game shows its switch button */
    PB_TR_FAST, PB_TR_SLOW, PB_TR_LEFT, PB_TR_RIGHT, PB_TR_WHISTLE, PB_TR_CANNON, PB_TR_ROUTE,   /* Spirit Tracks' train (none: as on foot) */
    PB_COUNT
};

extern int g_padbind[PB_COUNT][2];   /* one button, or two held together ([1] = -1: one) */
/* Nintendo layout (Settings > Controls > Switch pad layout): on a Switch pad the face buttons
 * are taken by their printed letters, so PS_A is the right button (A); the frontend swaps
 * A<->B and X<->Y for such pads, and the names here follow */
extern int g_pad_ns_layout;
void padbind_set_ns_layout(int on);

void padbind_defaults(void);
void padbind_defaults_train(int train);   /* the on-foot buttons (0) or the train's (1) back to how the game came */
int padbind_is_train(int action);
const char *padbind_label(int action);
const char *padbind_button_name(int button, int ps);   /* ps: 0 Xbox "A" "LB", 1 PlayStation "×" "L1", 2 Nintendo "B" "L" */
const char *padbind_name(int action, int ps);           /* "A", "LB+RB" */
int padbind_face(int action);                            /* the face button (PS_A..PS_Y) it is on, else -1 */
int padbind_changed(void);
int padbind_generation(void);
const char *padbind_token(const char *tok, int n, int ps);   /* dialogue {A} ... -> the button now doing that job */
void padbind_assign(int action, int button);
/* held[PS_COUNT] -> on[PB_COUNT]; chords first, their buttons then do nothing else.
 * reserved[]: buttons already taken (the settings menu's Back + Start) */
void padbind_resolve(const int *held, const int *reserved, int *on);
void padbind_load(void);
void padbind_store(void);
