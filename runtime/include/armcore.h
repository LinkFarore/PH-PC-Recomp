/* The port's own ARM interpreter (armcore.c): runs ARM and Thumb code on the runtime's
 * Cpu record, for the ARM7 (ARMv4T, an ARM7TDMI) and for ARM9 code the recompiler never
 * saw (ARMv5TE, an ARM946E-S). Written for this project from the ARM architecture's rules
 * (GBATEK, the ARM Architecture Reference Manual); it replaces the Unicorn library.
 *
 * Memory goes through the bus (six functions); what the CPU does with SWIs, coprocessor
 * instructions and PSR writes can be taken over by hooks. A hook that sets `stop` ends
 * arm_run() after the current instruction. */
#pragma once
#include "arm.h"

typedef struct ArmCore ArmCore;

typedef struct ArmBus {
    u32 (*rd8)(u32 a);
    u32 (*rd16)(u32 a);    /* a is even */
    u32 (*rd32)(u32 a);    /* a is a multiple of 4 */
    void (*wr8)(u32 a, u32 v);
    void (*wr16)(u32 a, u32 v);
    void (*wr32)(u32 a, u32 v);
    u32 (*fetch16)(u32 a); /* code; may be the same as rd16 / rd32 */
    u32 (*fetch32)(u32 a);
} ArmBus;

struct ArmCore {
    Cpu *c;                /* the registers; c->cpsr bit 5 is the Thumb state while running */
    const ArmBus *bus;
    int v5;                /* 1: ARMv5TE rules (ARM9); 0: ARMv4T (ARM7) */
    u32 pc;                /* the address of the next instruction */
    u32 vectors;           /* exception vectors: 0 (ARM7) or 0xFFFF0000 (ARM9 high vectors) */
    volatile int stop;     /* set (by a hook or a memory write) to end arm_run() */
    u32 stop_at;           /* end arm_run() before running this address (~0u: never) */
    u64 executed;          /* instructions run, in total */
    void *user;
    /* SWI: 1 = handled here (pc is already past it), 0 = take the exception (vector + 8) */
    int (*swi)(ArmCore *a, u32 num);
    /* MRC / MCR / CDP / LDC / STC: NULL = undefined instruction */
    void (*cp)(ArmCore *a, u32 ins);
    /* after an MSR / a PSR restore changed the CPSR (old value given) */
    void (*psr_written)(ArmCore *a, u32 old_cpsr);
    /* undefined instruction: 1 = handled, 0 = take the exception (vector + 4) */
    int (*undef)(ArmCore *a, u32 ins, int thumb);
    /* after a jump (a non-sequential pc), before the target runs; may set stop */
    void (*branched)(ArmCore *a, u32 target);
    int jumped;            /* (inside arm_run: the instruction moved the pc) */
};

/* run up to n instructions; returns how many ran */
u64 arm_run(ArmCore *a, u64 n);
/* take the IRQ exception now (the caller checks the I bit and the interrupt lines) */
void arm_irq(ArmCore *a);
/* the full CPSR (flags + mode / I / F / T) of c, and setting it (banks swapped) */
u32 arm_cpsr(const Cpu *c);
void arm_set_cpsr(Cpu *c, u32 v);
/* start running at addr (bit 0: Thumb) */
void arm_jump(ArmCore *a, u32 addr);
