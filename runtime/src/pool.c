/* A small pool of worker threads for work split into bands of rows (the 2D engines,
 * the 3D rasteriser, the compositor's large blits, the high-resolution picture).
 * pool_run calls fn for bands 0..n-1 and returns when all are done.
 *
 * Bands are taken, not handed out: the calling thread and every worker that is
 * awake take the next band from one counter until none are left. So a worker that
 * wakes late (Windows can take a while to wake a sleeping thread, and a frame runs
 * a dozen of these jobs) just finds less to do, instead of the frame waiting for
 * it. Workers spin briefly between jobs (jobs come in bursts within a frame), then
 * sleep. The counter carries the job's number in its top half, so a worker that
 * read the job late can never take a band of the next one. */
#include <pthread.h>
#include "rt.h"

#define MAX_WORKERS 16
static int g_nw = -1;
static pthread_t g_th[MAX_WORKERS];
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_go = PTHREAD_COND_INITIALIZER;
static u64 g_ctr;                  /* job << 32 | next band */
static int g_bands, g_done;        /* this job's bands, and how many are finished */
static void (*g_fn)(void *, int, int); static void *g_ctx;
static int g_sleeping;

static inline void relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}
/* take and run bands of job `job` until none are left */
static void take_bands(u32 job) {
    for (;;) {
        u64 v = __atomic_load_n(&g_ctr, __ATOMIC_ACQUIRE);
        if ((u32)(v >> 32) != job) return;
        int b = (int)(u32)v, n = __atomic_load_n(&g_bands, __ATOMIC_ACQUIRE);
        if (b >= n) return;
        if (!__atomic_compare_exchange_n(&g_ctr, &v, v + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        g_fn(g_ctx, b, n);   /* (stable while one of its bands is out) */
        __atomic_add_fetch(&g_done, 1, __ATOMIC_ACQ_REL);
    }
}
static void *worker(void *arg) {
    (void)arg;
    u32 seen = 0;
    for (;;) {
        u32 job;
        for (int spin = 0; ; spin++) {
            job = (u32)(__atomic_load_n(&g_ctr, __ATOMIC_ACQUIRE) >> 32);
            if (job != seen) break;
            if (spin < 4000) { relax(); continue; }
            pthread_mutex_lock(&g_mx);
            g_sleeping++;
            while ((u32)(__atomic_load_n(&g_ctr, __ATOMIC_ACQUIRE) >> 32) == seen) pthread_cond_wait(&g_go, &g_mx);
            g_sleeping--;
            pthread_mutex_unlock(&g_mx);
            spin = 0;
        }
        seen = job;
        take_bands(job);
    }
    return NULL;
}
int host_cpu_count(void);
int pool_size(void) {
    if (g_nw < 0) {
        const char *e = getenv("PH_RTHREADS");
        int n = e ? atoi(e) : host_cpu_count();
        g_nw = n < 1 ? 1 : n > MAX_WORKERS ? MAX_WORKERS : n;
        for (int k = 1; k < g_nw; k++) if (pthread_create(&g_th[k], NULL, worker, NULL) != 0) { g_nw = k; break; }
    }
    return g_nw;
}
void pool_run_n(void (*fn)(void *, int, int), void *ctx, int bands) {
    int n = pool_size();
    if (n == 1 || bands <= 1) { for (int b = 0; b < (bands < 1 ? 1 : bands); b++) fn(ctx, b, bands < 1 ? 1 : bands); return; }
    static u32 job;
    g_fn = fn; g_ctx = ctx;
    __atomic_store_n(&g_bands, bands, __ATOMIC_RELEASE);
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    job++;
    __atomic_store_n(&g_ctr, (u64)job << 32, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_mx);
    if (g_sleeping) pthread_cond_broadcast(&g_go);
    pthread_mutex_unlock(&g_mx);
    take_bands(job);
    while (__atomic_load_n(&g_done, __ATOMIC_ACQUIRE) < bands) relax();
}
/* twice as many bands as threads: a late or slow thread holds up less */
void pool_run(void (*fn)(void *, int, int), void *ctx) { pool_run_n(fn, ctx, pool_size() * 2); }
