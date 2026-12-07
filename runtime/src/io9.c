/* ARM9 I/O registers (0x04000000-0x04FFFFFF). Reference: GBATEK. */
#include "rt.h"

u8 g_io9[0x800];
u32 g_ie9, g_if9, g_ime9;
u16 g_keys = 0x03FF, g_extkeys = 0x007F;
int g_touch_x, g_touch_y, g_touch_down;

static u16 g_dispstat9;
static u64 g_div_num, g_div_den, g_div_quot, g_div_rem;
static u16 g_divcnt, g_sqrtcnt;
static u64 g_sqrt_param;
static u32 g_sqrt_res;

void gx_update_irq(void);
#define IO16(o) (*(u16 *)&g_io9[(o)])
#define IO32(o) (*(u32 *)&g_io9[(o)])

void irq9_raise(int bit) {
    g_if9 |= 1u << bit;
}

static void div_run(void) {
    int mode = g_divcnt & 3;
    s64 num, den;
    if (mode == 0) { num = (s32)(u32)g_div_num; den = (s32)(u32)g_div_den; }
    else if (mode == 1) { num = (s64)g_div_num; den = (s32)(u32)g_div_den; }
    else { num = (s64)g_div_num; den = (s64)g_div_den; }
    g_divcnt &= ~0x4000;
    if (g_div_den == 0) g_divcnt |= 0x4000;
    if (den == 0) {
        g_div_rem = (u64)num;
        if (mode == 0) {   /* 32-bit quotient with odd upper-half sign (GBATEK) */
            u32 lo = num < 0 ? 1 : 0xFFFFFFFF;
            u32 hi = num < 0 ? 0xFFFFFFFF : 1;
            g_div_quot = ((u64)hi << 32) | lo;
        } else {
            g_div_quot = num < 0 ? 1 : (u64)-1;
        }
        return;
    }
    if (num == INT64_MIN && den == -1) { g_div_quot = (u64)num; g_div_rem = 0; return; }
    if (mode == 0 && num == INT32_MIN && den == -1) { g_div_quot = 0x80000000u; g_div_rem = 0; return; }
    g_div_quot = (u64)(num / den);
    g_div_rem = (u64)(num % den);
}

static void sqrt_run(void) {
    u64 v = (g_sqrtcnt & 1) ? g_sqrt_param : (u32)g_sqrt_param;
    u64 r = 0, bit = 1ull << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    g_sqrt_res = (u32)r;
}

static u32 rd_le(const void *p, int n) { u32 v = 0; memcpy(&v, p, n); return v; }
static void wr_le(void *p, u32 v, int n) { memcpy(p, &v, n); }

/* Read `n` bytes at offset `o` from a 64-bit value occupying [base, base+8). */
static u32 part64(u64 v, u32 o, u32 base, int n) { u8 b[8]; memcpy(b, &v, 8); return rd_le(&b[o - base], n); }
static void setpart64(u64 *v, u32 o, u32 base, u32 val, int n) { u8 b[8]; memcpy(b, v, 8); wr_le(&b[o - base], val, n); memcpy(v, b, 8); }

u32 io9_read(u32 a, int n) {
    if ((a & 0xFFF00000) == 0x04100000) {
        if (a == 0x04100000) return ipc_read(9, 0x100000, n);
        if (a == 0x04100010) return card_read(9, 0x100010, n);
        return 0;
    }
    u32 o = a & 0xFFFFFF;
    if (o >= 0x1000 && o < 0x1070) {    /* engine B: plain storage */
        return rd_le(&g_io9[0x400 + (o - 0x1000) % 0x70], n) & 0xFFFFFFFF;
    }
    if (o >= 0x320 && o < 0x700) return gx_read(a, n);
    switch (o & ~3u) {
    case 0x004: {   /* DISPSTAT | VCOUNT */
        u32 w = g_dispstat9 | ((u32)g_vcount << 16);
        rt_service(g_cpu9);
        return rd_le((u8 *)&w + (o & 3), n);
    }
    case 0x0B0: case 0x0B4: case 0x0B8: case 0x0BC: case 0x0C0: case 0x0C4: case 0x0C8:
    case 0x0CC: case 0x0D0: case 0x0D4: case 0x0D8: case 0x0DC: case 0x0E0: case 0x0E4:
    case 0x0E8: case 0x0EC:
        return dma_read(9, o, n);
    case 0x100: case 0x104: case 0x108: case 0x10C:
        rt_service(g_cpu9);
        return timer_read(9, o, n);
    case 0x130: { u32 w = g_keys | 0; return rd_le((u8 *)&w + (o & 3), n); }
    case 0x180: case 0x184: case 0x188:
        rt_service(g_cpu9);
        return ipc_read(9, o, n);
    case 0x1A0: case 0x1A4: case 0x1A8: case 0x1AC: case 0x1B0: case 0x1B4: case 0x1B8:
        return card_read(9, o, n);
    case 0x208: return rd_le((u8 *)&g_ime9 + (o & 3), n);
    case 0x210: return rd_le((u8 *)&g_ie9 + (o & 3), n);
    case 0x214: return rd_le((u8 *)&g_if9 + (o & 3), n);
    case 0x280: { u32 w = g_divcnt; return rd_le((u8 *)&w + (o & 3), n); }
    case 0x290: case 0x294: return part64(g_div_num, o, 0x290, n);
    case 0x298: case 0x29C: return part64(g_div_den, o, 0x298, n);
    case 0x2A0: case 0x2A4: return part64(g_div_quot, o, 0x2A0, n);
    case 0x2A8: case 0x2AC: return part64(g_div_rem, o, 0x2A8, n);
    case 0x2B0: { u32 w = g_sqrtcnt; return rd_le((u8 *)&w + (o & 3), n); }
    case 0x2B4: return rd_le((u8 *)&g_sqrt_res + (o & 3), n);
    case 0x2B8: case 0x2BC: return part64(g_sqrt_param, o, 0x2B8, n);
    }
    if (o < 0x800) return rd_le(&g_io9[o], n);
    LOG(2, "io9 read %08x unhandled\n", a);
    return 0;
}

