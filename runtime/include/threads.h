/* Guest threads as host coroutines (runtime/src/threads.c), shared with the save
 * states (runtime/src/state.c), which copy each thread's stack. */
#pragma once
#include "arm.h"

#define FIBER_STACK (4u << 20)
#define CONT_MAX 4096

typedef struct Fiber {
    void *jb[5];            /* __builtin_setjmp buffer: where the thread is parked */
    u8 *sp;                 /* its stack pointer when it parked */
    u8 *stack;              /* malloc'd stack (NULL for the program's own thread) */
    u8 *top;                /* the highest address the thread's frames use */
    void *tib_base, *tib_limit;   /* Windows: the TEB's stack range for this stack */
    int started;
    u32 key;                /* guest context address, 0 = unknown yet */
    u32 start_pc, start_lr;
    u32 cont[CONT_MAX];
    int ncont;
    int id;
} Fiber;

/* every thread the program has: the main one first; for the save states */
int threads_all(Fiber **out, int max);
Fiber *threads_current(void);
void threads_boot(void (*fn)(void));   /* runs the game's main thread on its arena stack */


/* start fn on a fresh stack (never returns) / resume a parked thread */
void __attribute__((noreturn)) run_on_stack(u8 *top, void (*fn)(void));
void __attribute__((noreturn)) jump_to(void **jb);
void tib_enter(Fiber *f);
void tib_leave(Fiber *f);
