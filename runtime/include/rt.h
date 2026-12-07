/* Native runtime for the recompiled ARM9 code: memory map, hardware,
 * scheduling, ARM7 co-processor and HLE services. */
#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arm.h"

/* ---- logging ------------------------------------------------------------ */
extern int g_game_ph;   /* 1 Phantom Hourglass, 0 Spirit Tracks (main.c) */
extern const char g_gen_game_code[5];   /* game code / header version of the ROM the generated code came from */
extern const int g_gen_rom_version;     /* (gen/functable.c): ST 0 = Rev 0 (the decomp's "usa"), 1 = Rev 1 */
const char *game_title(void);
extern int g_log;   /* verbosity: 0 errors, 1 info, 2 io, 3 trace */
#define LOG(lvl, ...) do { if (g_log >= (lvl)) { fprintf(stderr, __VA_ARGS__); } } while (0)
#define DIE(...) rt_die(__VA_ARGS__)
void rt_fatal(void);
void rt_die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
/* where the game is, for logs and crash reports: "isle_main map(0,1) adventure" */
void game_where(char *out, int n);
/* the folder the save file lives in (with a trailing separator), or "" */
const char *save_dir(void);

/* ---- memory ------------------------------------------------------------- */
#define MAIN_SIZE 0x400000
#define PORTMEM_BASE 0x0B000000u
#define PORTMEM_SIZE 0x400000   /* power of two */
extern u8 g_portmem[PORTMEM_SIZE];
#define WIDE_WMAX 768   /* widest 2D/3D picture (columns): g_screen_wide, g_3d_wide */
#define HD_SMAX 8       /* the high-resolution 3D view: at most 8x the DS size (4x in software) */
extern u8 *g_main;          /* 4 MiB main RAM, shared with ARM7 */
extern u8 g_itcm[0x8000];
extern u8 g_dtcm[0x4000];
extern u8 g_swram[0x8000];  /* shared WRAM */
extern u8 g_pal[0x800];
extern u8 g_oam[0x800];
extern u8 g_vram[9][0x20000];   /* banks A..I (A-D 128K, E 64K, F/G 16K, H 32K, I 16K) */
extern const u32 g_vram_size[9];
extern u32 g_dtcm_base, g_itcm_size;
extern u8 g_wramcnt;
extern u8 g_bios9[0x1000];

void vram_remap(void);
u32 vram_rd(u32 a, int n);
void vram_wr(u32 a, u32 v, int n);
/* For renderers: pointer to bank-mapped byte for an engine address space. */
u8 *vram_bg_a(u32 off), *vram_obj_a(u32 off), *vram_bg_b(u32 off), *vram_obj_b(u32 off);
u8 *vram_tex(u32 off), *vram_texpal(u32 off);

/* ---- ROM / cartridge ---------------------------------------------------- */
extern u8 *g_rom;
extern u32 g_rom_size;
void card_write_cmd(int cpu, u32 reg, u32 v, int n);
u32 card_read(int cpu, u32 reg, int n);

/* ---- ARM9 IO ------------------------------------------------------------- */
u32 io9_read(u32 a, int n);
void io9_write(u32 a, u32 v, int n);
extern u8 g_io9[0x800];       /* backing store for plain registers */
extern u32 g_ie9, g_if9, g_ime9;
void irq9_raise(int bit);
void irq7_raise(int bit);

enum {
    IRQ_VBLANK = 0, IRQ_HBLANK = 1, IRQ_VCOUNT = 2, IRQ_TIMER0 = 3,
    IRQ_DMA0 = 8, IRQ_KEYPAD = 12, IRQ_IPCSYNC = 16, IRQ_IPCSEND = 17, IRQ_IPCRECV = 18,
    IRQ_CARDDONE = 19, IRQ_CARDIREQ = 20, IRQ_GXFIFO = 21, IRQ_SPI = 23, IRQ_WIFI = 24,
};

/* ---- IPC between the CPUs ----------------------------------------------- */
void ipc_reset(void);
u32 ipc_read(int cpu, u32 reg, int n);
void ipc_write(int cpu, u32 reg, u32 v, int n);

/* ---- DMA / timers (one set per CPU) -------------------------------------- */
void dma_write(int cpu, u32 reg, u32 v, int n);
u32 dma_read(int cpu, u32 reg, int n);
void dma_trigger(int cpu, int mode);   /* start channels waiting on `mode` */
void timer_write(int cpu, u32 reg, u32 v, int n);
u32 timer_read(int cpu, u32 reg, int n);
void timers_run(int cpu, u64 now7);

/* ---- scheduler (time in ARM7 cycles, 33.513982 MHz) --------------------- */
extern u64 g_now;
extern u32 g_vcount;
extern u64 g_frames;
void sched_init(void);
void sched_advance(u64 cycles);   /* run ARM7 + hardware events forward */
void sched_wait_irq9(Cpu *c);     /* ARM9 halted: advance until an ARM9 IRQ is pending */
void rt_service(Cpu *c);          /* called from loop back-edges: keep time moving */
extern u32 g_tick, g_tick_limit;

/* ---- ARM7 ---------------------------------------------------------------- */
int arm7_init(const char *bios7_path);
void arm7_run(u64 cycles);
void arm7_set_halted(bool h);

/* ---- ARM9 CPU services ---------------------------------------------------- */
extern Cpu *g_cpu9;
void irq9_check(Cpu *c);          /* deliver a pending IRQ if enabled */
void rt_irq9_enter(Cpu *c);

/* ---- 3D / 2D (stubs for now) ---------------------------------------------- */
void gx_write(u32 a, u32 v, int n);
u32 gx_read(u32 a, int n);
void gx_reset(void);

/* ---- input ---------------------------------------------------------------- */
extern u16 g_keys;   /* KEYINPUT, active low */
extern u16 g_extkeys;
extern int g_touch_x, g_touch_y, g_touch_down;

/* ---- frontend hooks ------------------------------------------------------ */
void frontend_vblank(void);
