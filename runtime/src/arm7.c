/* ARM7 co-processor: the game's real ARM7 binary + BIOS run on the port's own ARM
 * interpreter (armcore.c, ARMv4T); its peripherals are emulated here.
 * References: GBATEK; melonDS SPI.cpp / RTC.cpp / SPU.cpp. */
#include <time.h>
#include "rt.h"
#include "armcore.h"
#include "arm7blocks.h"

/* the ARM7's registers and the interpreter running it (armcore.c; up to 0.9.1 the Unicorn library: checked
 * against it through all 16 harness segments, every register and both RAM areas the same after every slice) */
static Cpu g_c7;
static ArmCore g_a7;

static void arm7_halt_now(void);
static u8 g_bios7[0x4000];
u8 g_wram7[0x10000];   /* (not static: the ARM7's compiled blocks read it directly) */
static u8 g_io7[0x800];
u32 spu_read(u32 o, int n);
void spu_write(u32 o, u32 v, int n);
void spu_reset(void);
/* Direct pointer to ARM7-visible RAM (used by the sound unit's DMA-like fetches). */
u8 *arm7_ptr(u32 a) {
    switch (a >> 24) {
    case 0x02: return &g_main[a & (MAIN_SIZE - 1)];
    case 0x03: return a < 0x03800000 ? &g_swram[a & 0x7FFF] : &g_wram7[a & 0xFFFF];
    default: return NULL;
    }
}
static u8 g_wifi[0x10000];
static u32 g_ie7, g_if7, g_ime7;
static u16 g_dispstat7;
static bool g_halted;
static u8 g_postflg7 = 1;
static u16 g_powcnt2 = 1;

void irq7_raise(int bit) { g_if7 |= 1u << bit; }
void arm7_set_halted(bool h) { g_halted = h; }
void disp7_set(int vblank, int hblank, int vmatch) {
    g_dispstat7 = (g_dispstat7 & ~7u) | (vblank ? 1 : 0) | (hblank ? 2 : 0) | (vmatch ? 4 : 0);
}
u16 disp7_stat(void) { return g_dispstat7; }

