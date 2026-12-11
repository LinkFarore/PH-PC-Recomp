/* ARM9 memory map. Reference: GBATEK "DS Memory Map" and melonDS NDS.cpp. */
#include "rt.h"

u8 *g_main;
u8 g_itcm[0x8000];
u8 g_dtcm[0x4000];
u8 g_swram[0x8000];
u8 g_pal[0x800];
u8 g_oam[0x800];
u8 g_vram[9][0x20000];
const u32 g_vram_size[9] = {0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000};
u32 g_dtcm_base = 0x027E0000, g_itcm_size = 0x02000000;
u8 g_wramcnt = 3;
u8 g_bios9[0x1000];
/* Port-owned memory at 0x0B000000 (unmapped on the DS): data the port hands the
 * game without taking it from the game's heap (dialogue.c's message files). */
u8 g_portmem[PORTMEM_SIZE];

/* ---------------------------------------------------------------- VRAM
 * Each CPU-visible VRAM area is split into 16 KiB pages; every page holds a
 * bitmask of the banks currently mapped there (overlapping banks OR on read). */
enum { AREA_BGA, AREA_OBJA, AREA_BGB, AREA_OBJB, AREA_LCDC, AREA_TEX, AREA_TEXPAL, AREA_ARM7, NAREA };
static const u32 area_pages[NAREA] = {32, 16, 8, 8, 41, 32, 8, 16};
static u16 g_vmap[NAREA][41];       /* bank bitmask per page */
static u32 g_vofs[NAREA][41][9];    /* byte offset inside each bank for that page */

static void map_bank(int area, int bank, u32 at) {
    u32 sz = g_vram_size[bank];
    for (u32 o = 0; o < sz; o += 0x4000) {
        u32 page = (at + o) >> 14;
        if (page >= area_pages[area]) continue;
        g_vmap[area][page] |= 1u << bank;
        g_vofs[area][page][bank] = o;
    }
}

void vram_remap(void) {
    memset(g_vmap, 0, sizeof g_vmap);
    static const u32 lcdc_at[9] = {0, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000};
    for (int b = 0; b < 9; b++) {
        u8 cnt = g_io9[0x240 + b + (b >= 7 ? 1 : 0)];
        if (!(cnt & 0x80)) continue;
        int mst = cnt & 7, ofs = (cnt >> 3) & 3;
        switch (b) {
        case 0: case 1: case 2: case 3:   /* A-D */
            switch (mst & ((b < 2) ? 3 : 7)) {
            case 0: map_bank(AREA_LCDC, b, lcdc_at[b]); break;
            case 1: map_bank(AREA_BGA, b, ofs * 0x20000); break;
            case 2:
                if (b < 2) map_bank(AREA_OBJA, b, (ofs & 1) * 0x20000);
                else map_bank(AREA_ARM7, b, (ofs & 1) * 0x20000);
                break;
            case 3: map_bank(AREA_TEX, b, ofs * 0x20000); break;
            case 4:
                if (b == 2) map_bank(AREA_BGB, b, 0);
                else if (b == 3) map_bank(AREA_OBJB, b, 0);
                break;
            }
            break;
        case 4:   /* E */
            switch (mst) {
            case 0: map_bank(AREA_LCDC, b, lcdc_at[b]); break;
            case 1: map_bank(AREA_BGA, b, 0); break;
            case 2: map_bank(AREA_OBJA, b, 0); break;
            case 3: map_bank(AREA_TEXPAL, b, 0); break;
            default: break;   /* 4: BG ext palette (renderer-only) */
            }
            break;
        case 5: case 6: {  /* F, G */
            u32 at = (ofs & 1) * 0x4000 + (ofs >> 1) * 0x10000;
            switch (mst) {
            case 0: map_bank(AREA_LCDC, b, lcdc_at[b]); break;
            /* 16 KiB banks repeat 32 KiB further on in the BG/OBJ areas */
            case 1: map_bank(AREA_BGA, b, at); map_bank(AREA_BGA, b, at + 0x8000); break;
            case 2: map_bank(AREA_OBJA, b, at); map_bank(AREA_OBJA, b, at + 0x8000); break;
            case 3: map_bank(AREA_TEXPAL, b, (ofs & 1) * 0x4000 + (ofs >> 1) * 0x10000); break;
            default: break;
            }
            break;
        }
        case 7:   /* H */
            if (mst == 0) map_bank(AREA_LCDC, b, lcdc_at[b]);
            else if (mst == 1) { map_bank(AREA_BGB, b, 0); map_bank(AREA_BGB, b, 0x10000); }   /* 32 KiB, mirrored at 64 KiB */
            break;
        case 8:   /* I: 16 KiB, mirrored through the sub BG (pages 2,3,6,7) or the whole sub OBJ area */
            if (mst == 0) map_bank(AREA_LCDC, b, lcdc_at[b]);
            else if (mst == 1) { static const u32 at[4] = {0x8000, 0xC000, 0x18000, 0x1C000}; for (int k = 0; k < 4; k++) map_bank(AREA_BGB, b, at[k]); }
            else if (mst == 2) for (u32 k = 0; k < 0x20000; k += 0x4000) map_bank(AREA_OBJB, b, k);
            break;
        }
    }
}

