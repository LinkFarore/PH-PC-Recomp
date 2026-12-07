/* memory at a fixed address in every run (runtime/src/arena.c) */
#pragma once
#include "arm.h"
#include <stdint.h>

#define ARENA_SLOTS 64

struct Fiber;
int arena_fixed(void);                 /* 1: at the fixed address (states can go to disk) */
uintptr_t arena_lo(void), arena_hi(void);
u8 *arena_main_ram(void);
struct Fiber *arena_slot(int k);       /* thread slot k's record (committed) */
u8 *arena_slot_stack(int k);           /* its stack (FIBER_STACK bytes) */
int arena_slot_of(const struct Fiber *f);
