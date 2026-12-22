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
/* Drawn ahead by two worker threads (a board's pictures it may show next); itemicon_get_ready returns the kept picture or
 * NULL (asking for it ahead), never drawing on the caller's thread. */
void itemicon_prefetch(const char *model, int size, float yaw, float pitch, float roll, float fit);
const u32 *itemicon_get_ready(const char *model, int size, float yaw, float pitch, float roll, float fit);
u32 itemicon_generation(void);   /* counts pictures finished in the background (still pictures, whole trains) */
/* A whole train (Spirit Tracks) from its four part models: sty[4] the cars' styles (engine, cannon, passenger car, freight
 * car; 0-7, -1 none), sil a bit per car drawn as a silhouette, glow a car with a gold halo (-1 none); w x h pixels (rounded
 * up to steps of 8: itemicon_train_size), one scale and place for every train. Drawn in the background: *ready 0 while
 * the last picture of that size is shown instead; NULL until one is drawn. Part models are "train:KIND_STYLE"
 * (loco / cann / pass / flat, lord .. gold) for itemicon_get and the turning pictures. */
const u32 *itemicon_train(const int sty[4], int sil, int glow, int w, int h, float yaw, float pitch, int *ready);
void itemicon_train_size(int *w, int *h);
/* The DS's item pictures on the touch screen this frame that have a model (assist.c), in DS pixels of that screen
 * (the sprite's opaque part), for single.c to draw over. */
typedef struct { int engine, obj, x, y, w, h, pose; const char *model; float yaw, pitch, roll, fit; u8 attr[6]; } IconHit;   /* attr: the sprite's OAM words when found */
enum { ICON_HITS_MAX = 24 };
extern IconHit g_icon_hits[ICON_HITS_MAX]; extern int g_icon_nhits;
extern IconHit g_icon_over[ICON_HITS_MAX]; extern int g_icon_nover;   /* sprites the DS draws over them (counts): drawn again on top */
extern int g_item_icons;   /* setting: 0 off (the DS's pictures), 1 the models */
int itemicon_failed(const char *model, int size);   /* tried, and couldn't be drawn */
