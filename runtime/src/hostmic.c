/* The real microphone (Settings > Sound > Microphone).
 *
 * Phantom Hourglass listens to the DS's microphone: blow out candles, blow dust off a
 * chart, shout to a deaf old man. The port gives each of those a button (hold Blow,
 * mash Action), which stays; with the microphone switched on the game also hears the
 * player's own microphone, sampled as the DS's is (8 kHz, as 12-bit readings of the
 * touch-screen controller's AUX channel, arm7.c). The game's own detector then
 * decides what is a breath and what isn't, exactly as on the DS.
 *
 * The DS amplifies its microphone a great deal: a breath across it drives the
 * samples into the rails, and that is what the game looks for (peak 126 of 127 and
 * many samples there, see the note in arm7.c). A PC microphone is much quieter, so
 * the samples are multiplied ("Microphone sensitivity") and clipped the same way.
 *
 * Linked outside the save states (runtime/link_order.mk): it holds a device handle. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

#define RING 16384   /* samples (2 s) */
static short g_ring[RING];
static volatile unsigned g_w;   /* written by the audio thread */
static unsigned g_r;
static int g_on, g_gain = 6;
static volatile int g_peak;     /* recent peak after the gain, 0..2047 (the settings menu's meter) */
static short g_last;

static void push(const short *s, int n) {
    unsigned w = g_w;
    int pk = g_peak - (g_peak >> 3) - 1; if (pk < 0) pk = 0;
    for (int i = 0; i < n; i++) {
        g_ring[w++ & (RING - 1)] = s[i];
        int v = (s[i] * g_gain) >> 4; if (v < 0) v = -v; if (v > 2047) v = 2047;
        if (v > pk) pk = v;
    }
    g_w = w; g_peak = pk;
}

/* ---- a recording played as the microphone (the harness; PH_MICWAV=file.wav: 16-bit
 * PCM, mono, 8 kHz; it loops) ---- */
static short *g_wav; static unsigned g_wavn, g_wavpos; static int g_wav_tried;
static void wav_load(void) {
    g_wav_tried = 1;
    const char *p = getenv("PH_MICWAV");
    if (!p) return;
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "[mic] can't open %s\n", p); return; }
    unsigned char h[12]; if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) { fclose(f); return; }
    for (;;) {
        unsigned char c[8]; if (fread(c, 1, 8, f) != 8) break;
        unsigned n = c[4] | c[5] << 8 | c[6] << 16 | (unsigned)c[7] << 24;
        if (!memcmp(c, "data", 4)) {
            g_wav = malloc(n + 2); g_wavn = g_wav ? (unsigned)fread(g_wav, 1, n, f) / 2 : 0;
            break;
        }
        fseek(f, (long)(n + (n & 1)), SEEK_CUR);
    }
    fclose(f);
    if (g_wavn) { g_on = 1; fprintf(stderr, "[mic] playing %s as the microphone (%u samples)\n", p, g_wavn); }
}

