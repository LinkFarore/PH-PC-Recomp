/* IPCSYNC / IPCFIFO between ARM9 and ARM7, and the game card (ROM reads +
 * backup memory over AUXSPI). Reference: GBATEK "DS Inter Process
 * Communication" and "DS Cartridge Protocol"; melonDS NDSCart.cpp. */
#include "rt.h"

int dma_card_waiting(int cpu);

/* ------------------------------------------------------------------- IPC */
typedef struct { u32 q[16]; int head, count; } Fifo;
static Fifo g_fifo[2];          /* [0] ARM9->ARM7, [1] ARM7->ARM9 */
static u16 g_sync[2];           /* [0] ARM9 view, [1] ARM7 view */
static u16 g_fcnt[2];
static u32 g_flast[2];          /* last value read (returned on empty) */

static int me(int cpu) { return cpu == 9 ? 0 : 1; }
static void irq(int cpu, int bit) { if (cpu == 9) irq9_raise(bit); else irq7_raise(bit); }

void ipc_reset(void) {
    memset(g_fifo, 0, sizeof g_fifo);
    g_sync[0] = g_sync[1] = 0;
    g_fcnt[0] = g_fcnt[1] = 0x0101;
}

static u16 fifocnt(int cpu) {
    int s = me(cpu), r = 1 - s;  /* send fifo index s, recv fifo index r */
    u16 v = g_fcnt[s] & 0x8404;
    if (g_fifo[s].count == 0) v |= 1;
    if (g_fifo[s].count == 16) v |= 2;
    if (g_fifo[r].count == 0) v |= 0x100;
    if (g_fifo[r].count == 16) v |= 0x200;
    return v | (g_fcnt[s] & 0x4000);
}

u32 ipc_read(int cpu, u32 o, int n) {
    int s = me(cpu);
    u32 w;
    switch (o & ~3u) {
    case 0x180: w = g_sync[s]; break;
    case 0x184: w = fifocnt(cpu); break;
    case 0x100000: {
        Fifo *f = &g_fifo[1 - s];
        if (!(g_fcnt[s] & 0x8000)) return g_flast[s];
        if (f->count == 0) { g_fcnt[s] |= 0x4000; return g_flast[s]; }
        w = f->q[f->head];
        f->head = (f->head + 1) & 15;
        f->count--;
        g_flast[s] = w;
        LOG(2, "ipc%d recv %08x\n", cpu, w);
        /* remote send-empty IRQ */
        if (f->count == 0 && (g_fcnt[1 - s] & 4)) irq(cpu == 9 ? 7 : 9, IRQ_IPCSEND);
        return w;
    }
    default: return 0;
    }
    return (w >> ((o & 3) * 8)) & (n == 4 ? ~0u : (1u << (n * 8)) - 1);
}

void ipc_write(int cpu, u32 o, u32 v, int n) {
    int s = me(cpu);
    if ((o & ~3u) == 0x180) {
        if (o & 3) { v <<= (o & 3) * 8; }
        if ((o & 3) >= 2) return;
        u16 out = (v >> 8) & 0xF;
        g_sync[s] = (g_sync[s] & 0x000F) | (out << 8) | (v & 0x4000);
        g_sync[1 - s] = (g_sync[1 - s] & 0xFFF0) | out;
        LOG(2, "ipc%d sync out %x\n", cpu, out);
        if ((v & 0x2000) && (g_sync[1 - s] & 0x4000)) irq(cpu == 9 ? 7 : 9, IRQ_IPCSYNC);
        return;
    }
    if ((o & ~3u) == 0x184) {
        if (o & 3) return;
        if (v & 8) {   /* clear send fifo */
            g_fifo[s].count = 0; g_fifo[s].head = 0;
        }
        if (v & 0x4000) g_fcnt[s] &= ~0x4000;
        u16 old = g_fcnt[s];
        g_fcnt[s] = (g_fcnt[s] & 0x4000) | (v & 0x8404);
        if (!(old & 4) && (v & 4) && g_fifo[s].count == 0) irq(cpu, IRQ_IPCSEND);
        if (!(old & 0x400) && (v & 0x400) && g_fifo[1 - s].count) irq(cpu, IRQ_IPCRECV);
        return;
    }
    if ((o & ~3u) == 0x188) {
        if (!(g_fcnt[s] & 0x8000)) return;
        Fifo *f = &g_fifo[s];
        if (f->count == 16) { g_fcnt[s] |= 0x4000; return; }
        f->q[(f->head + f->count) & 15] = v;
        f->count++;
        LOG(2, "ipc%d send %08x\n", cpu, v);
        if (f->count == 1 && (g_fcnt[1 - s] & 0x400)) irq(cpu == 9 ? 7 : 9, IRQ_IPCRECV);
    }
}

