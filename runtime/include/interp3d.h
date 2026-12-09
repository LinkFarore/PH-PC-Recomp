/* Frame interpolation for the 3D world (interp3d.c). */
#ifndef INTERP3D_H
#define INTERP3D_H
#include "gpu3d_poly.h"
enum { FR_COUNT = 6 };
extern int g_frame_rate;                       /* setting: index into k_frame_rates (0 = off) */
extern const int k_frame_rates[FR_COUNT];      /* pictures a second (0 = as the game draws) */
extern const char *const k_frame_rate_names[FR_COUNT];
extern u32 g_state_loads;                      /* state.c counts loads */
void interp3d_keep(int slot, const Poly *const *order, int n, const GlFrame *gf);   /* gpu3d.c: a list drawn on the card */
void interp3d_drop(int slot);
void interp3d_reset(void);
int interp3d_interval(void);                   /* frames between the shown 3D picture and the next (0: unknown) */
int interp3d_age(void);                        /* frames since the next one was drawn */
int interp3d_show(double frac);                /* the 3D for a picture frac of a frame into this one: 0 shown, 1 newest, 2 drawn in between (output picture 2) */
#endif
