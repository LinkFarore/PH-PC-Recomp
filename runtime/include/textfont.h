/* Text font (textfont.c): the game's letters drawn again in another font at the picture's resolution. */
#pragma once
#include "rt.h"
extern int g_text_font;   /* 0 the game's font, 1 RocknRoll One */
/* a DS letter found in a picture: its pen place and cell top (crop pixels), its widths and baseline, colour, code */
typedef struct { float pen, y, left, gw, adv, chh, base; u32 col; u32 ch; } TfPlaced;
int tf_active(void);
u32 tf_change(void);
int tf_has_char(u32 code);
int tf_prepare(const u32 *src, int sw, int cx, int cy, int cw, int ch, const u32 **clean, const TfPlaced **out);
void tf_draw(u32 *dst, int dw, int dh, int pitch, float k, const TfPlaced *p, int n);
void tf_reset(void);
void tf_state_loaded(void);   /* (the place cache forgotten after a state load) */
int tf_letter(u32 code, float em, float mx, float by, int *x0, int *y0, int *w, int *h, const u8 **cov);
extern float g_tf_em, g_tf_base;
