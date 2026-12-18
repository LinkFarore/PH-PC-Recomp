/* Texture filters for the 3D drawn on the graphics card (texfilter.c). */
#ifndef TEXFILTER_H
#define TEXFILTER_H
#include <stdint.h>
enum { TF_OFF, TF_SMOOTH, TF_XBR2, TF_XBR3, TF_XBR4, TF_HQ2, TF_HQ3, TF_HQ4, TF_HD4, TF_HD6, TF_COUNT };   /* (the saved setting is the number: add at the end) */
extern const char *const k_tex_filter_names[TF_COUNT];
extern int g_tex_filter;   /* the setting (gl3d.c); TF_OFF draws as the DS does */
int texfilter_scale(int mode);   /* how many times larger the texture is made (1: not at all) */
/* in5: w x h texels, RGBA with 0..31 each (as gl3d.c decodes them); hard_alpha: the DS draws this
 * texture's transparency on / off. Out: a buffer (valid until the next call) of *ow x *oh texels
 * in the same form. wrap: TEXHD_* below, how the texture repeats (HD modes use it at the edges).
 * 0: not enlarged (mode without enlargement, or out of memory). */
int texfilter_run(int mode, const uint8_t *in5, int w, int h, int hard_alpha, int wrap, uint8_t **out5, int *ow, int *oh);
/* The same in the background (one worker thread): the job is copied; tag comes back with the
 * result from texfilter_collect (out5: malloc'd, the caller frees it). 0: not queued. */
int texfilter_async(int mode, const uint8_t *in5, int w, int h, int hard_alpha, int wrap, uint64_t tag);
int texfilter_collect(uint64_t *tag, uint8_t **out5, int *ow, int *oh);
int texfilter_waiting(void);   /* jobs not yet collected (tests wait for 0) */
/* texfilter_hd.c: the port's own "HD" enlargement (rounded shapes, clean edges), ARGB in and out */
enum { TEXHD_WRAP_X = 1, TEXHD_WRAP_Y = 2, TEXHD_MIRROR_X = 4, TEXHD_MIRROR_Y = 8 };
void texhd_scale(const uint32_t *src, int w, int h, int k, int flags, uint32_t *dst);
void texhd_scale_rect(const uint32_t *src, int w, int h, int k, int flags, int rx, int ry, int rw, int rh, uint32_t *dst, int stride);
void texhd_set_tolerance(int t);   /* (tests) */
/* texfilter_hd.c: "Crisp", for text and line art: edges as clean curves (the 2D filter's style 3) */
void texcrisp_scale_rect(const uint32_t *src, int w, int h, int k, int rx, int ry, int rw, int rh, uint32_t *dst, int stride);
#endif
