/* The port's own ARM interpreter: ARM and Thumb code on the runtime's Cpu record, for the
 * ARM7 (ARMv4T, as its ARM7TDMI) and for ARM9 code the recompiler never saw (ARMv5TE, as
 * its ARM946E-S). Written for this project from the ARM architecture's rules (GBATEK's
 * "ARM CPU Reference", the ARM Architecture Reference Manual); it takes the place of the
 * Unicorn library, which the port used for both until 0.9.2.
 *
 * One instruction at a time: fetch, check the condition, decode by the bit patterns the
 * manual gives, run. While it runs, r[15] holds the value an instruction sees when it
 * reads the PC (its own address + 8 in ARM state, + 4 in Thumb), and ArmCore.pc the
 * address of the next instruction. Where ARMv4 and ARMv5 differ (loads into the PC
 * switching to Thumb, misaligned halfword loads, LDM / STM with the base register in the
 * list, empty register lists, the DSP instructions), `v5` picks the rule.
 *
 * Not modelled (neither DS program uses them): FIQ's banked r8-r12 (Cpu has none), the
 * 26-bit modes, Jazelle, cycle timing (the caller counts instructions). */
#include <string.h>
#include "armcore.h"

/* ---------------------------------------------------------------- the PSR */
u32 arm_cpsr(const Cpu *c) {
    return (c->n << 31) | (c->z << 30) | (c->c << 29) | (c->v << 28) | (c->q << 27) | (c->cpsr & 0xFF);
}
void arm_set_cpsr(Cpu *c, u32 v) {
    c->n = v >> 31; c->z = (v >> 30) & 1; c->c = (v >> 29) & 1; c->v = (v >> 28) & 1; c->q = (v >> 27) & 1;
    cpu_set_mode(c, v & 0x1F);
    c->cpsr = (c->cpsr & ~0xE0u) | (v & 0xE0);
}

#include "armcore_impl.h"

void arm_jump(ArmCore *a, u32 addr) { go_bx(a, addr); a->jumped = 0; a->c->r[15] = a->pc; }
void arm_irq(ArmCore *a) { take_exc(a, 0x18, 0x12, a->pc + 4); a->c->r[15] = a->pc; }

/* ===================================================================== run */

u64 arm_run(ArmCore *a, u64 n) {
    Cpu *c = a->c;
    u64 done = 0;
    a->stop = 0;
    while (done < n && !a->stop) {
        u32 ip = a->pc;
        if (ip == a->stop_at) break;
        a->jumped = 0;
        if (c->cpsr & 0x20) {
            u32 ins = a->bus->fetch16(ip);
            a->pc = ip + 2; c->r[15] = ip + 4;
            thumb_exec(a, ins, ip);
            if ((ins & 0xF800) == 0xF000) {   /* BL's two halves are one step (as QEMU / Unicorn count them) */
                u32 nx = a->bus->fetch16(ip + 2);
                if ((nx & 0xF800) == 0xF800 || (a->v5 && (nx & 0xF800) == 0xE800)) {
                    a->pc = ip + 4; c->r[15] = ip + 6;
                    thumb_exec(a, nx, ip + 2);
                }
            }
        } else {
            u32 ins = a->bus->fetch32(ip);
            a->pc = ip + 4; c->r[15] = ip + 8;
            u32 cond = ins >> 28;
            if (cond == 0xE || cond_ok(c, cond)) arm_exec(a, ins, ip);
            else if (cond == 0xF) arm_uncond(a, ins, ip);
        }
        done++;
        if (a->jumped && a->branched) a->branched(a, a->pc | ((c->cpsr >> 5) & 1));
    }
    c->r[15] = a->pc;
    a->executed += done;
    return done;
}
