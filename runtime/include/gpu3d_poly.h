/* The 3D engine's polygon list (gpu3d.c), shared with the GPU renderer (gl3d.c). */
#pragma once
#include "rt.h"
#include "texpack.h"

typedef struct {
    s32 x, y, z, w;      /* clip space */
    s32 r, g, b;         /* 0..31 */
    s32 s, t;            /* 12.4 */
    float sx, sy, sz;    /* screen x, y, depth (24-bit) */
} Vtx;

typedef struct {
    int nv;
    Vtx v[10];
    u32 attr, tex, pltt;
    int translucent;
    float ymin, ymax;
    int wbuffer;
    const TexRepl *repl;   /* a texture pack's picture for this polygon's texture (or NULL) */
    u64 key;               /* what it is, whatever the view (one-camera scenes: gpu3d.c) */
    u8 clipped;
    float vw, vh, vx0, vy0;   /* its viewport, to project it again */
    Vtx in[4]; u8 nin;        /* the polygon before clipping (clip space), for frames made in between (interp3d.c) */
    u16 clip_xw;              /* the width it was clipped to (gpu3d.c g_clip_xw) */
} Poly;
/* gpu3d.c: clip and project `in` (n clip-space vertices) as p was: p's corners, nv, ymin / ymax
 * are replaced. 0 when nothing of it is left. */
int gpu3d_project(Poly *p, const Vtx *in, int n);

/* One high-resolution picture for gl3d_render: the polygons (DS-size screen
 * coordinates, in drawing order), the 3D registers, and where the picture goes. */
typedef struct {
    u32 disp3d;
    int S, ext;                       /* scale, extra columns per side (widescreen) */
    const u8 *regs;                   /* 0x04000300.. (toon, edge, fog, clear tables) */
    u16 (*sample)(const Poly *, s32, s32, int *);   /* the DS texel decoder */
    u64 (*hash)(const Poly *);        /* what the texture looks like */
    u16 *out; u8 *out_alpha; int stride;   /* RGB555 | 0x8000 where drawn; alpha 0..31 */
    int slot;                         /* which of the two pictures (front / back) this is */
    int readback;                     /* 0: leave it on the card (the window is drawn there too) */
} GlFrame;

extern int g_gl3d;              /* setting: draw the high-resolution 3D on the graphics card */
int gl3d_render(const Poly *const *order, int n, const GlFrame *f);   /* 0: not available (use software) */
int gl3d_available(void);       /* -1 not tried yet, 0 no, 1 yes */
const char *gl3d_info(void);    /* the graphics card's name, or why it isn't used */

/* The window drawn with OpenGL (gl3d.c): the game window gets the OpenGL context,
 * the high-resolution 3D is drawn in it and stays on the card, the 2D layers are put
 * back around it by a shader, and the port's overlay goes on top: no picture travels
 * back to the processor and up again. Without it (no OpenGL 3.3, or switched off)
 * SDL's renderer shows pictures composed in memory, as before. */
int glshow_start(void *sdl_window);   /* 1: ready (call once, before anything is drawn) */
int glshow_active(void);
const char *glshow_error(void);
void glshow_begin(int out_w, int out_h);
int glshow_texture(int slot, int w, int h);   /* 1: (re)made, its contents are undefined */
void glshow_upload(int slot, int x, int y, int w, int h, const u32 *argb, int stride);
/* blend: 0 opaque, 1 alpha, 2 premultiplied alpha; alpha 0..255; (sx..sh: the part, pixels) */
void glshow_draw(int slot, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, int blend, int alpha, int smooth);
void glshow_fill(float x, float y, float w, float h, u32 argb);
void glshow_present(void);
void glshow_post_grid(float ox, float oy, float pitch);   /* the screen filters' DS pixel grid: the game picture's top-left (window pixels), window pixels a DS pixel */
int glshow_read(u32 *argb, int w, int h);     /* the picture about to be shown */
/* the main picture at the 3D's resolution: the front 3D picture with the 2D layers
 * around it (lo: the DS-size picture; mk, bl: 4 bytes per pixel, see gpu2d_hd_gl) */
int glshow_hd_compose(int slot, const u32 *lo, int W, int ext, const u8 *mk, const u8 *bl, int *w, int *h, int *scale);
void glshow_hd_draw(float dx, float dy, float dw, float dh, int smooth);
const u32 *glshow_hd_pixels(int *w, int *h);  /* read back (screenshots, thumbnails) */
extern u64 g_hd_cpu_used;
int gl3d_fetch(int slot, u16 *out, u8 *out_alpha, int stride, int *w, int *S, int *ext);
/* the high-resolution 3D pictures are wanted in memory (from now, for a while): brings
 * back any that were kept on the card */
void gpu3d_hd_need(void);
int gl3d_fetch_ds(int slot, int x, int y, int w, int h, u32 *out, size_t cap, int *S_out);
/* A piece of the 3D picture just rendered (DS pixels of the screen; x may run into the
 * widescreen margins), at the best resolution there is, without bringing the whole
 * picture back from the card: each pixel 0xIIRRGGBB, II = 0x80 | polygon ID where
 * something was drawn (0x80 alone when the ID isn't known), 0 where nothing was.
 * The piece is w*S x h*S; 1 and S when it could be had. */
int gpu3d_grab(int x, int y, int w, int h, u32 *out, size_t cap, int *S_out);       /* the last frame something needed the high-resolution 3D in memory */
