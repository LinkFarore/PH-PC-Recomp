/* The ARM7's compiled blocks (recomp/arm7gen.py -> gen/arm7_blocks.c), run by runtime/src/arm7.c in place of the
 * interpreter where they fit: each is a stretch of the ARM7 program that ends at a jump, compiled with the interpreter's
 * own instruction code (armcore_impl.h). */
#pragma once
#include "armcore.h"

typedef struct {
    u32 addr;          /* where it starts */
    u16 thumb;         /* 1: Thumb code */
    u16 steps;         /* instructions (a Thumb BL's two halves are one, as the interpreter counts them) */
    u32 off, size;     /* its bytes in g_a7code[] (checked against memory before it runs) */
    int (*fn)(ArmCore *a);   /* runs it; returns how many instructions ran */
} A7Block;
extern const A7Block g_a7blocks[];
extern const int g_a7nblocks;
extern const u8 g_a7code[];

/* the ARM7's memory, for the blocks (arm7.c); reads of its RAM are done in the block file itself (fast paths, the same
 * mapping as arm7.c's mem7_ptr: main RAM mirrored, shared WRAM and the ARM7's WRAM mirrored through their areas) */
extern u8 g_wram7[0x10000];
u32 arm7_bus_rd8(u32 a);
u32 arm7_bus_rd16(u32 a);
u32 arm7_bus_rd32(u32 a);
void arm7_bus_wr8(u32 a, u32 v);
void arm7_bus_wr16(u32 a, u32 v);
void arm7_bus_wr32(u32 a, u32 v);
