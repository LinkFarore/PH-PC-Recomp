/* Where a frame's time goes (runtime/src/prof.c): the F10 line, PH_HOSTPROF and
 * perf-log.txt next to the save. Parts are measured where they happen and never
 * overlap; "game" is what is left of the frame's busy time. */
#pragma once
enum {
    PF_2D,        /* the 2D engines */
    PF_3D,        /* the DS-size 3D picture (processor) */
    PF_HD,        /* the high-resolution 3D in software */
    PF_GL_DRAW,   /* the high-resolution 3D on the graphics card: handing it the scene */
    PF_GL_READ,   /* ... and getting the picture back */
    PF_HDPIC,     /* the high-resolution picture with the 2D layers put back around it */
    PF_COMPOSE,   /* the single-screen composition */
    PF_UPLOAD,    /* pictures handed to the window */
    PF_PRESENT,   /* drawing and showing the window */
    PF_N
};
double host_seconds(void);
void perf_add(int part, double seconds);
void perf_count(int polys, int draws);
double perf_pending(int part);                 /* this frame so far, seconds */
extern int g_perf_window;
void perf_frame(double busy_seconds);          /* once per shown frame */
double perf_ms(int part);                      /* running averages */
double perf_busy_ms(void);
int perf_line(char *out, int n);               /* "22.1 ms: game 5.1, 2D 1.2, ..." */
void perf_log(const char *dir, const char *where, float fps, const char *setup);   /* perf-log.txt, now and then */