void io9_write(u32 a, u32 v, int n) {
    if ((a & 0xFFF00000) == 0x04100000) return;
    u32 o = a & 0xFFFFFF;
    LOG(3, "io9 w%d %08x = %08x\n", n * 8, a, v);
    if (o >= 0x1000 && o < 0x1070) {
        wr_le(&g_io9[0x400 + (o - 0x1000) % 0x70], v, n);
        return;
    }
    if (o >= 0x320 && o < 0x700) { gx_write(a, v, n); return; }
    switch (o & ~3u) {
    case 0x004:
        if (o < 0x006) {   /* DISPSTAT: bits 0-2 read-only */
            u32 w = g_dispstat9;
            wr_le((u8 *)&w + (o & 3), v, n > 2 ? 2 : n);
            g_dispstat9 = (g_dispstat9 & 7) | (w & 0xFFF8);
        }
        return;
    case 0x0B0: case 0x0B4: case 0x0B8: case 0x0BC: case 0x0C0: case 0x0C4: case 0x0C8:
    case 0x0CC: case 0x0D0: case 0x0D4: case 0x0D8: case 0x0DC: case 0x0E0: case 0x0E4:
    case 0x0E8: case 0x0EC:
        dma_write(9, o, v, n); return;
    case 0x100: case 0x104: case 0x108: case 0x10C:
        timer_write(9, o, v, n); return;
    case 0x180: case 0x184: case 0x188:
        ipc_write(9, o, v, n); return;
    case 0x1A0: case 0x1A4: case 0x1A8: case 0x1AC: case 0x1B0: case 0x1B4: case 0x1B8:
        card_write_cmd(9, o, v, n); return;
    case 0x208: wr_le((u8 *)&g_ime9 + (o & 3), v, n); g_ime9 &= 1; return;
    case 0x210: wr_le((u8 *)&g_ie9 + (o & 3), v, n); return;
    case 0x214: { u32 m = 0; wr_le((u8 *)&m + (o & 3), v, n); g_if9 &= ~m; gx_update_irq(); return; }
    case 0x240: case 0x244: case 0x248:
        wr_le(&g_io9[o], v, n);
        if (o <= 0x247 && o + n > 0x247) {
            g_wramcnt = g_io9[0x247] & 3;
        }
        vram_remap();
        return;
    case 0x280: { u32 w = g_divcnt; wr_le((u8 *)&w + (o & 3), v, n); g_divcnt = (g_divcnt & 0xC000) | (w & 3); div_run(); return; }
    case 0x290: case 0x294: setpart64(&g_div_num, o, 0x290, v, n); div_run(); return;
    case 0x298: case 0x29C: setpart64(&g_div_den, o, 0x298, v, n); div_run(); return;
    case 0x2B0: { u32 w = g_sqrtcnt; wr_le((u8 *)&w + (o & 3), v, n); g_sqrtcnt = w & 1; sqrt_run(); return; }
    case 0x2B8: case 0x2BC: setpart64(&g_sqrt_param, o, 0x2B8, v, n); sqrt_run(); return;
    }
    if (o < 0x800) { wr_le(&g_io9[o], v, n); return; }
    LOG(2, "io9 write %08x = %x unhandled\n", a, v);
}

/* Called by the scheduler on display events. */
void disp9_set(int vblank, int hblank, int vmatch) {
    g_dispstat9 = (g_dispstat9 & ~7u) | (vblank ? 1 : 0) | (hblank ? 2 : 0) | (vmatch ? 4 : 0);
}
u16 disp9_stat(void) { return g_dispstat9; }
