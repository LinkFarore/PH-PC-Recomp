/* texture packs (runtime/src/texpack.c) */
#pragma once
#include "arm.h"
typedef struct { u32 *rgba; int w, h; } TexRepl;   /* rgba: bytes R, G, B, A per texel */
extern int g_tex_packs, g_tex_dump;
const TexRepl *texpack_find(u64 hash);
int texpack_dumped(u64 hash);
void texpack_dump(u64 hash, const u32 *argb, int w, int h);
