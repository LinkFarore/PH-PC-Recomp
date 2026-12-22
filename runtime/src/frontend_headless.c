/* Headless frontend: renders the 2D engines at VBlank and can dump frames as
 * PNG (top screen above bottom screen) for inspection. */
#include <time.h>
#include "rt.h"
#include "perf.h"

#ifdef _WIN32
__declspec(dllimport) int __stdcall QueryPerformanceCounter(long long *);
__declspec(dllimport) int __stdcall QueryPerformanceFrequency(long long *);
double host_seconds(void) { long long c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (double)c / (double)f; }
#else
double host_seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
#endif

static u32 crc_tab[256];
static u32 crc32_buf(u32 crc, const u8 *p, size_t n) {
    if (!crc_tab[1]) for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1)); crc_tab[i] = c; }
    crc = ~crc;
    while (n--) crc = crc_tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
/* zlib stream made of uncompressed ("stored") deflate blocks */
static u8 *zstore(const u8 *raw, size_t n, size_t *outlen) {
    size_t blocks = n / 65535 + 1;
    u8 *o = malloc(n + blocks * 5 + 6), *q = o;
    *q++ = 0x78; *q++ = 0x01;
    size_t off = 0;
    do {
        size_t len = n - off > 65535 ? 65535 : n - off;
        *q++ = off + len == n ? 1 : 0;
        *q++ = len & 0xFF; *q++ = len >> 8; *q++ = ~len & 0xFF; *q++ = (~len >> 8) & 0xFF;
        memcpy(q, raw + off, len); q += len; off += len;
    } while (off < n);
    u32 a = 1, b = 0;
    for (size_t i = 0; i < n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    u32 ad = (b << 16) | a;
    *q++ = ad >> 24; *q++ = ad >> 16; *q++ = ad >> 8; *q++ = ad;
    *outlen = (size_t)(q - o);
    return o;
}

extern u32 g_screen[2][256 * 192];
void gpu2d_render_frame(void);
int gpu_a_on_top(void);

static const char *g_dump_dir;
static u64 g_dump_every = 30;
void frontend_init(const char *dump_dir) { g_dump_dir = dump_dir; }
void frontend_set_dump_every(u64 n) { g_dump_every = n ? n : 1; }

static void be32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *type, const u8 *data, u32 len) {
    u8 hdr[8]; be32(hdr, len); memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, f);
    if (len) fwrite(data, 1, len, f);
    u8 *tmp = malloc(len + 4);
    memcpy(tmp, type, 4);
    if (len) memcpy(tmp + 4, data, len);
    u32 crc = crc32_buf(0, tmp, len + 4);
    free(tmp);
    u8 c[4]; be32(c, crc); fwrite(c, 1, 4, f);
}

static int write_png_ex(const char *path, const u32 *argb, int w, int h, int alpha) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    static const u8 sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    fwrite(sig, 1, 8, f);
    u8 ihdr[13]; be32(ihdr, w); be32(ihdr + 4, h); ihdr[8] = 8; ihdr[9] = alpha ? 6 : 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    int bpp = alpha ? 4 : 3;
    size_t rawlen = (size_t)h * (w * bpp + 1);
    u8 *raw = malloc(rawlen);
    for (int y = 0; y < h; y++) {
        u8 *r = raw + (size_t)y * (w * bpp + 1);
        r[0] = 0;
        for (int x = 0; x < w; x++) { u32 p = argb[y * w + x]; u8 *q = r + 1 + x * bpp; q[0] = p >> 16; q[1] = p >> 8; q[2] = p; if (alpha) q[3] = p >> 24; }
    }
    size_t zlen;
    u8 *z = zstore(raw, rawlen, &zlen);
    chunk(f, "IDAT", z, (u32)zlen);
    chunk(f, "IEND", NULL, 0);
    free(raw); free(z);
    fclose(f);
    return 0;
}
int write_png(const char *path, const u32 *argb, int w, int h) { return write_png_ex(path, argb, w, h, 0); }
int write_png_alpha(const char *path, const u32 *argb, int w, int h) { return write_png_ex(path, argb, w, h, 1); }

void frontend_compose(u32 *out /* 256 x 392 */) {
    int top = gpu_a_on_top() ? 0 : 1;
    memcpy(out, g_screen[top], sizeof g_screen[0]);
    for (int i = 0; i < 256 * 8; i++) out[256 * 192 + i] = 0xFF202020;
    memcpy(out + 256 * 200, g_screen[1 - top], sizeof g_screen[0]);
}

