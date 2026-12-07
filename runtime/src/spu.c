/* DS sound unit (SPU): 16 channels (PCM8 / PCM16 / IMA-ADPCM, square-wave PSG on
 * 8-13, noise on 14-15), two capture units, and the mixer. Written from GBATEK's
 * description of the hardware.
 *
 * Timing: the mixer produces one stereo sample every 1024 bus cycles
 * (33.513982 MHz / 1024 = 32728.5 Hz). Channel timers count at half the bus
 * clock, i.e. 512 ticks per output sample; each overflow of a channel's 16-bit
 * timer (reloaded from SOUNDxTMR) steps the channel to its next sample. Output
 * is the current sample of each channel (no interpolation, as on hardware).
 *
 * Generation is lazy: spu_sync() catches up to the scheduler's clock before any
 * register access and once per scheduler slice. Finished samples go to a ring
 * buffer the frontend drains (SDL audio) or writes to a WAV file. */
#include "rt.h"

u8 *arm7_ptr(u32 addr);   /* direct pointer into ARM7-visible RAM, or NULL */

#define SPU_CYCLES 1024
#define RING 65536   /* stereo frames */

typedef struct {
    u32 cnt, sad, len;
    u16 tmr, pnt;
    u32 tcnt;          /* channel timer (counts up to 0x10000) */
    s32 pos;           /* sample index (PCM), nibble index (ADPCM), phase (PSG) */
    s32 cur;           /* current output sample, 16-bit range */
    s32 adpcm_pred, adpcm_idx, loop_pred, loop_idx;
    u16 lfsr;
    /* PCM data reaches a channel through an 8-word FIFO that the sound DMA refills 16
     * bytes at a time; it is primed with 32 bytes at key-on, so RAM is read ahead of
     * playback. Games depend on that: a capture buffer replayed by channel 1/3 gives
     * last lap's (ARM9-processed) data, not what the capture unit wrote a moment ago. */
    u8 fifo[32];
    u32 f_rd, f_lvl, f_off;   /* read index, bytes held, next fetch offset from SAD */
} Chan;

typedef struct {
    u8 cnt;
    u32 dad, len;      /* len in words */
    u32 tcnt, pos;     /* pos in bytes */
    /* captured samples collect in a 4-word FIFO and reach RAM 16 bytes at a time */
    u8 fifo[16];
    u32 f_lvl, f_off;  /* bytes held, RAM offset of the next flush */
} Cap;

static Chan g_ch[16];
static Cap g_cap[2];
static u16 g_soundcnt, g_soundbias = 0x200;
static u64 g_spu_last;
static s16 g_ring[RING][2];
static u32 g_ring_w, g_ring_r;
u64 g_spu_samples;

