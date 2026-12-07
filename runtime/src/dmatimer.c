/* DMA controllers and hardware timers for both CPUs. */
#include "rt.h"

u32 arm7_rd(u32 a, int n);
void arm7_wr(u32 a, u32 v, int n);

typedef struct {
    u32 sad, dad, cnt;          /* registers as written */
    u32 cur_src, cur_dst, cur_len;
    int running;
} Dma;

static Dma g_dma[2][4];   /* [0]=ARM9 [1]=ARM7 */
static u32 g_dmafill[4];

static inline int ci(int cpu) { return cpu == 9 ? 0 : 1; }

static int dma_mode(int cpu, u32 cnt) {
    /* normalise to: 0 imm, 1 vblank, 2 hblank, 3 dispsync, 4 mainmem, 5 card, 6 gba, 7 gxfifo, 8 wifi */
    if (cpu == 9) return (cnt >> 27) & 7;
    switch ((cnt >> 28) & 3) {
    case 0: return 0;
    case 1: return 1;
    case 2: return 5;
    default: return 8;
    }
}

static u32 rd(int cpu, u32 a, int n) {
    if (cpu == 9) return n == 4 ? rd32(a) : rd16(a);
    return arm7_rd(a, n);
}
static void wr(int cpu, u32 a, u32 v, int n) {
    if (cpu == 9) { if (n == 4) wr32(a, v); else wr16(a, v); }
    else arm7_wr(a, v, n);
}

static void dma_run(int cpu, int ch, u32 units) {
    Dma *d = &g_dma[ci(cpu)][ch];
    u32 cnt = d->cnt;
    int n = (cnt & (1u << 26)) ? 4 : 2;
    int sc = (cnt >> 23) & 3, dc = (cnt >> 21) & 3;
    int sstep = sc == 0 ? n : sc == 1 ? -n : 0;
    int dstep = (dc == 0 || dc == 3) ? n : dc == 1 ? -n : 0;
    while (units-- && d->cur_len) {
        wr(cpu, d->cur_dst, rd(cpu, d->cur_src, n), n);
        d->cur_src += sstep;
        d->cur_dst += dstep;
        d->cur_len--;
    }
    if (d->cur_len == 0) {
        if ((cnt & (1u << 25)) && dma_mode(cpu, cnt) != 0) {
            u32 max = cpu == 9 ? 0x200000 : (ch == 3 ? 0x10000 : 0x4000);
            d->cur_len = (cpu == 9 ? cnt & 0x1FFFFF : cnt & (ch == 3 ? 0xFFFF : 0x3FFF));
            if (!d->cur_len) d->cur_len = max;
            if (dc == 3) d->cur_dst = d->dad;
        } else {
            d->cnt &= ~0x80000000u;
            d->running = 0;
        }
        if (cnt & (1u << 30)) {
            if (cpu == 9) irq9_raise(IRQ_DMA0 + ch);
            else irq7_raise(IRQ_DMA0 + ch);
        }
    }
}

static void dma_start(int cpu, int ch) {
    Dma *d = &g_dma[ci(cpu)][ch];
    u32 cnt = d->cnt;
    u32 max = cpu == 9 ? 0x200000 : (ch == 3 ? 0x10000 : 0x4000);
    d->cur_src = d->sad;
    d->cur_dst = d->dad;
    d->cur_len = cpu == 9 ? cnt & 0x1FFFFF : cnt & (ch == 3 ? 0xFFFF : 0x3FFF);
    if (!d->cur_len) d->cur_len = max;
    d->running = 1;
    int mode = dma_mode(cpu, cnt);
    LOG(2, "dma%d.%d start mode %d %08x -> %08x len %x cnt %08x\n", cpu, ch, mode, d->sad, d->dad, d->cur_len, cnt);
    if (mode == 0) dma_run(cpu, ch, d->cur_len);
    else if (mode == 7) dma_run(cpu, ch, d->cur_len);   /* GX FIFO: 3D accepts instantly */
}

void dma_trigger(int cpu, int mode) {
    for (int ch = 0; ch < 4; ch++) {
        Dma *d = &g_dma[ci(cpu)][ch];
        if (d->running && (d->cnt & 0x80000000u) && dma_mode(cpu, d->cnt) == mode) {
            u32 units = d->cur_len;
            if (mode == 5) units = 1;   /* card: one word per data-ready */
            dma_run(cpu, ch, units);
        }
    }
}

int dma_card_waiting(int cpu) {
    for (int ch = 0; ch < 4; ch++) {
        Dma *d = &g_dma[ci(cpu)][ch];
        if (d->running && (d->cnt & 0x80000000u) && dma_mode(cpu, d->cnt) == 5) return 1;
    }
    return 0;
}

u32 dma_read(int cpu, u32 o, int n) {
    if (cpu == 9 && o >= 0xE0) { u32 w = g_dmafill[(o - 0xE0) >> 2]; return w >> ((o & 3) * 8) & (n == 4 ? ~0u : (1u << (n * 8)) - 1); }
    int ch = (o - 0xB0) / 12;
    u32 r = (o - 0xB0) % 12;
    Dma *d = &g_dma[ci(cpu)][ch];
    u32 w = r < 4 ? d->sad : r < 8 ? d->dad : d->cnt;
    u32 sh = (r & 3) * 8;
    return (w >> sh) & (n == 4 ? ~0u : (1u << (n * 8)) - 1);
}