static int area_of(u32 a, u32 *off) {
    switch ((a >> 21) & 7) {
    case 0: *off = a & 0x7FFFF; return AREA_BGA;
    case 1: *off = a & 0x1FFFF; return AREA_BGB;
    case 2: *off = a & 0x3FFFF; return AREA_OBJA;
    case 3: *off = a & 0x1FFFF; return AREA_OBJB;
    default: *off = a & 0xFFFFF; return AREA_LCDC;
    }
}

static inline u8 *area_byte(int area, u32 off, u16 *mask_out) {
    u32 page = off >> 14;
    if (page >= area_pages[area]) { *mask_out = 0; return NULL; }
    u16 m = g_vmap[area][page];
    *mask_out = m;
    if (!m) return NULL;
    int b = __builtin_ctz(m);
    return &g_vram[b][g_vofs[area][page][b] + (off & 0x3FFF)];
}

u32 vram_rd(u32 a, int n) {
    u32 off;
    int area = area_of(a, &off);
    u32 page = off >> 14;
    if (page >= area_pages[area]) return 0;
    u16 m = g_vmap[area][page];
    u32 v = 0;
    while (m) {
        int b = __builtin_ctz(m);
        m &= m - 1;
        u8 *p = &g_vram[b][g_vofs[area][page][b] + (off & 0x3FFF)];
        u32 x = 0;
        memcpy(&x, p, n);
        v |= x;
    }
    return v;
}

void vram_wr(u32 a, u32 v, int n) {
    if (n == 1) return;   /* 8-bit writes to VRAM are ignored on the ARM9 */
    u32 off;
    int area = area_of(a, &off);
    u32 page = off >> 14;
    if (page >= area_pages[area]) return;
    u16 m = g_vmap[area][page];
    while (m) {
        int b = __builtin_ctz(m);
        m &= m - 1;
        memcpy(&g_vram[b][g_vofs[area][page][b] + (off & 0x3FFF)], &v, n);
    }
}

