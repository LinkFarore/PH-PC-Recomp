/* The settings menu's art from the player's ROM (menuart.c), laid out by single.c skin_draw(). */
#ifndef MENUART_H
#define MENUART_H
#include "rt.h"
/* a piece: 0xAARRGGBB (A 0 or 255); when stretched, the borders l / r / t / b keep their shape and the middle is
 * filled from the piece's plain part mx0..mx1 x my0..my1 (where a word baked into a button isn't) */
typedef struct { u32 *px; int w, h; int l, r, t, b; int mx0, mx1, my0, my1; } MenuPic;
/* What each piece is for (one layout for both games; the pieces and colours are per game):
 *   BACKDROP   the pattern behind everything (tiled at whole-pixel steps)
 *   BOARD      the board the rows sit on
 *   HEADER     the title bar over the board ("Settings" written on it)
 *   TAB / TAB_SEL / BACKBAR   the page buttons stacked on the left, the open page's, and Back below them
 *   STRIP      a row's value strip (between the arrows)
 *   ARROW_L / ARROW_R         the arrows of the other rows; ARROW_LS / ARROW_RS the chosen row's
 *   POINTER    points at the chosen row
 *   HELP / HELPICON           the plaque along the bottom with the chosen row's help, and its icon
 *   SCROLL_UP / SCROLL_DN / THUMB             the scroll bar's buttons and thumb
 *   RETURN     a small "back" picture for the key hints */
enum { MA_BACKDROP, MA_BOARD, MA_HEADER, MA_TAB, MA_TAB_SEL, MA_BACKBAR, MA_STRIP, MA_ARROW_L, MA_ARROW_R,
       MA_ARROW_LS, MA_ARROW_RS, MA_POINTER, MA_HELP, MA_HELPICON, MA_SCROLL_UP, MA_SCROLL_DN, MA_THUMB, MA_RETURN, MA_N };
/* the colours that go with a game's pieces */
typedef struct {
    u32 label, label_rim;            /* a row's name */
    u32 label_sel, label_sel_rim;    /* the chosen row's name */
    u32 value, value_rim;            /* the text on a value strip */
    u32 title, title_rim;            /* "Settings" on the header */
    u32 tab, tab_rim, tab_sel, tab_sel_rim, back, back_rim;
    u32 help, help_title;            /* the help plaque's text */
    u32 band, band_sel;              /* a row's name band and the chosen row's (alpha in the top byte; 0 none) */
    u32 track, hint, hint_rim;       /* the scroll bar's line; the key hints' words */
    float pointer_h;                 /* the pointer's height as a share of a row's */
    int backdrop_mirror;             /* 1: the backdrop repeats mirrored (a pattern with a gradient: no seams) */
} MenuStyle;
int menuart_load(void);              /* once: 1 when every piece was found */
const MenuPic *menuart(int id);      /* NULL until loaded, or if missing */
const MenuStyle *menuart_style(void);
/* Spirit Tracks' train screens (Alfonzo's Arrange Cars, Linebeck's Purchase Car): the game's own pieces, for single.c's
 * train boards. Loaded on first use; NULL for a missing one. */
enum { TA_BG_TRI, TA_PARCH, TA_TRAY, TA_WALL, TA_WINDOW, TA_PLATE, TA_BRICK, TA_CARD,
       TA_TAB0, TA_TABS0 = TA_TAB0 + 4, TA_STRIP = TA_TABS0 + 4, TA_STRIP_SEL, TA_STRIP_OFF, TA_ONTRAIN, TA_OWNED,
       TA_UP, TA_DOWN, TA_THUMB, TA_TRACK, TA_PAY, TA_TREASURE0, TA_DIGIT0 = TA_TREASURE0 + 16, TA_DIGITO0 = TA_DIGIT0 + 10,
       TA_OK = TA_DIGITO0 + 10, TA_QUIT, TA_BACK, TA_N };
int menuart_train_load(void);        /* once: 1 when every piece was found */
const MenuPic *menuart_train(int id);
/* Phantom Hourglass's shipyard (Customize): the game's own pieces, for single.c's shipyard board. Loaded on first use;
 * NULL for a missing one. Kinds and digits in order (the kinds in the game's ShipPart order: anchor, prow, hull, cannon,
 * handrail, wheel, chimney, bridge). */
enum { SA_CORK, SA_CLOTH, SA_FRAME, SA_TILE, SA_STRIP, SA_STRIP_SEL, SA_HEADER, SA_ONSHIP, SA_TIMES,
       SA_KIND0, SA_DIGIT0 = SA_KIND0 + 8, SA_N = SA_DIGIT0 + 10 };
int menuart_ship_load(void);         /* once: 1 when every piece was found */
const MenuPic *menuart_ship(int id);
#endif