#if defined(PH_SDL)
#include <SDL2/SDL.h>
static SDL_AudioDeviceID g_dev;
static char g_name[96];
static char g_want[96];   /* the chosen microphone by name ("" = the system's default) */
static void capture(void *user, Uint8 *stream, int len) { (void)user; push((const short *)stream, len / 2); }
static void dev_close(void) { if (g_dev) { SDL_CloseAudioDevice(g_dev); g_dev = 0; } }
static int dev_open(void) {
    if (g_dev) return 1;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return 0;
    SDL_AudioSpec want, have; SDL_zero(want);
    want.freq = 8000; want.format = AUDIO_S16SYS; want.channels = 1; want.samples = 256; want.callback = capture;
    /* the chosen microphone if it is plugged in, else the system's default (SDL converts to 8 kHz mono) */
    const char *pick = NULL;
    if (g_want[0]) for (int i = 0, n = SDL_GetNumAudioDevices(1); i < n; i++) {
        const char *d = SDL_GetAudioDeviceName(i, 1);
        if (d && !strcmp(d, g_want)) { pick = d; break; }
    }
    g_dev = SDL_OpenAudioDevice(pick, 1, &want, &have, 0);
    if (!g_dev) { fprintf(stderr, "[mic] no microphone: %s\n", SDL_GetError()); return 0; }
    const char *n = pick ? pick : SDL_GetNumAudioDevices(1) > 0 ? SDL_GetAudioDeviceName(0, 1) : NULL;
    snprintf(g_name, sizeof g_name, "%s", n ? n : "microphone");
    SDL_PauseAudioDevice(g_dev, 0);
    fprintf(stderr, "[mic] listening to %s\n", g_name);
    return 1;
}
/* the microphones plugged in now (Settings > Sound > Microphone device) */
int hostmic_device_count(void) {
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return 0;
    int n = SDL_GetNumAudioDevices(1);
    return n < 0 ? 0 : n;
}
const char *hostmic_device_name(int i) { const char *d = SDL_GetAudioDeviceName(i, 1); return d ? d : ""; }
/* choose a microphone by name ("" = the system's default); an open one is reopened */
void hostmic_choose(const char *name) {
    snprintf(g_want, sizeof g_want, "%s", name ? name : "");
    if (g_dev) { dev_close(); dev_open(); }
}
const char *hostmic_chosen(void) { return g_want; }
const char *hostmic_open_name(void) { return g_dev ? g_name : ""; }
#else
static void dev_close(void) {}
static int dev_open(void) { return 0; }
int hostmic_device_count(void) { return 0; }
const char *hostmic_device_name(int i) { (void)i; return ""; }
void hostmic_choose(const char *name) { (void)name; }
const char *hostmic_chosen(void) { return ""; }
const char *hostmic_open_name(void) { return ""; }
#endif

/* on: the setting; gain: 0 low, 1 normal, 2 high. Returns whether a microphone is open. */
int hostmic_set(int on, int gain) {
    static const int k_gain[3] = {2, 6, 18};   /* times a PC microphone's signal */
    g_gain = k_gain[gain < 0 ? 0 : gain > 2 ? 2 : gain];
    if (!g_wav_tried) wav_load();
    if (g_wavn) return 1;
    if (on && dev_open()) { g_on = 1; g_r = g_w; return 1; }
    dev_close(); g_on = 0;
    return 0;
}
int hostmic_active(void) { return g_on; }
/* how loud it is now, 0..100 of full scale after the gain (100: clipping, what a breath does) */
int hostmic_level(void) { return g_on ? g_peak * 100 / 2047 : 0; }

/* One 12-bit sample (0x800 = silence) for the game; 0 when there is no microphone. */
static int hostmic_sample_live(int *out);
int hostmic_sample(int *out) {   /* (clips.c records the samples and gives them back in a replay) */
    int clips_mic(int *have, int *v); int have = 0, v = 0;
    if (clips_mic(&have, &v)) { if (have) *out = v; return have; }
    have = hostmic_sample_live(&v); if (have) *out = v;
    clips_mic(&have, &v);
    return have;
}
static int hostmic_sample_live(int *out) {
    if (!g_wav_tried) wav_load();
    if (!g_on) return 0;
    int s;
    if (g_wavn) {
        s = g_wav[g_wavpos]; if (++g_wavpos >= g_wavn) g_wavpos = 0;
        int a = (s * g_gain) >> 4; if (a < 0) a = -a; if (a > 2047) a = 2047;
        if (a > g_peak) g_peak = a; else if (g_peak > 0 && !(g_wavpos & 15)) g_peak--;
    } else {
        unsigned w = g_w, have = w - g_r;
        if (have > 4000) { g_r = w - 800; have = 800; }   /* (the game fell behind, or was paused: skip to now, a tenth of a second back) */
        if (have) g_last = g_ring[g_r++ & (RING - 1)];
        s = g_last;   /* (ran dry: the last sample again) */
    }
    int v = (s * g_gain) >> 4;   /* 16 bits -> 12, times the sensitivity, clipped like the DS's amplifier */
    if (v > 0x7FF) v = 0x7FF; if (v < -0x800) v = -0x800;
    *out = 0x800 + v;
    return 1;
}