void dma_write(int cpu, u32 o, u32 v, int n) {
    if (cpu == 9 && o >= 0xE0) {
        u32 *w = &g_dmafill[(o - 0xE0) >> 2];
        u32 sh = (o & 3) * 8, m = (n == 4 ? ~0u : (1u << (n * 8)) - 1) << sh;
        *w = (*w & ~m) | ((v << sh) & m);
        return;
    }
    int ch = (o - 0xB0) / 12;
    u32 r = (o - 0xB0) % 12;
    Dma *d = &g_dma[ci(cpu)][ch];
    u32 *w = r < 4 ? &d->sad : r < 8 ? &d->dad : &d->cnt;
    u32 sh = (r & 3) * 8, m = (n == 4 ? ~0u : (1u << (n * 8)) - 1) << sh;
    u32 old = *w;
    *w = (*w & ~m) | ((v << sh) & m);
    if (w == &d->cnt && !(old & 0x80000000u) && (d->cnt & 0x80000000u)) dma_start(cpu, ch);
    if (w == &d->cnt && !(d->cnt & 0x80000000u)) d->running = 0;
}

/* ------------------------------------------------------------------ timers */
typedef struct {
    u16 reload, ctrl;
    u32 counter;     /* 16.prescaler fixed point is avoided: we track cycles */
    u64 last;        /* g_now when counter was last brought up to date */
    u32 frac;        /* leftover cycles below one tick */
} Timer;

static Timer g_tm[2][4];
static const u32 presc_shift[4] = {0, 6, 8, 10};

static void timer_overflow(int cpu, int t);

static void timer_count(int cpu, int t, u32 ticks) {
    Timer *tm = &g_tm[ci(cpu)][t];
    while (ticks) {
        u32 room = 0x10000 - tm->counter;
        if (ticks < room) { tm->counter += ticks; return; }
        ticks -= room;
        tm->counter = tm->reload;
        timer_overflow(cpu, t);
    }
}

static void timer_overflow(int cpu, int t) {
    Timer *tm = &g_tm[ci(cpu)][t];
    if (tm->ctrl & 0x40) {
        if (cpu == 9) irq9_raise(IRQ_TIMER0 + t);
        else irq7_raise(IRQ_TIMER0 + t);
    }
    if (t < 3) {
        Timer *nx = &g_tm[ci(cpu)][t + 1];
        if ((nx->ctrl & 0x80) && (nx->ctrl & 4)) timer_count(cpu, t + 1, 1);
    }
}

static void timer_sync(int cpu, int t) {
    Timer *tm = &g_tm[ci(cpu)][t];
    if (!(tm->ctrl & 0x80) || (tm->ctrl & 4 && t > 0)) { tm->last = g_now; return; }
    u64 el = g_now - tm->last;
    tm->last = g_now;
    /* timers run at the 33 MHz bus clock: one ARM7 cycle per tick at F/1 */
    u64 total = el + tm->frac;
    u32 sh = presc_shift[tm->ctrl & 3];
    tm->frac = (u32)(total & ((1u << sh) - 1));
    u64 ticks = total >> sh;
    while (ticks > 0xFFFFFFFFu) { timer_count(cpu, t, 0x80000000u); ticks -= 0x80000000u; }
    timer_count(cpu, t, (u32)ticks);
}

void timers_run(int cpu, u64 now) {
    (void)now;
    for (int t = 0; t < 4; t++) timer_sync(cpu, t);
}

u32 timer_read(int cpu, u32 o, int n) {
    int t = (o - 0x100) >> 2;
    timer_sync(cpu, t);
    Timer *tm = &g_tm[ci(cpu)][t];
    u32 w = (tm->counter & 0xFFFF) | ((u32)tm->ctrl << 16);
    return (w >> ((o & 3) * 8)) & (n == 4 ? ~0u : (1u << (n * 8)) - 1);
}

void timer_write(int cpu, u32 o, u32 v, int n) {
    int t = (o - 0x100) >> 2;
    timer_sync(cpu, t);
    Timer *tm = &g_tm[ci(cpu)][t];
    u32 w = tm->reload | ((u32)tm->ctrl << 16);
    u32 sh = (o & 3) * 8, m = (n == 4 ? ~0u : (1u << (n * 8)) - 1) << sh;
    w = (w & ~m) | ((v << sh) & m);
    u16 oldctrl = tm->ctrl;
    tm->reload = (u16)w;
    tm->ctrl = (u16)(w >> 16) & 0xC7;
    if (!(oldctrl & 0x80) && (tm->ctrl & 0x80)) { tm->counter = tm->reload; tm->frac = 0; tm->last = g_now; }
}

/* Cycles until the next overflow of any enabled, IRQ-generating timer. */
u64 timers_next_event(int cpu) {
    u64 best = ~0ull;
    for (int t = 0; t < 4; t++) {
        Timer *tm = &g_tm[ci(cpu)][t];
        if (!(tm->ctrl & 0x80) || ((tm->ctrl & 4) && t > 0)) continue;
        u64 ticks = 0x10000 - tm->counter;
        u64 cyc = (ticks << presc_shift[tm->ctrl & 3]) - tm->frac;
        u64 at = tm->last + cyc;
        if (at < best) best = at;
    }
    return best;
}