void ipc_debug(void) {
    LOG(0, "IPC: 9->7 fifo %d words, 7->9 fifo %d words; FIFOCNT9 %04x FIFOCNT7 %04x SYNC9 %04x SYNC7 %04x\n",
        g_fifo[0].count, g_fifo[1].count, fifocnt(9), fifocnt(7), g_sync[0], g_sync[1]);
}

/* ------------------------------------------------------------------ card */
u8 *g_rom;
u32 g_rom_size;
static u8 g_cmd[8];
static u32 g_romctrl, g_auxspicnt;
static u8 g_auxspidata;
static u32 g_xfer_addr, g_xfer_left, g_xfer_word;
static int g_xfer_kind;   /* 0 data, 1 chip id, 2 dummy */
static u32 g_chip_id = 0x00001FC2;   /* Macronix; set from the ROM size at boot */
void ipc_card_set_chip(u32 id) { g_chip_id = id; }

/* backup: EEPROM/flash with a simple SPI state machine */
/* the flash chip's size is the game's: Phantom Hourglass 4 Mbit (512 KiB, ST M25PE40),
 * Spirit Tracks 8 Mbit (1 MiB, M25PE80: it keeps its file header at 0xF4E00). The buffer
 * holds the larger; SAVE_SIZE is the running game's */
#define SAVE_MAX 0x100000
#define SAVE_SIZE (g_game_ph ? 0x80000u : 0x100000u)
u8 g_save[SAVE_MAX];
int g_save_dirty;
static u8 g_spi_cmd, g_spi_status;
static u32 g_spi_addr, g_spi_pos;
static int g_save_addr_bytes = 3;   /* 4 or 8 Mbit flash: 3-byte addresses */

/* save file persistence: loaded at boot, flushed shortly after writes and at exit */
static char g_save_path[1024];
static u64 g_save_dirty_frame;
void save_flush(void) {
    if (!g_save_dirty) return;
    if (!g_save_path[0]) { g_save_dirty = 0; return; }   /* no save file (test runs): nothing to write, not busy */
    FILE *f = fopen(g_save_path, "wb");
    if (!f) { LOG(0, "cannot write save %s\n", g_save_path); return; }
    fwrite(g_save, 1, SAVE_SIZE, f);   /* the game's flash: 512 KiB (PH) or 1 MiB (ST) */
    fclose(f);
    g_save_dirty = 0;
    LOG(1, "saved %s\n", g_save_path);
}
const char *save_dir(void) {
    static char d[1024];
    snprintf(d, sizeof d, "%s", g_save_path);
    char *a = strrchr(d, '/'), *b = strrchr(d, '\\');
    char *c = a > b ? a : b;
    if (c) c[1] = 0; else d[0] = 0;
    return d;
}
/* the game is writing its save (or did within the last second): no save states now */
int card_busy(void) { return g_spi_pos != 0 || g_save_dirty; }
int save_image(const u8 *buf, size_t sz, u8 *out, char *msg, size_t n);
void save_blank(void) { memset(g_save, 0xFF, sizeof g_save); }
/* save profiles (settings: save_profile 1..3): each its own save file, next to the
 * first one with "-2" / "-3" before the extension, and its own states folder */