/* ------------------------------------------------------------ firmware */
static u8 g_fw[0x40000];
static u16 crc16(const u8 *p, u32 n, u16 crc) {
    for (u32 i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}
static void put16(u8 *p, u16 v) { p[0] = v & 0xFF; p[1] = v >> 8; }

/* Default user settings: nickname "Player", English, touch calibration as
 * melonDS generates it. */
static void fw_generate(void) {
    memset(g_fw, 0xFF, sizeof g_fw);
    memset(g_fw, 0, 0x200);
    memcpy(&g_fw[0x08], "MAC", 3); g_fw[0x0B] = 'P';
    put16(&g_fw[0x20], 0x3FE00 / 8);
    g_fw[0x1D] = 0xFF;            /* console type: original DS */
    g_fw[0x2F] = 5;               /* wifi version */
    put16(&g_fw[0x2C], 0x138);
    const u8 mac[6] = {0x00, 0x09, 0xBF, 0x11, 0x22, 0x33};
    memcpy(&g_fw[0x36], mac, 6);
    put16(&g_fw[0x3C], 0x3FFE);
    put16(&g_fw[0x2A], crc16(&g_fw[0x2C], 0x138, 0));
    for (int copy = 0; copy < 2; copy++) {
        u8 *u = &g_fw[0x3FE00 + copy * 0x100];
        memset(u, 0, 0x100);
        u[0] = 5;
        u[2] = 1;                  /* favourite colour */
        u[3] = 1; u[4] = 1;        /* birthday */
        const char *nick = "Player";
        for (int i = 0; nick[i]; i++) put16(&u[0x06 + i * 2], nick[i]);
        put16(&u[0x1A], 6);
        put16(&u[0x58], 0x02DF); put16(&u[0x5A], 0x032C); u[0x5C] = 0x20; u[0x5D] = 0x20;
        put16(&u[0x5E], 0x0D3B); put16(&u[0x60], 0x0CE7); u[0x62] = 0xE0; u[0x63] = 0xA0;
        put16(&u[0x64], 0x0001 | (1 << 4) | (1 << 5) | (1 << 6)); /* English */
        put16(&u[0x70], copy);     /* update counter */
        put16(&u[0x72], crc16(u, 0x70, 0xFFFF));
    }
}
const u8 *fw_user_settings(void) { return &g_fw[0x3FE00]; }
const u8 *fw_mac(void) { return &g_fw[0x36]; }   /* the console's Wi-Fi MAC address (firmware header) */

/* ---------------------------------------------------------------- SPI */
static u16 g_spicnt;
static u8 g_spidata;
static int g_spi_dev = -1, g_spi_pos;
static u8 g_spi_cmd;
static u32 g_fw_addr;
static u8 g_pm_regs[8] = {0x0D, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
static u16 g_tsc_result;
static u8 g_fw_status;

int g_mic_test[4];
static void tsc_command(u8 cmd) {
    int ch = (cmd >> 4) & 7;
    /* map screen -> ADC with the calibration above */
    int x = g_touch_x, y = g_touch_y;
    switch (ch) {
    case 1: g_tsc_result = g_touch_down ? (u16)(0x032C + (y - 0x20) * (0x0CE7 - 0x032C) / (0xA0 - 0x20)) : 0xFFF; break;
    case 5: g_tsc_result = g_touch_down ? (u16)(0x02DF + (x - 0x20) * (0x0D3B - 0x02DF) / (0xE0 - 0x20)) : 0; break;
    case 0: g_tsc_result = 0x800; break;   /* temperature */
    case 6: {   /* microphone: silence, or loud noise while the "blow" input is held */
        extern int g_assist_mic;
        { extern u64 g_mic_read_frame; g_mic_read_frame = g_frames; }
        { static int on = -1; static unsigned n; static u64 last; if (on < 0) on = getenv("PH_MICLOG") != NULL;
          n++; if (on && g_frames - last >= 120) { fprintf(stderr, "[mic] f%llu %u samples (cmd %02x)\n", (unsigned long long)g_frames, n, cmd); n = 0; last = g_frames; } }
        static u32 seed = 12345;
        seed = seed * 1103515245u + 12345u;
        {   /* g_assist_mic: 0 quiet, 1 full (the blow button), 2..255 a level (mashing) */
            int amp = g_assist_mic == 1 ? 0x7FF : g_assist_mic > 1 ? g_assist_mic * 0x780 / 255 : 0;
            /* Blowing: the game's detector (main 02015740) wants what a real breath does
             * to the DS's microphone: samples driven into the rails (peak >= 126 of 127,
             * and many samples there) with fast, irregular zero crossings; it answers
             * with a strength that grows with the crossing rate. Full-scale noise with
             * a random sign is that. (At 0x780 the peak was 120 and nothing ever blew.) */
            int dev = amp - ((seed >> 8) & (g_assist_mic == 1 ? 0x0F : 0x7F));
            if (dev < 0) dev = 0;
            g_tsc_result = (u16)(((seed >> 16) & 1) ? 0x800 + dev : 0x800 - dev);
            if (!g_assist_mic) { int hostmic_sample(int *out); int v; if (hostmic_sample(&v)) g_tsc_result = (u16)v; }   /* the player's own microphone (hostmic.c), when no button is doing its job */
            extern int g_mic_test[4];   /* (harness: micwave MODE PERIOD AMP JITTER) */
            if (g_mic_test[0] && g_assist_mic) {
                static u32 ph; static int walk; ph++;
                int P = g_mic_test[1] > 0 ? g_mic_test[1] : 1, A = g_mic_test[2], J = g_mic_test[3], v = 0;
                int jit = J ? (int)((seed >> 4) % (u32)(2 * J + 1)) - J : 0;
                if (g_mic_test[0] == 1) v = (ph % (u32)P) * 2 < (u32)P ? A : -A;                       /* square */
                else if (g_mic_test[0] == 2) { int t = (int)(ph % (u32)P) * 4; v = t < P ? A * t / P : t < 3 * P ? A - A * (t - P) / P : -A + A * (t - 3 * P) / P; }   /* triangle */
                else if (g_mic_test[0] == 3) { walk += (int)((seed >> 12) % (u32)(2 * P + 1)) - P; if (walk > A) walk = A; if (walk < -A) walk = -A; v = walk; }   /* a random walk held by the rails */
                else if (g_mic_test[0] == 4) v = A;                                                   /* held at the rail */
                v += jit;
                if (v > 0x7FF) v = 0x7FF; if (v < -0x800) v = -0x800;
                g_tsc_result = (u16)(0x800 + v);
            }
        }
        break;
    }
    default: g_tsc_result = 0xFFF; break;
    }
}

static u8 spi_xfer7(u8 in) {
    u8 out = 0;
    switch (g_spi_dev) {
    case 0:   /* power management */
        if (g_spi_pos == 0) { g_spi_cmd = in; out = 0; }
        else {
            int reg = g_spi_cmd & 7;
            if (g_spi_cmd & 0x80) out = g_pm_regs[reg];
            else { g_pm_regs[reg] = in; out = 0; }
        }
        break;
    case 1:   /* firmware flash (ST M45PE20-like), after melonDS SPI_Firmware */
        if (g_spi_pos == 0) {
            g_spi_cmd = in; g_fw_addr = 0;
            if (in == 0x06) g_fw_status |= 0x02;        /* WREN */
            else if (in == 0x04) g_fw_status &= ~0x02;  /* WRDI */
        } else switch (g_spi_cmd) {
        case 0x03: case 0x0B:   /* READ / FAST READ */
            if (g_spi_pos <= 3) g_fw_addr = (g_fw_addr << 8) | in;
            else if (g_spi_cmd == 0x03 || g_spi_pos > 4) { out = g_fw[g_fw_addr & 0x3FFFF]; g_fw_addr++; }
            break;
        case 0x0A: case 0x02:   /* PAGE WRITE / PAGE PROGRAM */
            if (g_spi_pos <= 3) g_fw_addr = (g_fw_addr << 8) | in;
            else if (g_fw_status & 0x02) {
                u32 a = g_fw_addr & 0x3FFFF;
                g_fw[a] = g_spi_cmd == 0x02 ? (g_fw[a] & in) : in;
                g_fw_addr = (g_fw_addr & ~0xFFu) | ((g_fw_addr + 1) & 0xFF);
            }
            break;
        case 0xDB: case 0xD8:   /* PAGE / SECTOR ERASE */
            if (g_spi_pos <= 3) g_fw_addr = (g_fw_addr << 8) | in;
            if (g_spi_pos == 3 && (g_fw_status & 0x02)) {
                u32 sz = g_spi_cmd == 0xDB ? 0x100 : 0x10000;
                memset(&g_fw[(g_fw_addr & 0x3FFFF) & ~(sz - 1)], 0xFF, sz);
            }
            break;
        case 0x05: out = g_fw_status; break;          /* RDSR */
        case 0x9F: out = g_spi_pos == 1 ? 0x20 : g_spi_pos == 2 ? 0x40 : 0x12; break;
        default: break;
        }
        break;
    case 2:   /* touchscreen controller */
        if (g_spi_pos == 0 || (in & 0x80)) { if (in & 0x80) tsc_command(in); g_spi_pos = 0; out = 0; }
        else if (g_spi_pos == 1) out = (g_tsc_result >> 5) & 0xFF;
        else if (g_spi_pos == 2) out = (g_tsc_result << 3) & 0xFF;
        break;
    }
    g_spi_pos++;
    return out;
}

static void spi_deselect(void) {
    if (g_spi_dev == 1 && g_spi_pos > 0 && (g_spi_cmd == 0x0A || g_spi_cmd == 0x02 || g_spi_cmd == 0xDB || g_spi_cmd == 0xD8))
        g_fw_status &= ~0x02;
    g_spi_dev = -1; g_spi_pos = 0;
}

static void spicnt_write(u16 v) {
    int dev = (v >> 8) & 3;
    if (!(v & 0x8000)) { spi_deselect(); }
    else if (g_spi_dev != dev) { g_spi_dev = dev; g_spi_pos = 0; }
    g_spicnt = (g_spicnt & 0x80) | (v & ~0x80);
}

static void spidata_write(u8 v) {
    if (!(g_spicnt & 0x8000)) return;
    if (g_spi_dev < 0) { g_spi_dev = (g_spicnt >> 8) & 3; g_spi_pos = 0; }
    g_spidata = spi_xfer7(v);
    if (!(g_spicnt & 0x800)) spi_deselect();   /* chip-select released */
    if (g_spicnt & 0x4000) irq7_raise(IRQ_SPI);
}

/* ---------------------------------------------------------------- RTC
 * Seiko S-35180 over a 3-wire serial port at 0x04000138, modelled after
 * melonDS RTC.cpp: bits move LSB-first on writes with SCK low; commands are
 * normalised to the form R CCC 0110 (bit 7 = read, bits 6-4 = command). */
static u16 g_rtc_io;
static u8 g_rtc_in, g_rtc_inbit, g_rtc_inpos, g_rtc_cur;
static u8 g_rtc_out[8], g_rtc_outbit, g_rtc_outpos;
static u8 g_rtc_status1 = 0x80, g_rtc_status2 = 0x00;
static u8 g_rtc_alarm1[3], g_rtc_alarm2[3], g_rtc_adjust, g_rtc_free;
static long g_rtc_offset;   /* seconds added to host time by RTC writes */
/* --rtc "YYYY-MM-DD HH:MM:SS": start the clock there and advance it with emulated
 * time instead of the host clock, so test runs are reproducible on any machine */
static long long g_rtc_fixed = -1;
static time_t rtc_host_now(void) {
    if (g_rtc_fixed >= 0) return (time_t)(g_rtc_fixed + (long long)(g_now / 33513982ull));
    return time(NULL);
}
/* seconds since 1970 for a UTC calendar time (portable timegm) */
static long long utc_seconds(const struct tm *tm) {
    long long days = 0; int y = tm->tm_year + 1900;
    for (int k = 1970; k < y; k++) days += (k % 4 == 0 && (k % 100 != 0 || k % 400 == 0)) ? 366 : 365;
    static const int md[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    for (int k = 0; k < tm->tm_mon && k < 12; k++) days += md[k] + (k == 1 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)));
    days += tm->tm_mday - 1;
    return days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec;
}
void rtc_set_fixed(const char *s) {
    struct tm tm = {0};
    if (sscanf(s, "%d-%d-%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) < 3) return;
    tm.tm_year -= 1900; tm.tm_mon -= 1;
    g_rtc_fixed = utc_seconds(&tm);
}
static void local_tm(time_t t, struct tm *out) {
    if (g_rtc_fixed >= 0) {   /* fixed clock: no time zone, identical everywhere */
#ifdef _WIN32
        gmtime_s(out, &t);
#else
        gmtime_r(&t, out);
#endif
        return;
    }
#ifdef _WIN32
    localtime_s(out, &t);
#else
    localtime_r(&t, out);
#endif
}
static u8 bcd(int v) { return (u8)(((v / 10) << 4) | (v % 10)); }
static int unbcd(u8 v) { return (v >> 4) * 10 + (v & 15); }

static void rtc_datetime(u8 *o, int with_date) {
    time_t t = rtc_host_now() + g_rtc_offset;
    struct tm tm;
    local_tm(t, &tm);
    int i = 0;
    if (with_date) {
        o[i++] = bcd(tm.tm_year % 100);
        o[i++] = bcd(tm.tm_mon + 1);
        o[i++] = bcd(tm.tm_mday);
        o[i++] = (u8)tm.tm_wday;
    }
    int hr = tm.tm_hour;
    u8 h = (g_rtc_status1 & 0x02) ? bcd(hr) : bcd(hr % 12);
    if (hr >= 12) h |= 0x40;
    o[i++] = h;
    o[i++] = bcd(tm.tm_min);
    o[i++] = bcd(tm.tm_sec);
}

static void rtc_byte_in(u8 v) {
    if (g_rtc_inpos == 0) {
        if ((v & 0xF0) == 0x60) {
            static const u8 rev[16] = {0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE, 0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF};
            g_rtc_cur = (u8)(rev[v & 0xF] << 4) | 0x06;
        } else g_rtc_cur = v;
        memset(g_rtc_out, 0, sizeof g_rtc_out);
        if (g_rtc_cur & 0x80) {
            switch (g_rtc_cur & 0x70) {
            case 0x00: g_rtc_out[0] = g_rtc_status1; g_rtc_status1 &= 0x0F; break;   /* reading clears POC/BLD */
            case 0x40: g_rtc_out[0] = g_rtc_status2; break;
            case 0x20: rtc_datetime(g_rtc_out, 1); break;
            case 0x60: rtc_datetime(g_rtc_out, 0); break;
            case 0x10: memcpy(g_rtc_out, g_rtc_alarm1, 3); break;
            case 0x50: memcpy(g_rtc_out, g_rtc_alarm2, 3); break;
            case 0x30: g_rtc_out[0] = g_rtc_adjust; break;
            case 0x70: g_rtc_out[0] = g_rtc_free; break;
            }
        }
        return;
    }
    int pos = g_rtc_inpos - 1;
    switch (g_rtc_cur & 0x70) {
    case 0x00:
        if (pos == 0) {
            if (v & 0x01) { g_rtc_status1 = 0; g_rtc_status2 = 0; g_rtc_offset = 0; }   /* reset */
            g_rtc_status1 = (g_rtc_status1 & 0xF0) | (v & 0x0E);
        }
        break;
    case 0x40: if (pos == 0) g_rtc_status2 = v; break;
    case 0x20: case 0x60: {
        static u8 buf[7];
        int base = (g_rtc_cur & 0x70) == 0x20 ? 0 : 4;
        if (base + pos < 7) buf[base + pos] = v;
        if (base + pos == 6) {
            struct tm tm = {0};
            time_t now = rtc_host_now();
            local_tm(now, &tm);
            if (base == 0) { tm.tm_year = unbcd(buf[0]) + 100; tm.tm_mon = unbcd(buf[1] & 0x1F) - 1; tm.tm_mday = unbcd(buf[2] & 0x3F); }
            tm.tm_hour = unbcd(buf[4] & 0x3F); tm.tm_min = unbcd(buf[5] & 0x7F); tm.tm_sec = unbcd(buf[6] & 0x7F);
            tm.tm_isdst = -1;
            g_rtc_offset = g_rtc_fixed >= 0 ? (long)(utc_seconds(&tm) - (long long)now) : (long)(mktime(&tm) - now);
        }
        break;
    }
    case 0x10: if (pos < 3) g_rtc_alarm1[pos] = v; break;
    case 0x50: if (pos < 3) g_rtc_alarm2[pos] = v; break;
    case 0x30: if (pos == 0) g_rtc_adjust = v; break;
    case 0x70: if (pos == 0) g_rtc_free = v; break;
    }
}

static void rtc_write(u16 val, int byte) {
    if (byte) val |= g_rtc_io & 0xFF00;
    if (val & 0x0004) {   /* chip select */
        if (!(g_rtc_io & 0x0004)) {
            g_rtc_in = g_rtc_inbit = g_rtc_inpos = 0;
            g_rtc_outbit = g_rtc_outpos = 0;
            memset(g_rtc_out, 0, sizeof g_rtc_out);
        } else if (!(val & 0x0002)) {   /* SCK low: one bit */
            if (val & 0x0010) {         /* SIO is an output: CPU -> RTC */
                if (val & 0x0001) g_rtc_in |= 1u << g_rtc_inbit;
                if (++g_rtc_inbit >= 8) { g_rtc_inbit = 0; rtc_byte_in(g_rtc_in); g_rtc_in = 0; g_rtc_inpos++; }
            } else {                    /* RTC -> CPU */
                if (g_rtc_out[g_rtc_outpos] & (1u << g_rtc_outbit)) g_rtc_io |= 1; else g_rtc_io &= ~1u;
                if (++g_rtc_outbit >= 8) { g_rtc_outbit = 0; if (g_rtc_outpos < 7) g_rtc_outpos++; }
            }
        }
    }
    if (val & 0x0010) g_rtc_io = val;
    else g_rtc_io = (g_rtc_io & 0x0001) | (val & 0xFFFE);
}
static u16 rtc_read(void) { return g_rtc_io; }

/* HALTCNT write: the store completes; the CPU waits from the next instruction */
static void arm7_halt_now(void) { g_halted = true; g_a7.stop = 1; }

/* --------------------------------------------------------------- IO7 */
static u32 rd_le(const void *p, int n) { u32 v = 0; memcpy(&v, p, n); return v; }
static void wr_le(void *p, u32 v, int n) { memcpy(p, &v, n); }

static u32 io7_read(u32 a, int n) {
    if ((a & 0xFFF00000) == 0x04100000) {
        if (a == 0x04100000) return ipc_read(7, 0x100000, n);
        if (a == 0x04100010) return card_read(7, 0x100010, n);
        return 0;
    }
    if (a >= 0x04800000) return rd_le(&g_wifi[a & 0xFFFF], n);
    u32 o = a & 0xFFFFFF;
    if (o >= 0x400 && o < 0x520) return spu_read(o - 0x400, n);
    switch (o & ~3u) {
    case 0x004: { u32 w = g_dispstat7 | ((u32)g_vcount << 16); return rd_le((u8 *)&w + (o & 3), n); }
    case 0x0B0: case 0x0B4: case 0x0B8: case 0x0BC: case 0x0C0: case 0x0C4: case 0x0C8:
    case 0x0CC: case 0x0D0: case 0x0D4: case 0x0D8: case 0x0DC:
        return dma_read(7, o, n);
    case 0x100: case 0x104: case 0x108: case 0x10C: return timer_read(7, o, n);
    case 0x130: { u32 w = g_keys; return rd_le((u8 *)&w + (o & 3), n); }
    case 0x134: {
        extern int g_fold;
        u16 ext = (g_extkeys & 0x3) | 0x34 | (g_touch_down ? 0 : 0x40) | (g_fold ? 0x80 : 0);
        u32 w = 0x8000 | ((u32)ext << 16);   /* RCNT | EXTKEYIN */
        return rd_le((u8 *)&w + (o & 3), n);
    }
    case 0x138: return o == 0x138 ? rtc_read() : 0;
    case 0x180: case 0x184: case 0x188: return ipc_read(7, o, n);
    case 0x1A0: case 0x1A4: case 0x1A8: case 0x1AC: case 0x1B0: case 0x1B4: case 0x1B8:
        return card_read(7, o, n);
    case 0x1C0: {
        u32 w = g_spicnt | ((u32)g_spidata << 16);
        return rd_le((u8 *)&w + (o & 3), n);
    }
    case 0x204: { u32 w = g_io9[0x204] | (g_io9[0x205] << 8); return rd_le((u8 *)&w + (o & 3), n); }
    case 0x208: return g_ime7;
    case 0x210: return rd_le((u8 *)&g_ie7 + (o & 3), n);
    case 0x214: return rd_le((u8 *)&g_if7 + (o & 3), n);
    case 0x240: {   /* VRAMSTAT, WRAMSTAT */
        u32 w = 0;
        if ((g_io9[0x242] & 0x87) == 0x82) w |= 1;
        if ((g_io9[0x243] & 0x87) == 0x82) w |= 2;
        w |= (u32)g_wramcnt << 8;
        return rd_le((u8 *)&w + (o & 3), n);
    }
    case 0x300: { u32 w = g_postflg7; return rd_le((u8 *)&w + (o & 3), n); }
    case 0x304: return g_powcnt2;
    }
    if (o < 0x800) return rd_le(&g_io7[o], n);
    return 0;
}

static void io7_write(u32 a, u32 v, int n) {
    if ((a & 0xFFF00000) == 0x04100000) return;
    if (a >= 0x04800000) { wr_le(&g_wifi[a & 0xFFFF], v, n); return; }
    u32 o = a & 0xFFFFFF;
    LOG(3, "io7 w%d %08x = %08x\n", n * 8, a, v);
    if (o >= 0x400 && o < 0x520) { spu_write(o - 0x400, v, n); return; }
    switch (o & ~3u) {
    case 0x004:
        if (o < 0x006) { u32 w = g_dispstat7; wr_le((u8 *)&w + (o & 3), v, n > 2 ? 2 : n); g_dispstat7 = (g_dispstat7 & 7) | (w & 0xFFF8); }
        return;
    case 0x0B0: case 0x0B4: case 0x0B8: case 0x0BC: case 0x0C0: case 0x0C4: case 0x0C8:
    case 0x0CC: case 0x0D0: case 0x0D4: case 0x0D8: case 0x0DC:
        dma_write(7, o, v, n); return;
    case 0x100: case 0x104: case 0x108: case 0x10C: timer_write(7, o, v, n); return;
    case 0x138: if (o == 0x138) rtc_write(v & 0xFFFF, n == 1); return;
    case 0x180: case 0x184: case 0x188: ipc_write(7, o, v, n); return;
    case 0x1A0: case 0x1A4: case 0x1A8: case 0x1AC: case 0x1B0: case 0x1B4: case 0x1B8:
        card_write_cmd(7, o, v, n); return;
    case 0x1C0:
        if (o == 0x1C0) { spicnt_write(v & 0xFFFF); if (n == 4) spidata_write((v >> 16) & 0xFF); }
        else if (o == 0x1C2) spidata_write(v & 0xFF);
        return;
    case 0x208: g_ime7 = v & 1; return;
    case 0x210: wr_le((u8 *)&g_ie7 + (o & 3), v, n); return;
    case 0x214: { u32 m = 0; wr_le((u8 *)&m + (o & 3), v, n); g_if7 &= ~m; return; }
    case 0x300:
        if (o == 0x300) { g_postflg7 = v & 1; if (n >= 2 && (v >> 8) & 0xC0) arm7_halt_now(); }
        else if (o == 0x301 && (v & 0xC0)) arm7_halt_now();
        return;
    case 0x304: g_powcnt2 = v & 3; return;
    }
    if (o < 0x800) wr_le(&g_io7[o], v, n);
}


/* the ARM7's memory map (shared WRAM and the ARM7's own WRAM are mirrored through their
 * whole areas, as on the DS) */
static u8 *mem7_ptr(u32 a) {
    switch (a >> 24) {
    case 0x00: return a < sizeof g_bios7 ? &g_bios7[a] : NULL;
    case 0x02: return &g_main[a & (MAIN_SIZE - 1)];
    case 0x03: return a < 0x03800000 ? &g_swram[a & 0x7FFF] : &g_wram7[a & 0xFFFF];
    default: return NULL;
    }
}
/* the compiled blocks' bytes, a bit per halfword (by where the bytes really are): a write over one makes every block be
 * checked again against memory before it next runs (g_a7epoch). (4 KiB pages were too coarse: the ARM7's variables share
 * pages with its code, and every write to them sent every block through a new check.) */
static u32 g_a7cb_main[MAIN_SIZE >> 6], g_a7cb_sw[0x8000 >> 6], g_a7cb_w7[0x10000 >> 6];
static u32 g_a7epoch = 1;
static u32 *a7_cbits(u32 a, u32 *bit) {
    switch (a >> 24) {
    case 0x02: *bit = (a & (MAIN_SIZE - 1)) >> 1; return g_a7cb_main;
    case 0x03: if (a < 0x03800000) { *bit = (a & 0x7FFF) >> 1; return g_a7cb_sw; } *bit = (a & 0xFFFF) >> 1; return g_a7cb_w7;
    default: return NULL;
    }
}
static inline void a7_code_written(u32 a, int n) {
    u32 b, *m = a7_cbits(a, &b);
    if (!m) return;
    if ((m[b >> 5] >> (b & 31)) & 1) { g_a7epoch++; return; }
    if (n == 4 && ((m[(b + 1) >> 5] >> ((b + 1) & 31)) & 1)) g_a7epoch++;
}
static u32 mem7_rd(u32 a, int n) {
    u8 *p = mem7_ptr(a);
    if (p) { u32 v = 0; memcpy(&v, p, (size_t)n); return v; }
    switch (a >> 24) {
    case 0x04: return io7_read(a, n);
    case 0x06: {
        u32 off = a & 0x3FFFF, v = 0; int bank = off >= 0x20000 ? 3 : 2;
        if ((g_io9[0x240 + bank] & 0x87) == 0x82) memcpy(&v, &g_vram[bank][off & 0x1FFFF], (size_t)n);
        return v;
    }
    case 0x08: case 0x09: return n == 1 ? 0xFF : n == 2 ? 0xFFFF : 0xFFFFFFFFu;
    }
    { static int said; if (said++ < 8) LOG(0, "ARM7 read from nothing at %08x (pc %08x)\n", a, g_a7.pc); }
    return 0;
}
static void mem7_wr(u32 a, u32 v, int n) {
    u8 *p = mem7_ptr(a);
    if (p && (a >> 24) != 0x00) { memcpy(p, &v, (size_t)n); a7_code_written(a, n); return; }
    switch (a >> 24) {
    case 0x04: io7_write(a, v, n); return;
    case 0x06: {
        u32 off = a & 0x3FFFF; int bank = off >= 0x20000 ? 3 : 2;
        if ((g_io9[0x240 + bank] & 0x87) == 0x82) memcpy(&g_vram[bank][off & 0x1FFFF], &v, (size_t)n);
        return;
    }
    case 0x08: case 0x09: return;
    }
    { static int said; if (said++ < 8) LOG(0, "ARM7 write to nothing at %08x (pc %08x)\n", a, g_a7.pc); }
}
static u32 m7_rd8(u32 a) { return mem7_rd(a, 1); }
static u32 m7_rd16(u32 a) { return mem7_rd(a, 2); }
static u32 m7_rd32(u32 a) { return mem7_rd(a, 4); }
static void m7_wr8(u32 a, u32 v) { mem7_wr(a, v & 0xFF, 1); }
static void m7_wr16(u32 a, u32 v) { mem7_wr(a, v & 0xFFFF, 2); }
static void m7_wr32(u32 a, u32 v) { mem7_wr(a, v, 4); }
static const ArmBus k_bus7 = { m7_rd8, m7_rd16, m7_rd32, m7_wr8, m7_wr16, m7_wr32, m7_rd16, m7_rd32 };
static int a7_undef(ArmCore *a, u32 ins, int thumb) {
    DIE("ARM7 undefined instruction %0*x at pc=%08x\n", thumb ? 4 : 8, ins, a->pc - (thumb ? 2 : 4));
    return 1;
}

u32 arm7_bus_rd8(u32 a) { return mem7_rd(a, 1); }
u32 arm7_bus_rd16(u32 a) { return mem7_rd(a & ~1u, 2); }
u32 arm7_bus_rd32(u32 a) { return mem7_rd(a & ~3u, 4); }
void arm7_bus_wr8(u32 a, u32 v) { mem7_wr(a, v & 0xFF, 1); }
void arm7_bus_wr16(u32 a, u32 v) { mem7_wr(a & ~1u, v & 0xFFFF, 2); }
void arm7_bus_wr32(u32 a, u32 v) { mem7_wr(a & ~3u, v, 4); }

/* ------------------------------------------------------------- the compiled blocks
 * A slice runs compiled blocks (gen/arm7_blocks.c) where one starts at the PC, fits in what is left of the slice and
 * its bytes are those in memory (checked once, and again after any write to a page holding one); elsewhere (the BIOS,
 * code no run has reached, the end of a slice) the interpreter, until a jump lands on a block. So the ARM7 runs the same
 * instructions, the same number in each slice, as with the interpreter alone (PH_A7LOG gives the same file);
 * PH_A7BLOCKS=0 runs the interpreter alone. */
static int *g_a7hash; static u32 g_a7hmask; static u32 *g_a7ok;
static int *g_a7nk; static u32 *g_a7npc;   /* (each block's last successor: the block that ran next, and its pc | Thumb) */
static int g_a7on = -1, g_a7seek, g_a7hit;
static u64 g_a7_blk_steps, g_a7_int_steps;
static u32 g_a7miss_[3], *g_a7miss = g_a7miss_;   /* (interpreted steps: in the BIOS, a block that didn't fit, no block) */
static u32 a7_hkey(u32 pc, int th) { u32 k = pc | (u32)th; k ^= k >> 13; k *= 0x9E3779B1u; return k ^ (k >> 16); }
static void a7_blocks_init(void) {
    const char *e = getenv("PH_A7BLOCKS");
    g_a7on = !(e && !strcmp(e, "0")) && g_a7nblocks > 0;
    if (!g_a7on) return;
    u32 sz = 1; while (sz < (u32)g_a7nblocks * 2) sz <<= 1;
    g_a7hmask = sz - 1; g_a7hash = malloc(sizeof(int) * sz); g_a7ok = calloc((size_t)g_a7nblocks, sizeof(u32));
    g_a7nk = malloc(sizeof(int) * (size_t)g_a7nblocks); g_a7npc = malloc(sizeof(u32) * (size_t)g_a7nblocks);
    for (int k = 0; k < g_a7nblocks; k++) { g_a7nk[k] = -1; g_a7npc[k] = 1; }
    for (u32 i = 0; i < sz; i++) g_a7hash[i] = -1;
    for (int k = 0; k < g_a7nblocks; k++) {
        const A7Block *b = &g_a7blocks[k];
        u32 h = a7_hkey(b->addr, b->thumb) & g_a7hmask;
        while (g_a7hash[h] >= 0) h = (h + 1) & g_a7hmask;
        g_a7hash[h] = k;
        for (u32 x = b->addr; x < b->addr + b->size; x += 2) { u32 bit, *m = a7_cbits(x, &bit); if (m) m[bit >> 5] |= 1u << (bit & 31); }
    }
    LOG(1, "ARM7: %d compiled blocks\n", g_a7nblocks);
}
static int a7_find(u32 pc, int th) {
    u32 h = a7_hkey(pc, th) & g_a7hmask;
    for (int k; (k = g_a7hash[h]) >= 0; h = (h + 1) & g_a7hmask)
        if (g_a7blocks[k].addr == pc && g_a7blocks[k].thumb == th) return k;
    return -1;
}
static int a7_valid(int k) {
    if (g_a7ok[k] == g_a7epoch) return 1;
    if (g_a7ok[k] == ~g_a7epoch) return 0;
    const A7Block *b = &g_a7blocks[k];
    u8 *p = mem7_ptr(b->addr), *q = mem7_ptr(b->addr + b->size - 1);
    int ok = p && q && q == p + b->size - 1 && !memcmp(p, &g_a7code[b->off], b->size);
    g_a7ok[k] = ok ? g_a7epoch : ~g_a7epoch;
    return ok;
}
static void a7_branched(ArmCore *a, u32 target) {   /* (the interpreter: a jump landed on a block's start) */
    if (g_a7seek && a7_find(target & ~1u, (int)(target & 1)) >= 0) { g_a7hit = 1; a->stop = 1; }
}
static u64 a7_exec(u64 n) {
    if (g_a7on < 0) a7_blocks_init();
    if (!g_a7on) return arm_run(&g_a7, n);
    u64 done = 0, blk = 0;
    int prev = -1;
    g_a7.stop = 0;
    while (done < n && !g_a7.stop) {
        int th = (g_c7.cpsr >> 5) & 1, k;
        u32 key = g_a7.pc | (u32)th;
        if (prev >= 0 && g_a7npc[prev] == key) k = g_a7nk[prev];
        else { k = a7_find(g_a7.pc, th); if (prev >= 0) { g_a7npc[prev] = key; g_a7nk[prev] = k; } }
        prev = -1;
        if (k >= 0 && !a7_valid(k)) k = -1;   /* (its bytes changed: the interpreter, to the next jump) */
        if (k >= 0 && g_a7blocks[k].steps <= n - done) {
            int r = g_a7blocks[k].fn(&g_a7);
            done += (u64)r; blk += (u64)r;
            prev = k;
            continue;
        }
        g_a7seek = 1; g_a7hit = 0;
        u32 ipc = g_a7.pc;
        u64 r = arm_run(&g_a7, k >= 0 ? 1 : n - done);
        if (g_a7miss) { u32 *m = &g_a7miss[ipc < 0x4000 ? 0 : k >= 0 ? 1 : 2]; *m += (u32)r; }   /* (on a block that doesn't fit or no longer matches: one step) */
        g_a7seek = 0;
        done += r;
        if (g_a7hit && !g_halted) g_a7.stop = 0;
        g_a7hit = 0;
        if (!r) break;
    }
    g_c7.r[15] = g_a7.pc;
    g_a7.executed += blk;
    g_a7_blk_steps += blk; g_a7_int_steps += done - blk;
    return done;
}

/* DMA helpers for ARM7-side transfers */
u32 arm7_rd(u32 a, int n) { return mem7_rd(a, n); }
void arm7_wr(u32 a, u32 v, int n) { mem7_wr(a, v, n); }

int arm7_init(const char *bios7_path) {
    FILE *f = fopen(bios7_path, "rb");
    if (!f) { LOG(0, "cannot open ARM7 BIOS %s\n", bios7_path); return -1; }
    if (fread(g_bios7, 1, sizeof g_bios7, f) != sizeof g_bios7) { fclose(f); return -1; }
    fclose(f);
    fw_generate();
    spu_reset();
    {   /* the direct-boot register state (as the BIOS / firmware leave it) */
        memset(&g_c7, 0, sizeof g_c7); memset(&g_a7, 0, sizeof g_a7);
        g_a7.c = &g_c7; g_a7.bus = &k_bus7; g_a7.v5 = 0; g_a7.vectors = 0; g_a7.stop_at = ~0u; g_a7.undef = a7_undef; g_a7.branched = a7_branched;
        g_c7.cpsr = 0xD3;
        g_c7.r[13] = 0x0380FFDC; cpu_set_mode(&g_c7, 0x12);
        g_c7.r[13] = 0x0380FFB0; cpu_set_mode(&g_c7, 0x1F);
        g_c7.r[13] = 0x0380FF00;
        g_c7.cpsr = 0xDF;
        arm_jump(&g_a7, *(u32 *)&g_rom[0x34]);
        g_halted = false;
    }
    return 0;
}

static u64 g_arm7_debt;
static u64 g_arm7_instrs;

/* PH_A7LOG=FILE: after every ARM7 slice, its instruction count, registers and (every 64th
 * slice) a checksum of its two RAM areas, to compare two builds' runs (test runs are
 * deterministic: the first differing line is the first difference; this is how the
 * interpreter was checked against Unicorn) */
static void a7_regs(u32 *r, u32 *cpsr) {
    for (int i = 0; i < 15; i++) r[i] = g_c7.r[i];
    r[15] = g_a7.pc; *cpsr = arm_cpsr(&g_c7);
}
static void a7_log(void) {
    static FILE *f; static int on = -1; static u64 n;
    if (on < 0) { const char *e = getenv("PH_A7LOG"); on = e != NULL; if (on) f = fopen(e, "w"); if (!f) on = 0; }
    if (!on) return;
    u32 r[16], cpsr; a7_regs(r, &cpsr);
    fprintf(f, "%llu f%llu", (unsigned long long)g_arm7_instrs, (unsigned long long)g_frames);
    for (int i = 0; i < 16; i++) fprintf(f, " %08x", r[i]);
    fprintf(f, " %08x h%d", cpsr & ~0x20u, (int)g_halted);
    if (n++ % 64 == 0) {
        u32 h = 2166136261u;
        for (size_t i = 0; i < sizeof g_wram7; i++) h = (h ^ g_wram7[i]) * 16777619u;
        for (size_t i = 0; i < 0x8000; i++) h = (h ^ g_swram[i]) * 16777619u;
        fprintf(f, " m%08x", h);
    }
    fputc('\n', f);
}

/* PH_A7TIME=1: the share of the program's time the ARM7 interpreter takes, printed at exit */
static double a7_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double g_a7t_in, g_a7t_start, g_a7t_t0; static int g_a7t_on = -1;
static void a7_time_report(void) {
    double all = a7_now() - g_a7t_start;
    fprintf(stderr, "ARM7 time: %.2f s of %.2f s (%.1f%%), %llu instructions, %.0f M instructions a second\n",
            g_a7t_in, all, all > 0 ? 100 * g_a7t_in / all : 0, (unsigned long long)g_arm7_instrs, g_a7t_in > 0 ? g_arm7_instrs / g_a7t_in / 1e6 : 0);
    if (g_a7_blk_steps) fprintf(stderr, "ARM7 compiled blocks ran %.1f%% of its instructions (interpreted: BIOS %u, block too long %u, no block %u)\n",
                                100.0 * (double)g_a7_blk_steps / (double)(g_a7_blk_steps + g_a7_int_steps), g_a7miss[0], g_a7miss[1], g_a7miss[2]);
}
static void a7_time(int end) {
    if (g_a7t_on < 0) { g_a7t_on = getenv("PH_A7TIME") != NULL; if (g_a7t_on) { g_a7t_start = a7_now(); atexit(a7_time_report); } }
    if (!g_a7t_on) return;
    if (!end) g_a7t_t0 = a7_now(); else g_a7t_in += a7_now() - g_a7t_t0;
    { static u64 last; if (end && g_frames - last >= 1800) { last = g_frames; a7_time_report(); } }
}

/* PH_A7PROF=FILE: which ARM7 code runs (for tools/arm7prof.py, the list the ARM7's blocks are compiled from). One byte per
 * halfword of the ARM7's three code areas: 1 an ARM instruction starts here, 2 a Thumb one, 4 reached by a jump (a block
 * starts here). Run one instruction at a time (slow: profiling only); the file is written every 1,800 frames, since the
 * harness ends the program without a normal exit. */
#define P7_BIOS 0x4000u
#define P7_MAIN 0x80000u   /* 0x02380000.. */
#define P7_WRAM 0x18000u   /* 0x037F8000.. */
static u8 *g_p7; static const char *g_p7path;
static u8 *p7_at(u32 a) {
    if (a < P7_BIOS) return &g_p7[a >> 1];
    if (a - 0x02380000u < P7_MAIN) return &g_p7[(P7_BIOS + a - 0x02380000u) >> 1];
    if (a - 0x037F8000u < P7_WRAM) return &g_p7[(P7_BIOS + P7_MAIN + a - 0x037F8000u) >> 1];
    return NULL;
}
static void p7_write(void) {
    FILE *f = fopen(g_p7path, "wb"); if (!f) return;
    fwrite("A7P1", 1, 4, f); fwrite(g_p7, 1, (P7_BIOS + P7_MAIN + P7_WRAM) / 2, f); fclose(f);
}
static u64 p7_run(u64 n) {   /* arm_run, one instruction at a time, noting each */
    u64 done = 0;
    u32 ip = g_a7.pc; int th = (g_c7.cpsr >> 5) & 1;
    /* (a slice starts where the last one stopped: not a block start; an exception's vector is the BIOS's) */
    while (done < n) {
        u8 *q = p7_at(ip); if (q) *q |= th ? 2 : 1;
        u64 r = arm_run(&g_a7, 1);
        if (!r) break;
        done += r;
        u32 np = g_a7.pc; int nt = (g_c7.cpsr >> 5) & 1;
        u32 seq = ip + (th ? 2 : 4);
        if (th && (np == ip + 4)) seq = ip + 4;   /* (BL's two halves: one step) */
        if (np != seq || nt != th) { u8 *t = p7_at(np); if (t) *t |= 4; }
        ip = np; th = nt;
        if (g_a7.stop) break;
    }
    static u64 last; extern u64 g_frames;
    if (g_frames - last >= 1800) { last = g_frames; p7_write(); }
    return done;
}

void arm7_run(u64 cycles) {
    {   /* opening the lid: the "screens unfolding" interrupt, which wakes the ARM7 from
         * the sleep the game enters when the lid is closed outside a lid puzzle */
        extern int g_fold; static int was;
        if (was && !g_fold) irq7_raise(22);
        was = g_fold;
    }
    if (g_halted) {
        if (g_ie7 & g_if7) g_halted = false;
        else return;
    }
    {
        if (g_ime7 && (g_ie7 & g_if7) && !(g_c7.cpsr & 0x80)) arm_irq(&g_a7);   /* the IRQ exception, taken at once */
        static u32 cpi7 = 0; if (!cpi7) { const char *e = getenv("PH_A7CPI"); cpi7 = e ? (u32)atoi(e) : 2; if (!cpi7) cpi7 = 2; }
        g_arm7_debt += cycles;
        u64 count = g_arm7_debt / cpi7;
        if (!count) return;
        g_arm7_debt -= count * cpi7;
        a7_time(0);
        if (!g_p7path) { const char *e = getenv("PH_A7PROF"); g_p7path = e ? e : ""; if (*g_p7path) { g_p7 = calloc(1, (P7_BIOS + P7_MAIN + P7_WRAM) / 2);
            FILE *f = fopen(g_p7path, "rb"); char m[4];   /* (runs add to the file) */
            if (f) { if (fread(m, 1, 4, f) == 4 && !memcmp(m, "A7P1", 4) && fread(g_p7, 1, (P7_BIOS + P7_MAIN + P7_WRAM) / 2, f)) {} fclose(f); } } }
        if (g_p7) p7_run(count); else
        a7_exec(count);
        a7_time(1);
        g_arm7_instrs += count;
        a7_log();
    }
}

u32 arm7_pc(void) { return g_a7.pc; }

void arm7_debug(void) {
    u32 pc = 0, cpsr = 0, lr = 0, sp = 0;
    pc = g_a7.pc; cpsr = arm_cpsr(&g_c7); lr = g_c7.r[14]; sp = g_c7.r[13];
    LOG(0, "ARM7: pc %08x cpsr %08x lr %08x sp %08x halted %d IME %u IE %08x IF %08x instrs %llu\n",
        pc, cpsr, lr, sp, g_halted, g_ime7, g_ie7, g_if7, (unsigned long long)g_arm7_instrs);
    LOG(0, "ARM7 IRQ handler [0380fffc] %08x, check flags [0380fff8] %08x\n", *(u32 *)&g_wram7[0xFFFC], *(u32 *)&g_wram7[0xFFF8]);
}

/* harness "dump7 PATH": the ARM7's registers (r0-r15, cpsr, spsr), its I/O state and its
 * two RAM areas, to compare runs (a state loaded in a new process against the run that saved it) */
void arm7_dump(const char *path) {
    FILE *f = fopen(path, "wb"); if (!f) return;
    { u32 r[16], cpsr; a7_regs(r, &cpsr); fwrite(r, 4, 16, f); fwrite(&cpsr, 4, 1, f); fwrite(&g_c7.spsr, 4, 1, f); }
    extern u64 g_now;
    u32 io[8] = { (u32)g_halted, g_ime7, g_ie7, g_if7, (u32)g_arm7_instrs, (u32)(g_arm7_instrs >> 32), (u32)g_now, (u32)(g_now >> 32) };
    fwrite(io, 4, 8, f);
    fwrite(g_wram7, 1, sizeof g_wram7, f);
    extern u8 g_swram[0x8000]; fwrite(g_swram, 1, 0x8000, f);
    fclose(f);
}

/* save states (state.c): the ARM7's registers and the interpreter's place (its memory is the
 * port's own arrays, which the state copies with everything else; so are g_c7 and g_a7,
 * but the context keeps the state file self-describing) */
typedef struct { Cpu c; u32 pc; } A7Ctx;
void *arm7_state_save(void *ctx) {
    A7Ctx *x = ctx ? ctx : malloc(sizeof *x);
    if (x) { x->c = g_c7; x->pc = g_a7.pc; }
    return x;
}
void arm7_state_load(void *ctx) {
    /* (this file's memory came back with the state: the blocks' tables and the profile are heap memory of the process that
     * saved it, so they are made again; and every block is checked again against the loaded memory) */
    g_a7on = -1; g_a7hash = NULL; g_a7ok = NULL; g_a7nk = NULL; g_a7npc = NULL; g_p7 = NULL; g_p7path = NULL; g_a7epoch++;
    if (!ctx) return;
    const A7Ctx *x = ctx;
    g_c7 = x->c; g_a7.pc = x->pc; g_c7.r[15] = x->pc;
}
size_t arm7_state_bytes(void *ctx, void **data) {
    if (!ctx) return 0;
    *data = ctx;
    return sizeof(A7Ctx);
}
