/* ARM9 CPU services for recompiled code: BIOS SWIs, CP15, PSR access and
 * interrupt entry (the BIOS IRQ vector, done natively). */
#include "rt.h"
int dbg_waitlog(void);
#include "game.h"

void thread_note_current(void);
void thread_irq_switch(Cpu *c, u32 pc);

Cpu *g_cpu9;

static u32 cpsr_full(Cpu *c) {
    return (c->n << 31) | (c->z << 30) | (c->c << 29) | (c->v << 28) | (c->q << 27) | (c->cpsr & 0xFF);
}
void cpu_load_cpsr(Cpu *c, u32 v);
static void cpsr_set_full(Cpu *c, u32 v) {
    c->n = v >> 31; c->z = (v >> 30) & 1; c->c = (v >> 29) & 1; c->v = (v >> 28) & 1; c->q = (v >> 27) & 1;
    cpu_set_mode(c, v & 0x1F);
    c->cpsr = (c->cpsr & ~0xE0u) | (v & 0xE0);
}

void cpu_load_cpsr(Cpu *c, u32 v) { cpsr_set_full(c, v); }

u32 rt_mrs(Cpu *c, int spsr) { return spsr ? c->spsr : cpsr_full(c); }

void rt_msr(Cpu *c, u32 v, u32 mask, int spsr) {
    u32 m = 0;
    if (mask & 1) m |= 0xFF;
    if (mask & 2) m |= 0xFF00;
    if (mask & 4) m |= 0xFF0000;
    if (mask & 8) m |= 0xFF000000;
    if (spsr) { c->spsr = (c->spsr & ~m) | (v & m); return; }
    u32 old = cpsr_full(c);
    u32 nv = (old & ~m) | (v & m);
    if ((mask & 1) && (m & 0xFF)) nv &= ~0x20u | (old & 0x20);   /* T bit is not writable */
    cpsr_set_full(c, nv);
    if ((old & 0x80) && !(nv & 0x80)) irq9_check(c);   /* interrupts just got enabled */
}

/* --------------------------------------------------------------- CP15 */
void rt_mcr(Cpu *c, u32 ins, u32 val, u32 pc) {
    (void)c;
    u32 crn = (ins >> 16) & 0xF, crm = ins & 0xF, op2 = (ins >> 5) & 7;
    if (((ins >> 8) & 0xF) != 15) { LOG(1, "mcr to cp%u at %08x\n", (ins >> 8) & 0xF, pc); return; }
    if (crn == 7 && ((crm == 0 && op2 == 4) || (crm == 8 && op2 == 2))) {
        /* wait for interrupt */
        {
          if (dbg_waitlog()) LOG(0, "f%llu line %u: halt (IE %08x)\n", (unsigned long long)g_frames, g_vcount, g_ie9); }
        sched_wait_irq9(c);
        return;
    }
    if (crn == 9 && crm == 1) {
        if (op2 == 0) {   /* DTCM region */
            g_dtcm_base = val & 0xFFFFF000u;
            LOG(1, "DTCM at %08x (size code %u)\n", g_dtcm_base, (val >> 1) & 0x1F);
        } else if (op2 == 1) {
            u32 sz = 512u << ((val >> 1) & 0x1F);
            g_itcm_size = sz;
            LOG(1, "ITCM size %x\n", sz);
        }
        return;
    }
    /* caches, protection unit, write buffer: no effect natively */
}

static u32 g_cp15_ctrl = 0x00012078;
u32 rt_mrc(Cpu *c, u32 ins, u32 pc) {
    (void)c; (void)pc;
    u32 crn = (ins >> 16) & 0xF, crm = ins & 0xF, op2 = (ins >> 5) & 7;
    if (crn == 0 && crm == 0) return op2 == 1 ? 0x0F0D2112 : 0x41059461;   /* cache type / id */
    if (crn == 1) return g_cp15_ctrl;
    if (crn == 9 && crm == 1) return op2 == 0 ? (g_dtcm_base | 0x0A) : 0x00000020;
    return 0;
}

void rt_undef(Cpu *c, u32 pc, u32 ins) {
    (void)c;
    DIE("undefined instruction %08x at %08x\n", ins, pc);
}

void rt_bad_jump(Cpu *c, u32 t, u32 pc) {
    (void)c;
    DIE("computed jump to %08x from %08x has no target\n", t, pc);
}

/* ---------------------------------------------------------- interrupts */
#define IRQ_MARKER 0xFFFF0298u   /* where the BIOS IRQ vector would resume */