int save_profile(void) {
    int setting_int(const char *key, int dflt);
    int p = setting_int("save_profile", 1);
    return p < 1 || p > 3 ? 1 : p;
}
void save_init(const char *path) {
    snprintf(g_save_path, sizeof g_save_path, "%s", path);
    if (save_profile() > 1) {
        char *dot = strrchr(g_save_path, '.'), *sl1 = strrchr(g_save_path, '/'), *sl2 = strrchr(g_save_path, '\\');
        char ext[32] = "";
        if (dot && dot > sl1 && dot > sl2 && strlen(dot) < sizeof ext) { snprintf(ext, sizeof ext, "%s", dot); *dot = 0; }
        size_t n = strlen(g_save_path);
        snprintf(g_save_path + n, sizeof g_save_path - n, "-%d%s", save_profile(), ext);
        path = g_save_path;
    }
    memset(g_save, 0xFF, sizeof g_save);
    FILE *f = fopen(path, "rb");
    if (f) {   /* (any format save_import takes: a renamed .duc works too) */
        static u8 buf[SAVE_MAX + 0x10000]; size_t n = fread(buf, 1, sizeof buf, f); fclose(f);
        char why[160];
        if (n == sizeof buf || !save_image(buf, n, g_save, why, sizeof why)) { memset(g_save, 0xFF, sizeof g_save); if (n > (size_t)SAVE_MAX) n = SAVE_MAX; memcpy(g_save, buf, n); }
        LOG(1, "loaded save %s (%zu bytes)\n", path, n);
    }
    atexit(save_flush);
}
/* Settings > Game > Import a save: a save from another emulator or a cheat device
 * replaces this profile's save (the old one is kept as <save>.bak). Raw 512 KiB
 * flash dumps (.sav), Action Replay .duc (a 500-byte header first) and DeSmuME .dsv
 * (a footer after) are taken; 0 and a reason if the file isn't one. The game must
 * restart afterwards (the caller does): the save is written on the way out. */
/* a save file's contents as the game's flash image: raw dumps of the chip's size, an
 * Action Replay .duc/.dst (a 500-byte "ARDS" header first), DeSmuME .dsv (a footer after),
 * and, for Spirit Tracks, dumps cut to 256 or 512 KiB (Action Replay keeps only the start;
 * the rest of the chip reads as erased). Fills out[SAVE_SIZE]; 0 and a reason if not */
int save_image(const u8 *buf, size_t sz, u8 *out, char *msg, size_t n) {
    const u8 *d = buf; size_t dn = sz;
    if (sz >= 500 && !memcmp(buf, "ARDS", 4)) { d = buf + 500; dn = sz - 500; }
    if (dn > SAVE_SIZE) dn = SAVE_SIZE;   /* .dsv footer, or a bigger dump of the same chip */
    if (dn != SAVE_SIZE && (g_game_ph || (dn != 0x40000 && dn != 0x80000))) {
        if (g_game_ph && (dn == 0x40000)) snprintf(msg, n, "That save is 256 KiB: the game needs a 512 KiB one (it would erase a smaller one).");
        else snprintf(msg, n, "That file isn't a %u KiB DS save (%u bytes).", SAVE_SIZE >> 10, (unsigned)sz);
        return 0;
    }
    memset(out, 0xFF, SAVE_SIZE); memcpy(out, d, dn);
    if (!g_game_ph && dn < 0xF4E40) {
        /* Spirit Tracks keeps its file header (two copies of a magic/state record) at the
         * chip's end, which a cut-down dump loses: put a header for "files in use" back.
         * The game then finds file 1, says file 2's (lost) data is corrupted, and rebuilds
         * the empty file 2 itself, once */
        static const u8 hdr[32] = {0x3f,0x2e,0x1d,0x0c,0x1a,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0xc7,0xd6,0xe5,0xf4};
        memcpy(out + 0xF4E00, hdr, 32); memcpy(out + 0xF4E20, hdr, 32);
    }
    int blank = 1;
    for (size_t i = 0; i < 0x2000 && blank; i++) if (out[i] != 0xFF && out[i] != 0) blank = 0;
    if (blank) { snprintf(msg, n, "That save is empty."); return 0; }
    return 1;
}
int save_import(const char *path, char *msg, size_t n) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(msg, n, "Could not open that file."); return 0; }
    static u8 buf[SAVE_MAX + 0x10000], img[SAVE_MAX];
    size_t sz = fread(buf, 1, sizeof buf, f); int more = fgetc(f) != EOF; fclose(f);
    if (more) { snprintf(msg, n, "That file is too big to be a %s save.", g_game_ph ? "Phantom Hourglass" : "Spirit Tracks"); return 0; }
    if (!save_image(buf, sz, img, msg, n)) return 0;
    const u8 *d = img;
    if (g_save_path[0]) {   /* keep the one being replaced */
        char bak[1100]; snprintf(bak, sizeof bak, "%s.bak", g_save_path);
        FILE *b = fopen(bak, "wb"); if (b) { fwrite(g_save, 1, SAVE_SIZE, b); fclose(b); }
    }
    memcpy(g_save, d, SAVE_SIZE);
    g_save_dirty = 1;
    snprintf(msg, n, "Save imported (the old one is kept as .bak). Restarting...");
    return 1;
}
/* called once per frame: write the file ~1 s after the game stops writing */
void save_log_tick(void);
void save_tick(u64 frame) {
    static int was_dirty;
    save_log_tick();
    if (g_save_dirty && !was_dirty) g_save_dirty_frame = frame;
    if (g_save_dirty) { if (g_spi_pos == 0 && frame - g_save_dirty_frame > 60) save_flush(); }
    was_dirty = g_save_dirty;
}

