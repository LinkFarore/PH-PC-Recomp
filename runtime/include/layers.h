/* Layer jobs for the single-screen compositor (see gpu2d.c). */
#pragma once
#include <stdint.h>
#define MAX_LAYER_JOBS 20
typedef struct {
    int engine;          /* 0 = engine A, 1 = engine B */
    int layers;          /* bits 0-3 BG0-BG3 (BG0 = 3D on engine A when 3D is on), bit 4 OBJ */
    int wide;            /* 1: at the widescreen width (if widescreen is on this frame) */
    int opaque;          /* 1: keep the backdrop (alpha 255 everywhere) */
    int nobitmap;        /* 1: leave out bitmap sprites and bitmap BGs (display capture output) */
    uint32_t *out;       /* 512 x 192 ARGB; alpha 0 where only the backdrop shows */
    int w, ext, done;    /* filled in: width rendered, columns added per side */
} LayerJob;
extern LayerJob g_ljobs[MAX_LAYER_JOBS];
extern int g_nljobs;
