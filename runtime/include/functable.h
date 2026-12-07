#pragma once
#include "arm.h"

typedef struct FuncEntry {
    u8 module;      /* index into g_module_names */
    u32 addr;
    u32 size;
    u8 thumb;
    RecompFn fn;
    u32 sig[4];     /* first 16 bytes of the original code (overlay disambiguation) */
    u32 crc;        /* crc32 of the whole function */
} FuncEntry;

extern const FuncEntry g_funcs[];
extern const unsigned g_num_funcs;
extern const char *const g_module_names[];
extern const u32 g_module_fp_addr[][8];
extern const u32 g_module_fp_val[][8];
extern const unsigned g_num_modules;