static void card_finish(void) {
    g_romctrl &= ~0x80800000u;
    if (g_auxspicnt & 0x4000) irq9_raise(IRQ_CARDDONE);
}

static void card_start(int cpu) {
    static const u32 sizes[8] = {0, 0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 4};
    u32 len = sizes[(g_romctrl >> 24) & 7];
    g_xfer_left = len;
    switch (g_cmd[0]) {
    case 0xB7: {
        u32 addr = (g_cmd[1] << 24) | (g_cmd[2] << 16) | (g_cmd[3] << 8) | g_cmd[4];
        addr &= g_rom_size - 1;
        if (addr < 0x8000) addr = 0x8000 + (addr & 0x1FF);
        g_xfer_addr = addr;
        g_xfer_kind = 0;
        LOG(2, "card read %08x len %x\n", addr, len);
        break;
    }
    case 0xB8: g_xfer_kind = 1; break;
    default: g_xfer_kind = 2; LOG(1, "card cmd %02x unhandled\n", g_cmd[0]); break;
    }
    if (len == 0) { card_finish(); return; }
    g_romctrl |= 0x00800000u;   /* data ready */
    /* feed a card DMA right away if one waits */
    while (g_xfer_left && dma_card_waiting(cpu)) dma_trigger(cpu, 5);
}

static u32 card_next_word(void) {
    if (!g_xfer_left) return 0xFFFFFFFF;
    u32 w;
    if (g_xfer_kind == 0) {
        memcpy(&w, g_rom + (g_xfer_addr & (g_rom_size - 1)), 4);
        /* reads wrap within 4 KiB pages like real carts */
        g_xfer_addr = (g_xfer_addr & ~0xFFFu) | ((g_xfer_addr + 4) & 0xFFF);
    } else if (g_xfer_kind == 1) {
        w = g_chip_id;
    } else w = 0xFFFFFFFF;
    g_xfer_left -= 4;
    if (!g_xfer_left) card_finish();
    return w;
}

/* save-log.txt next to the save: what the game asks of the save chip, runs of the same command merged
 * into one line (the first 2000 lines of a run), so a save that never finishes on a player's machine
 * shows where it stopped */
