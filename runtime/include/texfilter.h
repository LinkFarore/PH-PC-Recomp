/* Texture filters for the 3D drawn on the graphics card (texfilter.c). */
#ifndef TEXFILTER_H
#define TEXFILTER_H
#include <stdint.h>
enum { TF_OFF, TF_SMOOTH, TF_XBR2, TF_XBR3, TF_XBR4, TF_HQ2, TF_HQ3, TF_HQ4, TF_COUNT };
extern const char *const k_tex_filter_names[TF_COUNT];
extern int g_tex_filter;   /* the setting (gl3d.c); TF_OFF draws as the DS does */
int texfilter_scale(int mode);   /* how many times larger the texture is made (1: not at all) */
/* in5: w x h texels, RGBA with 0..31 each (as gl3d.c decodes them); hard_alpha: the DS draws this
 * texture's transparency on / off. Out: a buffer (valid until the next call) of *ow x *oh texels
 * in the same form. 0: not enlarged (mode without enlargement, or out of memory). */
int texfilter_run(int mode, const uint8_t *in5, int w, int h, int hard_alpha, uint8_t **out5, int *ow, int *oh);
#endif
