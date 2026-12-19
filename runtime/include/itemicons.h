/* Item icons drawn from the game's own 3D item models (itemicons.c). */
#pragma once
#include "rt.h"
/* The item-get model Player/get/<model>.nsbmd (with its .nsbtx) drawn into a square picture about `size` pixels
 * across (rounded up to a step of 16; the real size from itemicon_size_of), turned by yaw / pitch / roll (radians)
 * and filling `fit` of it; 0xAARRGGBB, straight alpha. Kept: asking again costs nothing. NULL if it can't be read. */
const u32 *itemicon_get(const char *model, int size, float yaw, float pitch, float roll, float fit);
const u32 *itemicon_spin(const char *model, int size, int step, int steps, float pitch, float fit, int *got);
void itemicon_spin_prefetch(const char *model, int size, int steps, float pitch, float fit, int from);
const u32 *itemicon_spin_ready(const char *model, int size, int step, int steps, float pitch, float fit, int *got);
const u32 *itemicon_spin_now(const char *model, int size, int step, int steps, float pitch, float fit, int *got);
const u32 *itemicon_spin_near(const char *model, int size, int step, int steps, float pitch, float fit, int *got);   /* the nearest drawn angle at or before step */
int itemicon_size_of(const u32 *px);
/* The DS's item pictures on the touch screen this frame that have a model (assist.c), in DS pixels of that screen
 * (the sprite's opaque part), for single.c to draw over. */
typedef struct { int engine, obj, x, y, w, h, pose; const char *model; float yaw, pitch, roll, fit; } IconHit;
enum { ICON_HITS_MAX = 24 };
extern IconHit g_icon_hits[ICON_HITS_MAX]; extern int g_icon_nhits;
extern IconHit g_icon_over[ICON_HITS_MAX]; extern int g_icon_nover;   /* sprites the DS draws over them (counts): drawn again on top */
extern int g_item_icons;   /* setting: 0 off (the DS's pictures), 1 the models */
