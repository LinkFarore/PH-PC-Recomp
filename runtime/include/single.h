/* Single-screen presentation (runtime/src/single.c). */
#pragma once
#include <stdint.h>
extern int g_single;
void single_init(int canvas_w, int canvas_h);
void single_compose(void);                       /* after the frame is rendered */
const uint32_t *single_canvas(int *w, int *h);   /* ARGB */
const char *single_context(void);                /* name of the layout chosen */
void single_set_peek(int on);                    /* the map key: hold = big map, tap = corner map on/off */
int single_minimap_hidden(void);
/* canvas point -> DS touch-screen point; 0 if the point is not over the touch screen */
int single_touch(float cx, float cy, int *tx, int *ty);
int single_map_icon(void);                       /* a message is showing the "look at your map" icon */

/* the port's HUD (Map, minimap Hide/Show): a mouse click on it, canvas pixels; 1 = taken */
int single_click(float cx, float cy);
int single_hud_keys(void);   /* DS key bits the HUD presses this frame (Map: D-pad down) */
