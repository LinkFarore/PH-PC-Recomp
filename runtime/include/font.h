/* The game's dialogue font, read from the ROM (runtime/src/font.c). */
#pragma once
#include "arm.h"

typedef struct {
    int w, h;              /* cell size */
    int left, width, adv;  /* CWDH */
    u8 cov[32 * 32];       /* coverage 0..255, row stride 32 */
} FontGlyph;

int font_glyph(u32 code, FontGlyph *out);   /* 0 if the font has no such glyph */
int font_text_width(const char *utf8);      /* font pixels */
int font_line_height(void);
u32 font_next(const char **utf8);