void rt_irq9_enter(Cpu *c) {
    {
      extern int thread_current_id(void);
      if (dbg_waitlog()) LOG(0, "f%llu line %u: IRQ IE %08x IF %08x FC %x fiber %d\n", (unsigned long long)g_frames, g_vcount, g_ie9, g_if9, rd32(0x027ffc3c), thread_current_id()); }
    thread_note_current();
    /* Exception entry, the BIOS/SDK dispatch and any context switch take real time
     * on hardware; natively they take none. Charging a fixed cost lets the ARM7
     * service the same interrupt meanwhile (e.g. its VBlank handler updates the
     * shared VBlank counter the ARM9 reads right after). */
    { static int cost = -1; if (cost < 0) { const char *e = getenv("PH_IRQCOST"); cost = e ? atoi(e) : 512; }
      if (cost) sched_advance((u64)cost); }
    u32 old = cpsr_full(c);
    cpu_set_mode(c, 0x12);
    c->spsr = old;
    c->cpsr |= 0x80;
    /* BIOS: stmfd sp!, {r0-r3, r12, lr} */
    u32 sp = c->r[13] - 24;
    wr32(sp, c->r[0]); wr32(sp + 4, c->r[1]); wr32(sp + 8, c->r[2]); wr32(sp + 12, c->r[3]);
    wr32(sp + 16, c->r[12]); wr32(sp + 20, IRQ_MARKER + 4);
    c->r[13] = sp;
    c->r[0] = 0x04000000;
    c->r[14] = IRQ_MARKER;
    u32 handler = rd32(g_dtcm_base + 0x3FFC);
    static u32 last_handler;
    if (handler != last_handler) { LOG(1, "IRQ handler at %08x\n", handler); last_handler = handler; }
    rt_call(c, handler);
    /* BIOS: ldmfd sp!, {r0-r3, r12, lr}; subs pc, lr, #4 */
    sp = c->r[13];
    c->r[0] = rd32(sp); c->r[1] = rd32(sp + 4); c->r[2] = rd32(sp + 8); c->r[3] = rd32(sp + 12);
    c->r[12] = rd32(sp + 16);
    u32 lr = rd32(sp + 20);
    c->r[13] = sp + 24;
    cpsr_set_full(c, c->spsr);
    if (lr != IRQ_MARKER + 4) thread_irq_switch(c, lr - 4);   /* SDK preempted the thread */
}

void irq9_check(Cpu *c) {
    if (!c) return;
    if (g_ime9 && (g_ie9 & g_if9) && !(c->cpsr & 0x80)) rt_irq9_enter(c);
}

void rt_exc_return(Cpu *c, u32 target, u32 pc) {
    (void)c;
    DIE("exception return to %08x at %08x (context switch) not implemented\n", target, pc);
}

/* ------------------------------------------------------------------ SWI */
static void lz77(Cpu *c, int vram) {
    u32 src = c->r[0], dst = c->r[1];
    u32 hdr = rd32(src); src += 4;
    u32 len = hdr >> 8, done = 0;
    u16 hw = 0; int hwfill = 0;
    #define PUT(b) do { if (vram) { hw |= (u16)(b) << (hwfill * 8); if (++hwfill == 2) { wr16(dst + done - 1, hw); hw = 0; hwfill = 0; } } else wr8(dst + done, b); } while (0)
    u8 *tmp = malloc(len + 16);
    while (done < len) {
        u8 flags = rd8(src++);
        for (int i = 0; i < 8 && done < len; i++, flags <<= 1) {
            if (flags & 0x80) {
                u8 b1 = rd8(src++), b2 = rd8(src++);
                u32 n = (b1 >> 4) + 3, disp = (((b1 & 0xF) << 8) | b2) + 1;
                for (u32 k = 0; k < n && done < len; k++) { u8 v = tmp[done - disp]; tmp[done] = v; PUT(v); done++; }
            } else {
                u8 v = rd8(src++); tmp[done] = v; PUT(v); done++;
            }
        }
    }
    free(tmp);
    #undef PUT
}

