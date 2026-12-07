/* Time keeping. The ARM9 runs natively with no cycle counting; emulated
 * time advances when it waits (halt / IntrWait), polls hardware, or spins
 * in loops (TICK). Everything else (ARM7, display timing, timers) is driven
 * from here in ARM7 cycles (33.513982 MHz). */
#include "rt.h"
void spu_sync(void);

u64 timers_next_event(int cpu);
void disp9_set(int vblank, int hblank, int vmatch);
u16 disp9_stat(void);
void disp7_set(int vblank, int hblank, int vmatch);
u16 disp7_stat(void);
void gpu_render_frame(void);

#define LINE_CYCLES 2130
#define HBLANK_AT 1536
#define LINES 263

u64 g_now;
u32 g_vcount;
u64 g_frames;
u32 g_tick, g_tick_limit = 256;
static u64 g_line_start;
static int g_hblank;

void sched_init(void) {
    g_now = 0; g_vcount = 0; g_line_start = 0; g_hblank = 0;
}

static int vmatch(u16 stat) {
    u32 want = (stat >> 8) | ((stat & 0x80) << 1);
    return want == g_vcount;
}

static void line_event(void) {
    u16 s9 = disp9_stat(), s7 = disp7_stat();
    int vbl = g_vcount >= 192 && g_vcount < 262;
    if (!g_hblank && g_now >= g_line_start + HBLANK_AT) {
        g_hblank = 1;
        disp9_set(vbl, 1, vmatch(s9));
        disp7_set(vbl, 1, vmatch(s7));
        if (s9 & 0x10) irq9_raise(IRQ_HBLANK);
        if (s7 & 0x10) irq7_raise(IRQ_HBLANK);
        if (g_vcount < 192) dma_trigger(9, 2);
    }
    if (g_now >= g_line_start + LINE_CYCLES) {
        g_line_start += LINE_CYCLES;
        g_hblank = 0;
        g_vcount = (g_vcount + 1) % LINES;
        vbl = g_vcount >= 192 && g_vcount < 262;
        int m9 = vmatch(s9), m7 = vmatch(s7);
        disp9_set(vbl, 0, m9);
        disp7_set(vbl, 0, m7);
        if (m9 && (s9 & 0x20)) irq9_raise(IRQ_VCOUNT);
        if (m7 && (s7 & 0x20)) irq7_raise(IRQ_VCOUNT);
        if (g_vcount == 192) {
            if (s9 & 0x08) irq9_raise(IRQ_VBLANK);
            if (s7 & 0x08) irq7_raise(IRQ_VBLANK);
            dma_trigger(9, 1);
            dma_trigger(7, 1);
            gpu_render_frame();
            g_frames++;
            frontend_vblank();
        }
    }
}

static u64 next_event(void) {
    u64 t = g_hblank ? g_line_start + LINE_CYCLES : g_line_start + HBLANK_AT;
    u64 a = timers_next_event(9), b = timers_next_event(7);
    if (a < t) t = a;
    if (b < t) t = b;
    return t;
}

void sched_advance(u64 cycles) {
    u64 target = g_now + cycles;
    while (g_now < target) {
        u64 t = next_event();
        if (t > target) t = target;
        if (t <= g_now) t = g_now + 1;
        arm7_run(t - g_now);
        g_now = t;
        timers_run(9, g_now);
        timers_run(7, g_now);
        line_event();
    }
    spu_sync();
}

u64 g_stat_busy, g_stat_idle, g_stat_poll; u32 g_stat_waits;
void sched_wait_irq9(Cpu *c) {
    u64 start = g_now;
    g_stat_waits++;
    while (!(g_ie9 & g_if9)) {
        u64 t = next_event();
        sched_advance(t > g_now ? t - g_now : 1);
        g_stat_idle += 0;
        if (g_now - start > 33513982ull * 20) DIE("ARM9 halted for 20 s with IE=%08x IF=%08x (deadlock)\n", g_ie9, g_if9);
    }
    g_stat_idle += g_now - start;
    irq9_check(c);
}

void rt_service(Cpu *c) {
    u32 t = g_tick < 16 ? 16 : g_tick;
    g_stat_busy += (u64)g_tick * 4; g_stat_poll += (u64)(t - g_tick) * 4;
    g_tick = 0;
    static u32 w = 0; if (!w) { const char *e = getenv("PH_TICKW"); w = e ? (u32)atoi(e) : 4; if (!w) w = 4; }
    sched_advance((u64)t * w);
    irq9_check(c);
}