static struct { FILE *f; int n; u8 cmd; u32 addr, len; u8 pcmd; u32 paddr, pend, pbytes, pcount, ppolls; u64 pframe; } g_sl = {0};
void state_keep(void *p, size_t n);
__attribute__((constructor)) static void keep_slog(void) { state_keep(&g_sl, sizeof g_sl); g_sl.cmd = 0xFF; }   /* (a host file: not part of a state) */
static const char *slog_name(u8 c) {
    return c == 0x03 ? "read" : c == 0x0B ? "fast read" : c == 0x02 ? "program" : c == 0x0A ? "page write" :
        c == 0xDB ? "page erase" : c == 0xD8 ? "sector erase" : c == 0x20 ? "subsector erase" : c == 0x05 ? "status" :
        c == 0x06 ? "write enable" : c == 0x04 ? "write disable" : c == 0x9F ? "id" : "UNKNOWN";
}
static void slog_write(void) {   /* the pending merged line */
    if (!g_sl.pcount || g_sl.n > 2000 || !g_save_path[0]) { g_sl.pcount = 0; return; }
    if (!g_sl.f) {
        char p[1100]; snprintf(p, sizeof p, "%ssave-log.txt", save_dir());
        g_sl.f = fopen(p, "a");
        if (!g_sl.f) { g_sl.n = 99999; return; }
        fprintf(g_sl.f, "== run started\n");
    }
    fprintf(g_sl.f, "frame %-8llu %-12s x%-5u %06X..%06X  %7u bytes  (%u status checks)\n", (unsigned long long)g_sl.pframe,
            slog_name(g_sl.pcmd), g_sl.pcount, g_sl.paddr, g_sl.pend, g_sl.pbytes, g_sl.ppolls);
    fflush(g_sl.f);
    g_sl.n++; g_sl.pcount = 0;
}
static void slog_end(void) {   /* a command finished: add it to the pending line, or start a new one */
    if (g_sl.cmd == 0xFF) return;
    if (g_sl.cmd == 0x05 || g_sl.cmd == 0x06) { g_sl.ppolls++; g_sl.cmd = 0xFF; return; }   /* status / write enable: counted on the line */
    u32 bytes = g_sl.len > (u32)g_save_addr_bytes ? g_sl.len - (u32)g_save_addr_bytes : 0;
    int addressed = g_sl.cmd == 0x03 || g_sl.cmd == 0x0B || g_sl.cmd == 0x02 || g_sl.cmd == 0x0A;
    if (g_sl.pcount && g_sl.pcmd == g_sl.cmd && (!addressed || g_sl.addr == g_sl.pend)) {
        g_sl.pcount++; g_sl.pbytes += bytes; if (addressed) g_sl.pend = g_sl.addr + bytes;
    } else {
        slog_write();
        g_sl.pcmd = g_sl.cmd; g_sl.paddr = g_sl.addr; g_sl.pend = g_sl.addr + (addressed ? bytes : 0);
        g_sl.pbytes = bytes; g_sl.pcount = 1; g_sl.pframe = g_frames; g_sl.ppolls = 0;
    }
    g_sl.cmd = 0xFF;
}
/* once a second or so (save_tick): a line left pending for a while is written out */
void save_log_tick(void) { if (g_sl.pcount && g_frames - g_sl.pframe > 60) slog_write(); }
static u8 spi_xfer(u8 in) {
    u8 out = 0xFF;
    if (g_spi_pos == 0) { slog_end(); g_sl.cmd = in; g_sl.len = 0; g_sl.addr = 0; }
    else { g_sl.len++; if (g_spi_pos == (u32)g_save_addr_bytes) g_sl.addr = (g_spi_addr << 8) | in; }
    if (getenv("PH_SPILOG")) { if (g_spi_pos == 0) fprintf(stderr, "\nSPI:"); if (g_spi_pos < 12) fprintf(stderr, " %02x", in); else if (g_spi_pos == 12) fprintf(stderr, " ..."); }
    if (g_spi_pos == 0) {
        g_spi_cmd = in;
        g_spi_addr = 0;
        switch (in) {
        case 0x06: g_spi_status |= 2; break;     /* WREN */
        case 0x04: g_spi_status &= ~2; break;    /* WRDI */
        }
        g_spi_pos = 1;
        return out;
    }
    switch (g_spi_cmd) {
    case 0x05: out = g_spi_status; break;        /* RDSR */
    case 0x03: case 0x0B: case 0x02: case 0x0A: {  /* READ / FAST READ / PAGE PROGRAM / PAGE WRITE */
        u32 hdr = g_save_addr_bytes + (g_spi_cmd == 0x0B ? 1 : 0);
        if (g_spi_pos <= g_save_addr_bytes) {
            g_spi_addr = (g_spi_addr << 8) | in;
        } else if (g_spi_pos > hdr) {
            u32 a = g_spi_addr % SAVE_SIZE;
            if (g_spi_cmd == 0x03 || g_spi_cmd == 0x0B) { out = g_save[a]; g_spi_addr++; }
            else {
                g_save[a] = g_spi_cmd == 0x02 ? (g_save[a] & in) : in;
                g_save_dirty = 1; g_save_dirty_frame = g_frames;
                g_spi_addr = (g_spi_addr & ~0xFFu) | ((g_spi_addr + 1) & 0xFF);   /* wraps within the page */
            }
        }
        break;
    }
    case 0xDB: case 0xD8: case 0x20: {           /* PAGE / SECTOR erase */
        if (g_spi_pos <= g_save_addr_bytes) g_spi_addr = (g_spi_addr << 8) | in;
        if (g_spi_pos == g_save_addr_bytes) {
            u32 sz = g_spi_cmd == 0xDB ? 0x100 : g_spi_cmd == 0x20 ? 0x1000 : 0x10000;
            memset(&g_save[(g_spi_addr % SAVE_SIZE) & ~(sz - 1)], 0xFF, sz);
            g_save_dirty = 1; g_save_dirty_frame = g_frames;
        }
        break;
    }
    case 0x9F: out = g_spi_pos == 1 ? 0x20 : g_spi_pos == 2 ? 0x40 : g_game_ph ? 0x13 : 0x14; break;   /* JEDEC id: ST M25PE40 (PH) / M25PE80 (ST) */
    default: break;
    }
    g_spi_pos++;
    return out;
}