static void rl_uncomp(Cpu *c, int vram) {
    u32 src = c->r[0], dst = c->r[1];
    u32 len = rd32(src) >> 8; src += 4;
    u8 *tmp = malloc(len + 0x100);
    u32 done = 0;
    while (done < len) {
        u8 f = rd8(src++);
        if (f & 0x80) { u32 n = (f & 0x7F) + 3; u8 v = rd8(src++); while (n-- && done < len) tmp[done++] = v; }
        else { u32 n = (f & 0x7F) + 1; while (n-- && done < len) tmp[done++] = rd8(src++); }
    }
    if (vram) for (u32 i = 0; i + 1 < len + 1; i += 2) wr16(dst + i, tmp[i] | (i + 1 < len ? tmp[i + 1] << 8 : 0));
    else for (u32 i = 0; i < len; i++) wr8(dst + i, tmp[i]);
    free(tmp);
}

void rt_swi(Cpu *c, u32 num, u32 pc) {
    LOG(3, "swi %02x at %08x\n", num, pc);
    switch (num) {
    case 0x03: {   /* WaitByLoop */
        s32 n = (s32)c->r[0];
        if (n > 0) sched_advance((u64)n * 2);
        return;
    }
    case 0x04: case 0x05: {   /* IntrWait / VBlankIntrWait */
        u32 discard = num == 5 ? 1 : c->r[0];
        u32 mask = num == 5 ? 1 : c->r[1];
        {
          extern int thread_current_id(void);
          if (dbg_waitlog()) LOG(0, "f%llu line %u: swi %x mask %x lr %08x fiber %d\n", (unsigned long long)g_frames, g_vcount, num, mask, c->r[14], thread_current_id()); }
        u32 flagaddr = g_dtcm_base + 0x3FF8;
        if (discard) wr32(flagaddr, rd32(flagaddr) & ~mask);
        g_ime9 = 1;
        for (;;) {
            if (rd32(flagaddr) & mask) { wr32(flagaddr, rd32(flagaddr) & ~mask); return; }
            sched_wait_irq9(c);
        }
    }
    case 0x06: sched_wait_irq9(c); return;   /* Halt */
    case 0x09: {   /* Div */
        s32 n = (s32)c->r[0], d = (s32)c->r[1];
        if (d == 0) { c->r[0] = n < 0 ? (u32)-1 : 1; c->r[1] = (u32)n; c->r[3] = 1; return; }
        c->r[0] = (u32)(n / d); c->r[1] = (u32)(n % d); c->r[3] = (u32)(n / d < 0 ? -(n / d) : n / d);
        return;
    }
    case 0x0B: case 0x0C: {   /* CpuSet / CpuFastSet */
        u32 src = c->r[0], dst = c->r[1], cnt = c->r[2];
        int fill = (cnt >> 24) & 1, w32 = num == 0x0C || (cnt >> 26) & 1;
        u32 n = cnt & 0x1FFFFF;
        if (num == 0x0C) n = (n + 7) & ~7u;
        if (w32) {
            u32 v = rd32(src);
            for (u32 i = 0; i < n; i++) { wr32(dst + i * 4, fill ? v : rd32(src + i * 4)); }
        } else {
            u32 v = rd16(src);
            for (u32 i = 0; i < n; i++) { wr16(dst + i * 2, fill ? v : rd16(src + i * 2)); }
        }
        return;
    }
    case 0x0D: {   /* Sqrt */
        u32 v = c->r[0], r = 0, bit = 1u << 30;
        while (bit > v) bit >>= 2;
        while (bit) { if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1; bit >>= 2; }
        c->r[0] = r;
        return;
    }
    case 0x0E: {   /* GetCRC16 */
        static const u16 tbl[] = {0xC0C1, 0xC181, 0xC301, 0xC601, 0xCC01, 0xD801, 0xF001, 0xA001};
        u32 crc = c->r[0] & 0xFFFF, a = c->r[1], len = c->r[2];
        for (u32 i = 0; i < len; i += 2) {
            u16 hw = rd16(a + i);
            for (int k = 0; k < 16; k++) {
                int b = ((crc ^ hw) & 1);
                crc >>= 1; hw >>= 1;
                if (b) crc ^= 0xA001;
            }
        }
        (void)tbl;
        c->r[0] = crc;
        return;
    }
    case 0x0F: c->r[0] = 0; return;   /* IsDebugger */
    case 0x11: lz77(c, 0); return;
    case 0x12: DIE("SWI 12 (LZ77 via callbacks) not implemented, at %08x\n", pc);
    case 0x14: rl_uncomp(c, 0); return;
    case 0x15: DIE("SWI 15 (RL via callbacks) not implemented, at %08x\n", pc);
    case 0x1F: return;   /* CustomPost */
    default:
        DIE("unhandled SWI %02x at %08x\n", num, pc);
    }
}
