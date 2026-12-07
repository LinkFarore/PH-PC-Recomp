/* Profiling build only (-DRECOMP_TRACE): histogram of executed guest PCs,
 * reset every frame window, dumped on exit. */
#ifdef RECOMP_PROF
#include "rt.h"
#define PBASE 0x01FF8000u
#define PSIZE ((0x02400000u - PBASE) >> 1)
static u32 *g_hist;
static u32 g_last[64];
static int g_lastpos;
void rt_trace(Cpu *c, u32 pc) {
    (void)c;
    u32 i = (pc - PBASE) >> 1;
    if (i < PSIZE) { if (!g_hist) g_hist = calloc(PSIZE, 4); g_hist[i]++; }
    g_last[g_lastpos++ & 63] = pc;
}
void prof_reset(void) { if (g_hist) memset(g_hist, 0, PSIZE * 4); }
/* PH_PROFWIN="f0,f1,...": histogram each window [f_i, f_i+1) to build/prof_<f>.bin */
void prof_frame(unsigned long long frame) {
    static long w[32]; static int nw = -1;
    if (nw < 0) { nw = 0; const char *e = getenv("PH_PROFWIN"); char b[512];
        if (e) { snprintf(b, sizeof b, "%s", e); for (char *t = strtok(b, ","); t && nw < 32; t = strtok(NULL, ",")) w[nw++] = atol(t); } }
    for (int i = 0; i < nw; i++) {
        if ((long)frame == w[i] && i > 0 && g_hist) {
            char p[64]; snprintf(p, sizeof p, "build/prof_%ld.bin", w[i - 1]);
            FILE *f = fopen(p, "wb"); fwrite(g_hist, 4, PSIZE, f); fclose(f);
        }
        if ((long)frame == w[i]) { if (!g_hist) g_hist = calloc(PSIZE, 4); memset(g_hist, 0, PSIZE * 4); }
    }
}
void prof_dump(void) {
    if (!g_hist) return;
    fprintf(stderr, "--- hottest guest PCs ---\n");
    for (int k = 0; k < 40; k++) {
        u32 best = 0, bi = 0;
        for (u32 i = 0; i < PSIZE; i++) if (g_hist[i] > best) { best = g_hist[i]; bi = i; }
        if (!best) break;
        fprintf(stderr, "  %08x %u\n", PBASE + bi * 2, best);
        g_hist[bi] = 0;
    }
}
#else
void prof_frame(unsigned long long frame) { (void)frame; }
void prof_reset(void) {}
void prof_dump(void) {}
#endif


/* ------------------------------------------------------------ frame time
 * See perf.h. Each part adds its own time as it runs; perf_frame folds the frame
 * into running averages. perf-log.txt (next to the save) gets a line every ten
 * seconds of play, so a slow spot on someone's machine can be read afterwards:
 * the computer, the settings, and where the time went there. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "perf.h"
static double g_pf_cur[PF_N], g_pf_avg[PF_N], g_pf_busy, g_pf_worst;
static long g_pf_polys, g_pf_draws; static double g_pf_apolys, g_pf_adraws;
static const char *const k_pf_name[PF_N] = {"2D", "3D", "HD 3D", "card draw", "card read", "HD picture", "screen", "upload", "show"};
void perf_add(int part, double seconds) { if (part >= 0 && part < PF_N && seconds > 0) g_pf_cur[part] += seconds; }
void perf_count(int polys, int draws) { g_pf_polys += polys; g_pf_draws += draws; }
void perf_frame(double busy) {
    for (int i = 0; i < PF_N; i++) { g_pf_avg[i] += (g_pf_cur[i] * 1e3 - g_pf_avg[i]) * 0.05; g_pf_cur[i] = 0; }
    g_pf_apolys += (g_pf_polys - g_pf_apolys) * 0.05; g_pf_adraws += (g_pf_draws - g_pf_adraws) * 0.05;
    g_pf_polys = g_pf_draws = 0;
    if (busy > 0) { g_pf_busy += (busy * 1e3 - g_pf_busy) * 0.05; if (busy * 1e3 > g_pf_worst) g_pf_worst = busy * 1e3; }
}
double perf_pending(int part) { return part >= 0 && part < PF_N ? g_pf_cur[part] : 0; }
int g_perf_window;   /* the window's frame loop folds the frames (else the headless one) */
double perf_ms(int part) { return part >= 0 && part < PF_N ? g_pf_avg[part] : 0; }
double perf_busy_ms(void) { return g_pf_busy; }
int perf_line(char *out, int n) {
    double sum = 0; for (int i = 0; i < PF_N; i++) sum += g_pf_avg[i];
    double game = g_pf_busy - sum; if (game < 0) game = 0;
    int k = snprintf(out, (size_t)n, "%.1f ms: game %.1f", g_pf_busy > 0 ? g_pf_busy : sum, game);
    for (int i = 0; i < PF_N && k < n - 24; i++)
        if (g_pf_avg[i] >= 0.05) k += snprintf(out + k, (size_t)(n - k), ", %s %.1f", k_pf_name[i], g_pf_avg[i]);
    return k;
}
static void cpu_name(char *out, size_t n) {
    snprintf(out, n, "unknown processor");
#if defined(__x86_64__) || defined(__i386__)
    unsigned int r[12] = {0}, a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000u), "c"(0));
    if (a >= 0x80000004u) {
        for (unsigned int i = 0; i < 3; i++) {
            __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000002u + i), "c"(0));
            r[i * 4] = a; r[i * 4 + 1] = b; r[i * 4 + 2] = c; r[i * 4 + 3] = d;
        }
        char t[49]; memcpy(t, r, 48); t[48] = 0;
        const char *p = t; while (*p == ' ') p++;
        snprintf(out, n, "%s", p);
    }
#endif
}
void perf_log(const char *dir, const char *where, float fps, const char *setup) {
    static int off = -1, lines; static double last; static char path[600];
    if (off < 0) off = getenv("PH_NOPERFLOG") != NULL;
    if (off || !dir) return;
    double now = host_seconds();
    if (last == 0) { last = now - 6; return; }      /* the first line 4 s in */
    if (now - last < 10) return;
    last = now;
    FILE *f;
    if (!path[0]) {
        snprintf(path, sizeof path, "%sperf-log.txt", dir);
        long size = 0;
        if ((f = fopen(path, "rb")) != NULL) { fseek(f, 0, SEEK_END); size = ftell(f); fclose(f); }
        f = fopen(path, size > 200 * 1024 ? "w" : "a");   /* (start over when it has grown) */
        if (!f) { off = 1; return; }
        char cpu[64]; cpu_name(cpu, sizeof cpu);
        int host_cpu_count(void);
        time_t t = time(NULL); struct tm *tm = localtime(&t); char when[32] = "";
        if (tm) strftime(when, sizeof when, "%Y-%m-%d %H:%M", tm);
        fprintf(f, "\n== %s  %s, %d threads; %s\n", when, cpu, host_cpu_count(), setup ? setup : "");
        fclose(f);
    }
    if (lines > 2000) return;   /* (five and a half hours) */
    if (!(f = fopen(path, "a"))) return;
    char line[400]; perf_line(line, sizeof line);
    fprintf(f, "%-34s %5.1f fps  %s; worst %.0f ms; %.0f polygons, %.0f draws\n", where ? where : "", fps, line, g_pf_worst, g_pf_apolys, g_pf_adraws);
    fclose(f);
    g_pf_worst = 0; lines++;
}