static u8 g_zero[16];
/* debug: PH_WATCH=<hex addr> logs ARM9 writes to that main-RAM word */
u32 g_watch;
extern u32 g_recent[16]; extern unsigned g_recent_i;
static void watch_hit(u32 a, u32 v, int n) {
    static long from = -1; if (from < 0) { const char *e = getenv("PH_WATCH_FROM"); from = e ? atol(e) : 0; }
    if ((long)g_frames < from) return;
    LOG(0, "watch f%llu %08x <- %08x (%d) fn %08x %08x %08x %08x lr %08x\n", (unsigned long long)g_frames, a, v, n,
        g_recent[(g_recent_i - 1) & 15], g_recent[(g_recent_i - 2) & 15], g_recent[(g_recent_i - 3) & 15], g_recent[(g_recent_i - 4) & 15], g_cpu9 ? g_cpu9->r[14] : 0);
    if (g_cpu9) LOG(0, "      r0-r7 %08x %08x %08x %08x %08x %08x %08x %08x r8-r13 %08x %08x %08x %08x %08x %08x\n",
        g_cpu9->r[0], g_cpu9->r[1], g_cpu9->r[2], g_cpu9->r[3], g_cpu9->r[4], g_cpu9->r[5], g_cpu9->r[6], g_cpu9->r[7],
        g_cpu9->r[8], g_cpu9->r[9], g_cpu9->r[10], g_cpu9->r[11], g_cpu9->r[12], g_cpu9->r[13]);
#ifdef ST_CALLTRACE
    { extern u32 g_ctr_pc[256], g_ctr_lr[256]; extern unsigned g_ctr_i;   /* (call-trace builds: the last function entries, newest first) */
      LOG(0, "      entries:"); for (unsigned i = 1; i <= 10; i++) LOG(0, " %08x<-%08x", g_ctr_pc[(g_ctr_i - i) & 255], g_ctr_lr[(g_ctr_i - i) & 255]); LOG(0, "\n"); }
#endif
}
#define AREA_PTR(fn, area)                                   \
    u8 *fn(u32 off) {                                        \
        u16 m;                                               \
        u8 *p = area_byte(area, off, &m);                    \
        return p ? p : g_zero;                               \
    }
AREA_PTR(vram_bg_a, AREA_BGA)
AREA_PTR(vram_obj_a, AREA_OBJA)
AREA_PTR(vram_bg_b, AREA_BGB)
AREA_PTR(vram_obj_b, AREA_OBJB)
AREA_PTR(vram_tex, AREA_TEX)
AREA_PTR(vram_texpal, AREA_TEXPAL)

/* Per-16KB-page pointers of the texture (pal = 0) or texture palette (pal = 1) area,
 * for the 3D renderer to look texels up without a call each (the mapping can't
 * change while a frame renders). Unmapped pages read as zero. */
void vram_tex_pages(int pal, u8 **tab, int n) {
    static u8 zero_page[0x4000];
    for (int i = 0; i < n; i++) {
        u16 m;
        u8 *p = area_byte(pal ? AREA_TEXPAL : AREA_TEX, (u32)i << 14, &m);
        tab[i] = p ? p : zero_page;
    }
}

/* ------------------------------------------------------------ CPU access */
static inline u32 swram_off(u32 a, int *ok) {
    *ok = 1;
    switch (g_wramcnt & 3) {
    case 0: return a & 0x7FFF;
    case 1: return 0x4000 + (a & 0x3FFF);
    case 2: return a & 0x3FFF;
    default: *ok = 0; return 0;
    }
}

