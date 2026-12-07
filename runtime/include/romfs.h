/* The game's ROM file system and container formats (runtime/src/romfs.c). */
#pragma once
#include "arm.h"

const u8 *romfs_file(const char *path, u32 *size);   /* NULL if missing */
int romfs_list(const char *dir, void (*fn)(const char *name, void *ctx), void *ctx);   /* files only */
u8 *lz10_decode(const u8 *d, u32 n, u32 *out_n);     /* malloc'd; NULL if not LZ10 */
const u8 *narc_member(const u8 *d, u32 n, int i, u32 *size);
int narc_count(const u8 *d, u32 n);

/* map objects (mapobj.c): the map file's object type (MPOB) of a live map object,
 * or -1 when unknown */
int mapobj_type(u32 obj);
void mapobj_frame(void);   /* once a frame: follow course / map changes */