u32 card_read(int cpu, u32 o, int n) {
    (void)cpu;
    if (o == 0x100010) {
        u32 w = card_next_word();
        if (n == 4) return w;
        return w & ((1u << (n * 8)) - 1);
    }
    switch (o) {
    case 0x1A0: return n == 1 ? (g_auxspicnt & 0xFF) : (n == 2 ? g_auxspicnt : (g_auxspicnt | ((u32)g_auxspidata << 16)));
    case 0x1A1: return (g_auxspicnt >> 8) & 0xFF;
    case 0x1A2: return g_auxspidata;
    case 0x1A4: return n == 4 ? g_romctrl : (g_romctrl & 0xFFFF);
    case 0x1A6: return g_romctrl >> 16;
    case 0x1A7: return g_romctrl >> 24;
    default: return 0;
    }
}

void card_write_cmd(int cpu, u32 o, u32 v, int n) {
    if (o < 0x1A4) LOG(2, "auxspi%d w%d %03x = %x\n", cpu, n * 8, o, v);
    if (o >= 0x1A8 && o < 0x1B0) {
        for (int i = 0; i < n && o + i < 0x1B0; i++) g_cmd[o - 0x1A8 + i] = (v >> (8 * i)) & 0xFF;
        return;
    }
    switch (o) {
    case 0x1A0:
        if (n == 4) { g_auxspicnt = v & 0xFFFF; g_auxspidata = spi_xfer((v >> 16) & 0xFF); return; }
        /* releasing the hold bit means "the next byte is the last one"; the
         * transfer only ends after that byte (or when SPI is disabled) */
        if (n == 2) {
            if (!(v & 0x8000)) g_spi_pos = 0;
            g_auxspicnt = v & 0xFFFF;
        } else g_auxspicnt = (g_auxspicnt & 0xFF00) | (v & 0xFF);
        return;
    case 0x1A1: g_auxspicnt = (g_auxspicnt & 0xFF) | ((v & 0xFF) << 8); return;
    case 0x1A2:
        g_auxspidata = spi_xfer(v & 0xFF);
        if (!(g_auxspicnt & 0x40)) g_spi_pos = 0;
        return;
    case 0x1A4: {
        u32 w = g_romctrl;
        if (n == 4) w = v;
        else if (n == 2) w = (w & 0xFFFF0000u) | (v & 0xFFFF);
        else w = (w & ~0xFFu) | (v & 0xFF);
        int start = (w & 0x80000000u) && !(g_romctrl & 0x80000000u);
        g_romctrl = (w & ~0x00800000u) | (g_romctrl & 0x00800000u);
        if (start) card_start(cpu);
        return;
    }
    case 0x1A6: {
        u32 w = (g_romctrl & 0xFFFF) | ((v & 0xFFFF) << 16);
        int start = (w & 0x80000000u) && !(g_romctrl & 0x80000000u);
        g_romctrl = (w & ~0x00800000u) | (g_romctrl & 0x00800000u);
        if (start) card_start(cpu);
        return;
    }
    }
}