void gpu3d_vblank(void);
void gpu_render_frame(void) {
    { const char *f = getenv("PH_DUMPAT"); const char *f2 = getenv("PH_DUMPAT2");
      if ((f && g_frames == strtoull(f, 0, 10)) || (f2 && g_frames == strtoull(f2, 0, 10))) {
        char mp[64]; snprintf(mp, sizeof mp, "build/main_%llu.bin", (unsigned long long)g_frames);
        FILE *mo = fopen(mp, "wb"); fwrite(g_main, 1, MAIN_SIZE, mo); fclose(mo);
        FILE *o = fopen("build/oam.bin", "wb"); fwrite(g_oam, 1, sizeof g_oam, o); fclose(o);
        o = fopen("build/io9.bin", "wb"); fwrite(g_io9, 1, sizeof g_io9, o); fclose(o);
        o = fopen("build/pal.bin", "wb"); fwrite(g_pal, 1, sizeof g_pal, o); fclose(o);
        o = fopen("build/vram.bin", "wb"); fwrite(g_vram, 1, sizeof g_vram, o); fclose(o); } }
    if (g_log >= 1 && getenv("PH_DISPLOG") && g_frames >= 718 && g_frames <= 723) {
        u32 d0, d1, cap; memcpy(&d0, &g_io9[0], 4); memcpy(&d1, &g_io9[0x400], 4); memcpy(&cap, &g_io9[0x64], 4);
        LOG(1, "f%llu POWCNT %04x DISPCNT A %08x B %08x CAP %08x VRAMCNT A-D %02x %02x %02x %02x BG3CNT-B %04x BG2CNT-A %04x\n",
            (unsigned long long)g_frames, *(u16 *)&g_io9[0x304], d0, d1, cap, g_io9[0x240], g_io9[0x241], g_io9[0x242], g_io9[0x243],
            *(u16 *)&g_io9[0x40E], *(u16 *)&g_io9[0x0C]);
    }
    { /* PH_HOSTPROF=1: host time spent in the 2D and 3D renderers vs everything else */
      static int on = -1; static double t2d, t3d, tsc, tlast, ttot; static u64 n;
      if (on < 0) on = getenv("PH_HOSTPROF") != NULL;
      double ta = host_seconds(), tb = 0, tc;
      { extern int g_single; void single_pre(void); if (g_single) single_pre(); }
      { void assist_icons_refresh(void); assist_icons_refresh(); }   /* (the item icons' sprites, as the table is now) */
      gpu2d_render_frame();
      tb = host_seconds();
      gpu3d_vblank();
      double tm = host_seconds();
      { extern int g_single; void single_compose(void); if (g_single) single_compose(); }
      {   /* where the frame's time goes (perf.h): the parts measured inside come off */
          double te = host_seconds();
          perf_add(PF_2D, tb - ta);
          perf_add(PF_3D, (tm - tb) - perf_pending(PF_GL_DRAW) - perf_pending(PF_GL_READ) - perf_pending(PF_HD));
          perf_add(PF_COMPOSE, (te - tm) - perf_pending(PF_HDPIC));
          if (!g_perf_window) { static double last; perf_frame(last > 0 ? te - last : 0); last = te; }
      }
      if (on) {
          tc = host_seconds();
          t2d += tb - ta; t3d += tm - tb; tsc += tc - tm; if (tlast > 0) ttot += tc - tlast; tlast = tc;
          if (++n % 300 == 0) { char pl[400]; perf_line(pl, sizeof pl);
              fprintf(stderr, "[host] f%llu per frame: 2D %.2f ms, 3D %.2f ms, single %.2f ms, total %.2f ms | %s\n", (unsigned long long)g_frames, t2d / 3e-1, t3d / 3e-1, tsc / 3e-1, ttot / 3e-1, pl); t2d = t3d = tsc = ttot = 0; }
      }
    }
    if (g_dump_dir && g_frames % g_dump_every == 0) {
        extern u32 g_screen_wide[2][192 * WIDE_WMAX]; extern int g_screen_wide_w, g_screen_wide_ext;
        static u32 img[512 * 392];
        char path[512];
        snprintf(path, sizeof path, "%s/frame_%05llu.png", g_dump_dir, (unsigned long long)g_frames);
        if (g_screen_wide_ext > 0) {   /* widescreen: both engines at full width */
            int W = g_screen_wide_w, atop = gpu_a_on_top();
            for (int i = 0; i < W * 392; i++) img[i] = 0xFF202020;
            for (int y = 0; y < 192; y++) {
                memcpy(img + y * W, &g_screen_wide[atop ? 0 : 1][y * W], W * 4);
                memcpy(img + (200 + y) * W, &g_screen_wide[atop ? 1 : 0][y * W], W * 4);
            }
            write_png(path, img, W, 392);
        } else {
            frontend_compose(img);
            write_png(path, img, 256, 392);
        }
    }
}