#define GEN_RW(N, T)                                                              \
    u32 rd##N(u32 a) {                                                            \
        T v;                                                                      \
        a &= ~(u32)(sizeof(T) - 1);                                               \
        if (a - g_dtcm_base < 0x4000) { memcpy(&v, &g_dtcm[a & 0x3FFF], sizeof v); return v; } \
        switch (a >> 24) {                                                        \
        case 0x00: case 0x01:                                                     \
            memcpy(&v, &g_itcm[a & 0x7FFF], sizeof v); return v;                  \
        case 0x02: memcpy(&v, &g_main[a & 0x3FFFFF], sizeof v); return v;         \
        case 0x03: { int ok; u32 o = swram_off(a, &ok); if (!ok) return 0;        \
            memcpy(&v, &g_swram[o], sizeof v); return v; }                       \
        case 0x04: return io9_read(a, sizeof v);                                  \
        case 0x05: memcpy(&v, &g_pal[a & 0x7FF], sizeof v); return v;             \
        case 0x06: return vram_rd(a, sizeof v);                                   \
        case 0x07: memcpy(&v, &g_oam[a & 0x7FF], sizeof v); return v;             \
        case 0x08: case 0x09: return (T)0xFFFFFFFF;                               \
        case 0x0A: return (T)0xFFFFFFFF;                                          \
        case 0x0B: memcpy(&v, &g_portmem[a & (PORTMEM_SIZE - 1)], sizeof v); return v; \
        case 0xFF: if (a >= 0xFFFF0000u) { memcpy(&v, &g_bios9[a & 0xFFF], sizeof v); return v; } return 0; \
        default:                                                                  \
            LOG(1, "rd" #N " unmapped %08x\n", a); return 0;                      \
        }                                                                         \
    }                                                                             \
    void wr##N(u32 a, u32 val) {                                                  \
        T v = (T)val;                                                             \
        a &= ~(u32)(sizeof(T) - 1);                                               \
        if (a - g_dtcm_base < 0x4000) { memcpy(&g_dtcm[a & 0x3FFF], &v, sizeof v); return; } \
        switch (a >> 24) {                                                        \
        case 0x00: case 0x01: memcpy(&g_itcm[a & 0x7FFF], &v, sizeof v); return;  \
        case 0x02: if (g_watch && (a & ~3u) == g_watch) watch_hit(a, (u32)v, sizeof v); memcpy(&g_main[a & 0x3FFFFF], &v, sizeof v); return; \
        case 0x03: { int ok; u32 o = swram_off(a, &ok); if (ok) memcpy(&g_swram[o], &v, sizeof v); return; } \
        case 0x04: io9_write(a, v, sizeof v); return;                             \
        case 0x05: if (sizeof v > 1) memcpy(&g_pal[a & 0x7FF], &v, sizeof v); return; \
        case 0x06: if (g_watch && (a & ~3u) == g_watch) watch_hit(a, (u32)v, sizeof v); vram_wr(a, v, sizeof v); return; \
        case 0x07: if (sizeof v > 1) memcpy(&g_oam[a & 0x7FF], &v, sizeof v); return; \
        case 0x0B: memcpy(&g_portmem[a & (PORTMEM_SIZE - 1)], &v, sizeof v); return; \
        default: LOG(1, "wr" #N " unmapped %08x = %x\n", a, (u32)v); return;      \
        }                                                                         \
    }

GEN_RW(8, u8)
GEN_RW(16, u16)
GEN_RW(32, u32)

/* ------------------------------------------------- extended palettes
 * Built at VBlank from the banks currently assigned to ext-palette slots. */
u8 g_extpal_bg[2][0x8000];
u8 g_extpal_obj[2][0x2000];

void vram_extpal_build(void) {
    memset(g_extpal_bg, 0, sizeof g_extpal_bg);
    memset(g_extpal_obj, 0, sizeof g_extpal_obj);
    for (int b = 4; b < 9; b++) {
        u8 cnt = g_io9[0x240 + b + (b >= 7 ? 1 : 0)];
        if (!(cnt & 0x80)) continue;
        int mst = cnt & 7, ofs = (cnt >> 3) & 3;
        switch (b) {
        case 4:   /* E: BG ext A (32K) when MST 4, OBJ ext A when MST 5 */
            if (mst == 4) memcpy(g_extpal_bg[0], g_vram[4], 0x8000);
            else if (mst == 5) memcpy(g_extpal_obj[0], g_vram[4], 0x2000);
            break;
        case 5: case 6:   /* F, G */
            if (mst == 4) memcpy(&g_extpal_bg[0][(ofs & 1) * 0x4000], g_vram[b], 0x4000);
            else if (mst == 5) memcpy(g_extpal_obj[0], g_vram[b], 0x2000);
            break;
        case 7:   /* H: BG ext B */
            if (mst == 2) memcpy(g_extpal_bg[1], g_vram[7], 0x8000);
            break;
        case 8:   /* I: OBJ ext B */
            if (mst == 3) memcpy(g_extpal_obj[1], g_vram[8], 0x2000);
            break;
        }
    }
}