static const s16 adpcm_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const s8 adpcm_idx_tab[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static inline u8 rd8a(u32 a) { u8 *p = arm7_ptr(a); return p ? *p : 0; }
static inline u16 rd16a(u32 a) { u8 *p = arm7_ptr(a & ~1u); u16 v = 0; if (p) memcpy(&v, p, 2); return v; }
static inline u32 rd32a(u32 a) { u8 *p = arm7_ptr(a & ~3u); u32 v = 0; if (p) memcpy(&v, p, 4); return v; }

static int ch_format(const Chan *c) { return (c->cnt >> 29) & 3; }

static void fifo_fetch(Chan *c) {
    u32 total = (c->pnt + c->len) * 4, loop = c->pnt * 4;
    if (c->f_off >= total) {
        if (((c->cnt >> 27) & 3) == 1 && total > loop) c->f_off = loop;
        else return;   /* one-shot: nothing more to fetch */
    }
    u32 n = total - c->f_off < 16 ? total - c->f_off : 16;
    for (u32 k = 0; k < n && c->f_lvl < 32; k++, c->f_lvl++)
        c->fifo[(c->f_rd + c->f_lvl) & 31] = rd8a(c->sad + c->f_off++);
}
static u32 fifo_pop(Chan *c, int bytes) {
    u32 v = 0;
    for (int k = 0; k < bytes; k++) {
        if (c->f_lvl) { v |= (u32)c->fifo[c->f_rd] << (8 * k); c->f_rd = (c->f_rd + 1) & 31; c->f_lvl--; }
    }
    if (c->f_lvl <= 16) fifo_fetch(c);
    return v;
}

static void ch_start(int i) {
    Chan *c = &g_ch[i];
    c->tcnt = c->tmr;
    c->cur = 0;
    int fmt = ch_format(c);
    if (fmt == 2) {
        u32 h = rd32a(c->sad);
        c->adpcm_pred = (s16)(h & 0xFFFF);
        c->adpcm_idx = (h >> 16) & 0x7F;
        if (c->adpcm_idx > 88) c->adpcm_idx = 88;
        c->loop_pred = c->adpcm_pred; c->loop_idx = c->adpcm_idx;
        c->pos = 8 - 3;            /* nibble index; data starts after the 32-bit header */
    } else if (fmt == 3) {
        c->pos = 0;
        c->lfsr = 0x7FFF;
    } else {
        c->pos = -3;               /* PCM: a few samples of start-up delay */
        c->f_rd = c->f_lvl = c->f_off = 0;
        fifo_fetch(c); fifo_fetch(c);
    }
}

static void ch_stop(Chan *c) { c->cnt &= ~0x80000000u; c->cur = 0; }

static void adpcm_nibble(Chan *c, int nib) {
    s32 step = adpcm_step[c->adpcm_idx];
    s32 diff = step >> 3;
    if (nib & 1) diff += step >> 2;
    if (nib & 2) diff += step >> 1;
    if (nib & 4) diff += step;
    if (nib & 8) { c->adpcm_pred -= diff; if (c->adpcm_pred < -0x7FFF) c->adpcm_pred = -0x7FFF; }
    else { c->adpcm_pred += diff; if (c->adpcm_pred > 0x7FFF) c->adpcm_pred = 0x7FFF; }
    c->adpcm_idx += adpcm_idx_tab[nib & 7];
    if (c->adpcm_idx < 0) c->adpcm_idx = 0;
    if (c->adpcm_idx > 88) c->adpcm_idx = 88;
}

/* advance a channel by one sample */
static void ch_step(int i) {
    Chan *c = &g_ch[i];
    int fmt = ch_format(c);
    int repeat = (c->cnt >> 27) & 3;
    switch (fmt) {
    case 0: case 1: {
        int bps = fmt == 0 ? 1 : 2;
        s32 total = (s32)((c->pnt + c->len) * 4 / bps), loop = (s32)(c->pnt * 4 / bps);
        c->pos++;
        if (c->pos < 0) { c->cur = 0; return; }
        if (c->pos >= total) {
            if (repeat == 1 && total > loop) c->pos = loop;
            else { ch_stop(c); return; }
        }
        c->cur = fmt == 0 ? (s32)(s8)fifo_pop(c, 1) << 8 : (s32)(s16)fifo_pop(c, 2);
        return;
    }
    case 2: {
        s32 total = (s32)((c->pnt + c->len) * 8), loop = (s32)(c->pnt * 8);
        c->pos++;
        if (c->pos < 8) { c->cur = 0; return; }
        if (c->pos >= total) {
            if (repeat == 1 && total > loop && loop >= 8) { c->pos = loop; c->adpcm_pred = c->loop_pred; c->adpcm_idx = c->loop_idx; }
            else { ch_stop(c); return; }
        }
        if (c->pos == loop) { c->loop_pred = c->adpcm_pred; c->loop_idx = c->adpcm_idx; }
        u8 b = rd8a(c->sad + (u32)(c->pos >> 1));
        adpcm_nibble(c, (c->pos & 1) ? b >> 4 : b & 15);
        c->cur = c->adpcm_pred;
        return;
    }
    case 3:
        if (i >= 8 && i <= 13) {
            int duty = (c->cnt >> 24) & 7;
            c->pos = (c->pos + 1) & 7;
            c->cur = (7 - c->pos) <= duty ? 0x7FFF : -0x7FFF;
        } else if (i >= 14) {
            if (c->lfsr & 1) { c->lfsr = (c->lfsr >> 1) ^ 0x6000; c->cur = -0x7FFF; }
            else { c->lfsr >>= 1; c->cur = 0x7FFF; }
        } else c->cur = 0;
        return;
    }
}

static void ch_tick(int i, u32 ticks) {
    Chan *c = &g_ch[i];
    while (ticks && (c->cnt & 0x80000000u)) {
        u32 room = 0x10000 - c->tcnt;
        if (ticks < room) { c->tcnt += ticks; return; }
        ticks -= room;
        c->tcnt = c->tmr;
        ch_step(i);
    }
}

/* channel output after volume / divider, before panning (signed, ~16-bit) */
static inline s32 ch_level(const Chan *c) {
    static const int div_shift[4] = {0, 1, 2, 4};
    s32 vol = c->cnt & 0x7F; if (vol == 127) vol = 128;
    return ((c->cur * vol) >> 7) >> div_shift[(c->cnt >> 8) & 3];
}

static void cap_flush(Cap *p, u32 bytes) {
    for (u32 k = 0; k < p->f_lvl; k++) {
        u8 *dst = arm7_ptr(p->dad + p->f_off);
        if (dst) *dst = p->fifo[k];
        if (++p->f_off >= bytes) p->f_off = 0;
    }
    p->f_lvl = 0;
}
static void cap_write(int k, s32 val) {
    Cap *p = &g_cap[k];
    if (!(p->cnt & 0x80)) return;
    u32 bytes = (p->len ? p->len : 1) * 4;
    if (p->cnt & 8) { p->fifo[p->f_lvl++] = (u8)(s8)(val >> 8); p->pos += 1; }
    else { p->fifo[p->f_lvl++] = (u8)val; p->fifo[p->f_lvl++] = (u8)(val >> 8); p->pos += 2; }
    if (p->f_lvl >= 16) cap_flush(p, bytes);
    if (p->pos >= bytes) {
        cap_flush(p, bytes);
        p->pos = 0; p->f_off = 0;
        if (p->cnt & 4) p->cnt &= ~0x80;   /* one-shot */
    }
}

static void mix_one(void) {
    s32 lev[16];
    for (int i = 0; i < 16; i++) {
        if (g_ch[i].cnt & 0x80000000u) ch_tick(i, SPU_CYCLES / 2);
        lev[i] = (g_ch[i].cnt & 0x80000000u) ? ch_level(&g_ch[i]) : 0;
    }
    /* SNDCAPxCNT bit 0: channel 1 (3) is also fed into channel 0's (2's) adder, so it
     * plays through that channel's panning as well as its own; bit 1 captures that
     * adder instead of the mixer (only while the capture unit is on) */
    s32 adder[2];
    for (int k = 0; k < 2; k++) {
        adder[k] = lev[2 * k];
        if ((g_cap[k].cnt & 0x81) == 0x81 && (g_ch[1 + 2 * k].cnt & 0x80000000u)) adder[k] += lev[1 + 2 * k];
    }
    lev[0] = adder[0]; lev[2] = adder[1];
    s64 ml = 0, mr = 0;
    s32 ch1l = 0, ch1r = 0, ch3l = 0, ch3r = 0;
    for (int i = 0; i < 16; i++) {
        if (!lev[i]) continue;
        s32 pan = (g_ch[i].cnt >> 16) & 0x7F; if (pan == 127) pan = 128;
        s32 l = (lev[i] * (128 - pan)) >> 7, r = (lev[i] * pan) >> 7;
        if (i == 1) { ch1l = l; ch1r = r; if (g_soundcnt & 0x1000) continue; }
        if (i == 3) { ch3l = l; ch3r = r; if (g_soundcnt & 0x2000) continue; }
        ml += l; mr += r;
    }
    /* capture units run at the rate of channel 1 / channel 3's timer */
    for (int k = 0; k < 2; k++) {
        Cap *p = &g_cap[k];
        if (!(p->cnt & 0x80)) continue;
        u16 reload = g_ch[1 + 2 * k].tmr;
        u32 ticks = SPU_CYCLES / 2;
        while (ticks) {
            u32 room = 0x10000 - p->tcnt;
            if (ticks < room) { p->tcnt += ticks; break; }
            ticks -= room;
            p->tcnt = reload;
            s64 src = (p->cnt & 2) ? adder[k] : (k == 0 ? ml : mr);
            if (src > 0x7FFF) src = 0x7FFF;
            if (src < -0x8000) src = -0x8000;
            cap_write(k, (s32)src);
            if (!(p->cnt & 0x80)) break;
        }
    }
    s64 outl, outr;
    switch ((g_soundcnt >> 8) & 3) { case 0: outl = ml; break; case 1: outl = ch1l; break; case 2: outl = ch3l; break; default: outl = ch1l + ch3l; }
    switch ((g_soundcnt >> 10) & 3) { case 0: outr = mr; break; case 1: outr = ch1r; break; case 2: outr = ch3r; break; default: outr = ch1r + ch3r; }
    s32 mv = g_soundcnt & 0x7F; if (mv == 127) mv = 128;
    if (!(g_soundcnt & 0x8000)) mv = 0;
    outl = (outl * mv) >> 7; outr = (outr * mv) >> 7;
    if (outl > 0x7FFF) outl = 0x7FFF;
    if (outl < -0x8000) outl = -0x8000;
    if (outr > 0x7FFF) outr = 0x7FFF;
    if (outr < -0x8000) outr = -0x8000;
    g_ring[g_ring_w % RING][0] = (s16)outl;
    g_ring[g_ring_w % RING][1] = (s16)outr;
    g_ring_w++;
    if (g_ring_w - g_ring_r > RING) g_ring_r = g_ring_w - RING;   /* nobody is draining: drop oldest */
    g_spu_samples++;
    if (g_spu_samples % 32768 == 0) {   /* PH_SPULOG: capture / reverb setup once a second */
        static int on = -1; if (on < 0) on = getenv("PH_SPULOG") != NULL;
        if (on) {
            fprintf(stderr, "[spu] cnt %04x cap %02x/%02x dad %07x/%07x len %x/%x |", g_soundcnt, g_cap[0].cnt, g_cap[1].cnt,
                    g_cap[0].dad, g_cap[1].dad, g_cap[0].len, g_cap[1].len);
            for (int i = 0; i < 4; i++) fprintf(stderr, " c%d %08x %07x t%04x p%x l%x", i, g_ch[i].cnt, g_ch[i].sad, g_ch[i].tmr, g_ch[i].pnt, g_ch[i].len);
            fprintf(stderr, " out %d %d\n", (int)outl, (int)outr);
        }
    }
}

void spu_sync(void) {
    while (g_now - g_spu_last >= SPU_CYCLES) {
        g_spu_last += SPU_CYCLES;
        mix_one();
    }
}

int spu_take(s16 *out, int max_frames) {
    int n = 0;
    while (n < max_frames && g_ring_r != g_ring_w) {
        out[2 * n] = g_ring[g_ring_r % RING][0];
        out[2 * n + 1] = g_ring[g_ring_r % RING][1];
        g_ring_r++; n++;
    }
    return n;
}
int spu_available(void) { return (int)(g_ring_w - g_ring_r); }

void spu_reset(void) {
    memset(g_ch, 0, sizeof g_ch);
    memset(g_cap, 0, sizeof g_cap);
    g_soundcnt = 0; g_soundbias = 0x200;
    g_spu_last = g_now;
}

/* register file at 0x04000400..0x0400051F (offsets relative to 0x400) */
static u8 g_regs[0x120];

u32 spu_read(u32 o, int n) {
    spu_sync();
    u32 v = 0;
    for (int b = 0; b < n; b++) {
        u32 a = o + b, x = 0;
        if (a < 0x100) {
            const Chan *c = &g_ch[a >> 4];
            u32 r = a & 15;
            if (r < 4) x = (c->cnt >> (r * 8)) & 0xFF;
            else x = 0;   /* SAD/TMR/PNT/LEN are write-only */
        } else if (a == 0x100) x = g_soundcnt & 0xFF;
        else if (a == 0x101) x = g_soundcnt >> 8;
        else if (a == 0x104) x = g_soundbias & 0xFF;
        else if (a == 0x105) x = (g_soundbias >> 8) & 3;
        else if (a == 0x108 || a == 0x109) x = g_cap[a - 0x108].cnt;
        else x = g_regs[a];
        v |= x << (8 * b);
    }
    return v;
}

static void wr_byte(u32 a, u8 x) {
    g_regs[a] = x;
    if (a < 0x100) {
        int i = a >> 4;
        Chan *c = &g_ch[i];
        u32 r = a & 15;
        if (r < 4) {
            u32 old = c->cnt;
            c->cnt = (c->cnt & ~(0xFFu << (r * 8))) | ((u32)x << (r * 8));
            c->cnt &= 0xFF7F837Fu;
            if (r == 3) {
                if (!(old & 0x80000000u) && (c->cnt & 0x80000000u)) ch_start(i);
                else if (!(c->cnt & 0x80000000u)) c->cur = 0;
            }
        } else if (r < 8) { c->sad = (c->sad & ~(0xFFu << ((r - 4) * 8))) | ((u32)x << ((r - 4) * 8)); c->sad &= 0x07FFFFFC; }
        else if (r < 10) c->tmr = (u16)((c->tmr & ~(0xFF << ((r - 8) * 8))) | (x << ((r - 8) * 8)));
        else if (r < 12) c->pnt = (u16)((c->pnt & ~(0xFF << ((r - 10) * 8))) | (x << ((r - 10) * 8)));
        else { c->len = (c->len & ~(0xFFu << ((r - 12) * 8))) | ((u32)x << ((r - 12) * 8)); c->len &= 0x3FFFFF; }
        return;
    }
    switch (a) {
    case 0x100: g_soundcnt = (g_soundcnt & 0xFF00) | x; break;
    case 0x101: g_soundcnt = (u16)((g_soundcnt & 0xFF) | (x << 8)); break;
    case 0x104: g_soundbias = (g_soundbias & 0x300) | x; break;
    case 0x105: g_soundbias = (u16)((g_soundbias & 0xFF) | ((x & 3) << 8)); break;
    case 0x108: case 0x109: {
        Cap *p = &g_cap[a - 0x108];
        u8 old = p->cnt;
        p->cnt = x & 0x8F;
        if (!(old & 0x80) && (x & 0x80)) { p->pos = 0; p->f_lvl = p->f_off = 0; p->tcnt = g_ch[1 + 2 * (a - 0x108)].tmr; }
        break;
    }
    default:
        if (a >= 0x110 && a < 0x120) {
            Cap *p = &g_cap[(a - 0x110) >> 3];
            u32 r = (a - 0x110) & 7;
            if (r < 4) { p->dad = (p->dad & ~(0xFFu << (r * 8))) | ((u32)x << (r * 8)); p->dad &= 0x07FFFFFC; }
            else if (r < 6) p->len = (p->len & ~(0xFFu << ((r - 4) * 8))) | ((u32)x << ((r - 4) * 8));
        }
    }
}

void spu_write(u32 o, u32 v, int n) {
    spu_sync();
    for (int b = 0; b < n; b++) wr_byte(o + b, (u8)(v >> (8 * b)));
}

/* --- optional WAV capture of the mixer output (--wav path) --- */
static FILE *g_wav;

/* kept as they are in this run when a save state is loaded (state.c): host pointers */
void state_keep(void *p, size_t n);
__attribute__((constructor)) static void keep_wav(void) { state_keep(&g_wav, sizeof g_wav); }
static u32 g_wav_frames;
static void wav_header(FILE *f, u32 frames) {
    u32 rate = 32728, bytes = frames * 4;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); u32 x = 36 + bytes; fwrite(&x, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    x = 16; fwrite(&x, 4, 1, f); u16 s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
    fwrite(&rate, 4, 1, f); x = rate * 4; fwrite(&x, 4, 1, f); s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
}
static void wav_close(void) { if (g_wav) { wav_header(g_wav, g_wav_frames); fclose(g_wav); g_wav = NULL; } }
void spu_wav_open(const char *path) {
    g_wav = fopen(path, "wb");
    if (!g_wav) { LOG(0, "cannot write %s\n", path); return; }
    wav_header(g_wav, 0);
    atexit(wav_close);
}
/* drain into the WAV file when no audio device is consuming the ring */
void spu_wav_pump(void) {
    if (!g_wav) return;
    s16 buf[2048 * 2];
    int n;
    while ((n = spu_take(buf, 2048)) > 0) { fwrite(buf, 4, (size_t)n, g_wav); g_wav_frames += (u32)n; }
}
int spu_wav_active(void) { return g_wav != NULL; }
