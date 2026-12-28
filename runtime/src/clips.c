/* Clips: record a stretch of play and replay it exactly (both games).
 *
 * A clip is the machine at its start (a save state, made by state.c's op 5 into clips/NAME.phst) and, for every frame
 * after, what reached the game from outside it:
 *  - what the button layer was given: the frontends' keys and touch, its input (g_assist: sticks and buttons), and the
 *    window's direct calls (typed letters, clicks on the shop / train / shipyard / frog boards);
 *  - what it did: the keys, touch and microphone button it handed the DS, and every byte it wrote into the game's
 *    memory that frame (main RAM and DTCM compared before and after it ran);
 *  - the microphone's samples (hostmic_sample).
 * The replay runs the button layer on the recorded input (its hooks inside the game's frame, Link's stick walking for
 * one, follow its state), then takes back what it wrote and puts in what it wrote in the recording, and hands the DS
 * the recorded keys and touch. Its choices depend on the window too (the picture's width, the view, the prompts, the
 * look settings: the widescreen culling planes count the sun setting), so the recording's own bytes keep a replay
 * exact whatever the window shows. Every other change is the game's own, and the game runs the same way from the same
 * start with the same input.
 *
 * Settings that change the game's own code paths (text speed, widescreen's projection, the language) still have to
 * match: the clip keeps the settings it was made with and the replay names any that differ.
 *
 * A drift check: each frame a hash of main RAM is kept (taken before the button layer); the replay compares and
 * names the first frame that differs.
 *
 * Kept outside the save states (link_order.mk). Files: clips/NAME.phclip next to the save (the input), and
 * clips/NAME.phst (the start). A clip plays in the build that made it (the start is a save state of this build). */
#include "rt.h"
#include "assist.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

const char *save_dir(void);
void single_toast(const char *msg);
void state_request(int op, int k);
void assist_state_loaded(void);
int settings_text(char *buf, int n);

#define CLIP_SLOT 11
#define CLIP_VERSION 3
#define CLIP_MAX_FRAMES (60 * 60 * 30)   /* half an hour */

typedef struct { u16 keys, ext; u8 touch, tx, ty, mic; u32 patch_off, patch_len; u64 hash;
                 u16 in_keys, in_ext; u8 in_touch, in_tx, in_ty, pad; AssistInput a; } ClipFrame;
typedef struct { u32 frame; u16 kind; s16 arg; } ClipEvent;
typedef struct { char magic[8]; u32 version, ai_size, nframes, nmic, settings_len, patch_bytes, nevents; u64 start_frame; s64 start_time; char build[96]; } ClipHead;

/* CL_SNAP: the player's own moment is kept before a replay (taken where the clip's start is, at clips_frame_start);
 * CL_RETURNING: a replay is over and that moment is being loaded again, so the game goes on from where the player was
 * (release review, PH v0.9.14) */
enum { CL_IDLE, CL_STARTING, CL_REC, CL_LOADING, CL_PLAY, CL_SNAP, CL_RETURNING };
static int g_mode;
static char g_name[64], g_state_path[1200];
static ClipFrame *g_fr; static u32 g_nfr, g_capfr;
static s16 *g_mic; static u32 g_nmic, g_capmic, g_micpos;
static u8 *g_patch; static u32 g_npatch, g_cappatch;   /* (u32 guest address, u16 length, the bytes)... per frame */
static u8 *g_before_main, *g_before_dtcm;   /* the memory before the button layer ran */
static ClipEvent *g_ev; static u32 g_nev, g_capev, g_evpos;
static int g_injecting;          /* a recorded event is being handed to the button layer */
static u64 g_hash_now;                      /* this frame's hash (clips_frame), stored with the frame */
static u32 g_k;                  /* the clip frame now */
static u64 g_start_frame; static s64 g_start_time;
static char *g_settings; static u32 g_settings_len;
static long g_drift = -1;        /* the replay's first frame that differs, or -1 */
static int g_paused, g_step;     /* the replay waits (frontend_sdl.c clip_pause_loop); one frame to go, then wait again */
static long g_seek = -1, g_seek_after = -1;   /* running fast to this frame (then paused); the same after the start reloads */
static void export_close(void), export_open(void);
static void build_tag(char *out, size_t n);
static long g_export_drop;   /* the sound waiting in the SPU's ring as the start loads is from before it (the ring is in the state): dropped */
int spu_available(void), spu_take(s16 *out, int max_frames);
static int g_export; static FILE *g_wavf; static u32 g_wav_frames; static char g_export_dir[1200]; static u32 g_export_n;
static char g_msg[200];
static u32 g_export_bad; static int g_wav_bad;   /* pictures / sound an export couldn't write */
static u32 g_step_from;          /* the clip frame a step started from */
/* The player's own save while a replay runs. A state load keeps the save as it is (state.c), so a replay runs on the
 * player's current save; the game saving in the recording would otherwise write over it (ipc_card.c writes the file
 * ~60 frames after the game saves). The replay's saves stay in memory (never written: g_save_dirty is held at 0) and
 * the player's save comes back when the replay ends, however it ends (release review, v0.9.8). */
extern u8 g_save[]; extern int g_save_dirty;
#define CLIP_SAVE_MAX 0x100000u   /* (ipc_card.c's SAVE_MAX) */
static u8 *g_keep_sav; static int g_keep_sav_dirty, g_keep_sav_on;
static void save_keep(void) {
    if (g_keep_sav_on) return;   /* (scrubbing back reloads the start: the save kept is still the player's) */
    if (!g_keep_sav) return;   /* (clips_play refuses without it) */
    memcpy(g_keep_sav, g_save, CLIP_SAVE_MAX); g_keep_sav_dirty = g_save_dirty; g_keep_sav_on = 1;
}
static void save_back(void) {
    if (!g_keep_sav_on) return;
    memcpy(g_save, g_keep_sav, CLIP_SAVE_MAX); g_save_dirty = g_keep_sav_dirty; g_keep_sav_on = 0;
}
/* the player's moment from before the replay: a state file beside the clip slot's (its own name) */
static int g_have_return;
static u32 g_loading_frames, g_load_tries, g_busy_wait;
static void return_file(char *out, size_t n);
static void drop_return(void) { if (g_have_return) { char rf[1200]; return_file(rf, sizeof rf); remove(rf); } g_have_return = 0; }
static int copy_file(const char *from, const char *to);
static void slot_file(char *out, size_t n);
/* a replay ends, whatever ends it: the export's files closed; with go_back the player's moment is loaded again
 * (clips_frame_start finishes it, the save comes back then), otherwise the player's save comes back now and the game
 * goes on from where it is */
static void replay_end(int go_back) {
    g_paused = g_step = 0; g_seek = g_seek_after = -1;
    if (g_export) export_close();
    if (go_back && g_have_return) {
        char rf[1200], sf[1200]; return_file(rf, sizeof rf); slot_file(sf, sizeof sf);
        if (copy_file(rf, sf)) {
            void state_forget_clip_slot(void); state_forget_clip_slot();
            g_mode = CL_RETURNING; g_loading_frames = 0; g_load_tries = 0; g_busy_wait = 0;
            state_request(2, CLIP_SLOT);
            return;
        }
    }
    g_mode = CL_IDLE;
    drop_return();
    save_back();
}

static int grow(void **p, u32 *cap, u32 need, size_t sz) {
    if (need <= *cap) return 1;
    if (need > 0x40000000u) return 0;   /* (a damaged clip's counts: c would wrap and never reach need) */
    u32 c = *cap ? *cap : 1024; while (c < need) c *= 2;
    void *q = realloc(*p, (size_t)c * sz); if (!q) return 0;
    *p = q; *cap = c; return 1;
}
static u64 ram_hash(void) {
    const u64 *w = (const u64 *)g_main; u64 h = 0x9E3779B97F4A7C15ull, h2 = 0;
    for (size_t i = 0; i < MAIN_SIZE / 8; i += 2) { h = (h ^ w[i]) * 0x100000001B3ull; h2 = (h2 ^ w[i + 1]) * 0x9E3779B97F4A7C15ull + 1; }
    return h ^ (h2 << 1);
}
static void dump_ram(const char *tag, u32 k) {   /* debug: PH_CLIPDUMP=FRAME writes main RAM at that clip frame */
    static long want = -2; if (want == -2) { const char *e = getenv("PH_CLIPDUMP"); want = e ? atol(e) : -1; }
    if (want < 0 || (long)k != want) return;
    char p[256]; snprintf(p, sizeof p, "/tmp/clipram_%s.bin", tag); FILE *f = fopen(p, "wb"); if (f) { fwrite(g_main, 1, MAIN_SIZE, f); fclose(f); }
}
static void clip_path(const char *name, const char *ext, char *out, size_t n) { snprintf(out, n, "%sclips/%s%s", save_dir(), name, ext); }
static int name_ok(const char *s) {
    if (!*s || strlen(s) >= sizeof g_name) return 0;
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-' || *s == '_' || *s == ' ')) return 0;
    return 1;
}

const char *clips_state_path(void) { return g_state_path; }
/* the clip slot's own file (state.c writes and reads slot 12 in the states folder; the clip keeps it in clips/) */
static void slot_file(char *out, size_t n) {
    int save_profile(void); int p = save_profile();
    if (p > 1) snprintf(out, n, "%sstates-%d/slot-12.phst", save_dir(), p); else snprintf(out, n, "%sstates/slot-12.phst", save_dir());
}
static void return_file(char *out, size_t n) {
    int save_profile(void); int p = save_profile();
    if (p > 1) snprintf(out, n, "%sstates-%d/clip-return.phst", save_dir(), p); else snprintf(out, n, "%sstates/clip-return.phst", save_dir());
}
static int copy_file(const char *from, const char *to) {
    FILE *a = fopen(from, "rb"); if (!a) return 0;
    FILE *b = fopen(to, "wb"); if (!b) { fclose(a); return 0; }
    static u8 buf[1 << 16]; size_t n; int ok = 1;
    while ((n = fread(buf, 1, sizeof buf, a)) > 0) if (fwrite(buf, 1, n, b) != n) { ok = 0; break; }
    fclose(a); if (fclose(b) != 0) ok = 0;
    return ok;
}
/* the clip's start into slot 12 and asked for (the frame loop loads it: state.c's load lands where the start was
 * saved, in clips_frame) */
static int load_start(void) {
    char to[1200]; slot_file(to, sizeof to);
    if (!copy_file(g_state_path, to)) return 0;
    void state_forget_clip_slot(void); state_forget_clip_slot();
    g_mode = CL_LOADING; g_loading_frames = 0; g_load_tries = 0; g_busy_wait = 0;
    state_request(2, CLIP_SLOT);
    return 1;
}
static void clips_mkdir(void) {
    char d[1200]; snprintf(d, sizeof d, "%sclips", save_dir());
#ifdef _WIN32
    _mkdir(d);
#else
    mkdir(d, 0755);
#endif
}
int clips_mode(void) { return g_mode; }
int clips_replaying(void) { return g_mode == CL_PLAY || g_mode == CL_LOADING; }
int clips_busy_replay(void) { return g_mode == CL_PLAY || g_mode == CL_LOADING || g_mode == CL_SNAP || g_mode == CL_RETURNING; }
int clips_export_on(void) { return g_export != 0 && clips_replaying(); }
int clips_recording(void) { return g_mode == CL_REC || g_mode == CL_STARTING; }
u32 clips_frame_now(void) { return g_k; }
u32 clips_frames(void) { return g_nfr; }
const char *clips_name(void) { return g_name; }

/* ---- recording ---- */
int clips_record(const char *name) {
    if (g_mode != CL_IDLE) { snprintf(g_msg, sizeof g_msg, "a clip is already %s", clips_recording() ? "recording" : "playing"); return 0; }
    if (!name_ok(name)) { snprintf(g_msg, sizeof g_msg, "a clip's name: letters, digits, spaces, - and _"); return 0; }
    if (!g_before_main) g_before_main = malloc(MAIN_SIZE);
    if (!g_before_dtcm) g_before_dtcm = malloc(sizeof g_dtcm);
    if (!g_before_main || !g_before_dtcm) { snprintf(g_msg, sizeof g_msg, "out of memory"); return 0; }
    snprintf(g_name, sizeof g_name, "%s", name);
    {   /* a name already taken (two clips in the same second): -2, -3 ... (never over another clip's files) */
        char p1[1200], p2[1200];
        for (int i = 2; i < 100; i++) {
            clip_path(g_name, ".phclip", p1, sizeof p1); clip_path(g_name, ".phst", p2, sizeof p2);
            FILE *a = fopen(p1, "rb"), *b = fopen(p2, "rb"); int taken = a || b; if (a) fclose(a); if (b) fclose(b);
            if (!taken) break;
            if (strlen(name) + 4 >= sizeof g_name) break;
            snprintf(g_name, sizeof g_name, "%s-%d", name, i);
        }
    }
    clip_path(g_name, ".phst", g_state_path, sizeof g_state_path);
    g_nfr = g_nmic = g_npatch = g_nev = 0; g_k = 0; g_drift = -1;
    g_mode = CL_STARTING;   /* (the start is saved at the next frame's input: clips_frame) */
    return 1;
}
void clips_started(int ok, const char *err) {
    if (g_mode != CL_STARTING) return;
    if (!ok) { g_mode = CL_IDLE; snprintf(g_msg, sizeof g_msg, "Clip not started: %s", err && *err ? err : "the start couldn't be saved"); single_toast(g_msg); return; }
    {   /* the start: from the states folder into clips/ */
        char from[1200]; slot_file(from, sizeof from); clips_mkdir(); remove(g_state_path);
        if (rename(from, g_state_path) != 0 && !(copy_file(from, g_state_path) && remove(from) == 0)) {
            g_mode = CL_IDLE; snprintf(g_msg, sizeof g_msg, "Clip not started: couldn't keep its start"); single_toast(g_msg); return;
        }
    }
    /* PH: the button layer starts over here as it does when the replay loads the start, so both runs begin alike (its
     * sea camera and free camera keep state outside the game's memory; Spirit Tracks' is all cleared by its scripts) */
    if (g_game_ph) assist_state_loaded();
    g_start_frame = g_frames; g_start_time = (s64)time(NULL);
    free(g_settings); g_settings = NULL; g_settings_len = 0;
    { char *b = malloc(65536); if (b) { int n = settings_text(b, 65536); g_settings = b; g_settings_len = (u32)(n > 0 ? n : 0); } }
    g_mode = CL_REC;
    snprintf(g_msg, sizeof g_msg, "Recording clip \"%s\"", g_name); single_toast(g_msg);
}
static int write_clip(void) {
    clips_mkdir();
    char path[1200], tmp[1210]; clip_path(g_name, ".phclip", path, sizeof path); snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb"); if (!f) return 0;
    ClipHead h; memset(&h, 0, sizeof h); memcpy(h.magic, "PHCLIP1", 8);
    h.version = CLIP_VERSION; h.ai_size = sizeof(AssistInput); h.nframes = g_nfr; h.nmic = g_nmic; h.patch_bytes = g_npatch; h.nevents = g_nev;
    h.settings_len = g_settings_len; h.start_frame = g_start_frame; h.start_time = g_start_time;
    build_tag(h.build, sizeof h.build);
    int ok = fwrite(&h, sizeof h, 1, f) == 1 && (!g_settings_len || fwrite(g_settings, 1, g_settings_len, f) == g_settings_len) &&
             (!g_nfr || fwrite(g_fr, sizeof *g_fr, g_nfr, f) == g_nfr) && (!g_npatch || fwrite(g_patch, 1, g_npatch, f) == g_npatch) &&
             (!g_nev || fwrite(g_ev, sizeof *g_ev, g_nev, f) == g_nev);
    /* the microphone: runs of the same sample (most of it is "no sample") as (count, value) */
    for (u32 i = 0; ok && i < g_nmic; ) {
        u32 j = i; while (j < g_nmic && g_mic[j] == g_mic[i] && j - i < 0xFFFF) j++;
        u16 rec[2] = {(u16)(j - i), (u16)g_mic[i]}; ok = fwrite(rec, sizeof rec, 1, f) == 1; i = j;
    }
    if (fclose(f) != 0) ok = 0;
    if (ok) { remove(path); ok = rename(tmp, path) == 0; }
    if (!ok) remove(tmp);
    return ok;
}
int clips_stop(void) {
    if (g_mode == CL_REC) {
        g_mode = CL_IDLE;
        int ok = write_clip();
        snprintf(g_msg, sizeof g_msg, ok ? "Clip \"%s\" saved (%.1f s)" : "Clip \"%s\" couldn't be written", g_name, g_nfr / 59.8261);
        single_toast(g_msg); return ok;
    }
    if (g_mode == CL_PLAY || g_mode == CL_LOADING) {
        snprintf(g_msg, sizeof g_msg, "Replay stopped at %.1f s", g_k / 59.8261);
        replay_end(1);
        if (g_mode != CL_RETURNING) single_toast(g_msg);   /* (going back: told when it lands) */
        return 1;
    }
    if (g_mode == CL_SNAP) { g_mode = CL_IDLE; return 1; }   /* (nothing played yet) */
    if (g_mode == CL_RETURNING) return 1;   /* (on its way back already) */
    g_mode = CL_IDLE; return 0;
}

/* ---- replay ---- */
/* which build made a clip: its start is a state made in the movable code (the frame loop's window part), which loads
 * only in the build that made it (state.c's check, by where that code ends), so the clip is checked the same way
 * before its start is asked for */
void state_movable_text_end(void);
static void build_tag(char *out, size_t n) { snprintf(out, n, "%s %llx", PH_VERSION, (unsigned long long)(uintptr_t)&state_movable_text_end); }
static int read_clip(const char *name, char *why, size_t nwhy) {
    char path[1200]; clip_path(name, ".phclip", path, sizeof path);
    FILE *f = fopen(path, "rb"); if (!f) { snprintf(why, nwhy, "no clip \"%s\"", name); return 0; }
    ClipHead h; int ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, "PHCLIP1", 8);
    if (ok && (h.version != CLIP_VERSION || h.ai_size != sizeof(AssistInput))) { snprintf(why, nwhy, "made by another version of the game"); fclose(f); return 0; }
    if (ok) { char mine[96]; build_tag(mine, sizeof mine); h.build[sizeof h.build - 1] = 0;
              if (strcmp(h.build, mine)) { snprintf(why, nwhy, "\"%s\" was made by another build of the port (a clip plays in the build that made it)", name); fclose(f); return 0; } }
    if (ok) ok = h.nframes <= CLIP_MAX_FRAMES && h.settings_len <= 65536 && h.nmic <= (1u << 28) && h.nevents <= (1u << 24) &&
                 h.patch_bytes <= 0x3FFFFFFFu && grow((void **)&g_fr, &g_capfr, h.nframes + 1, sizeof *g_fr) &&
                 grow((void **)&g_patch, &g_cappatch, h.patch_bytes + 1, 1) && grow((void **)&g_mic, &g_capmic, h.nmic + 1, sizeof *g_mic) &&
                 grow((void **)&g_ev, &g_capev, h.nevents + 1, sizeof *g_ev);
    free(g_settings); g_settings = NULL; g_settings_len = 0;
    if (ok && h.settings_len) { g_settings = malloc(h.settings_len + 1); ok = g_settings && fread(g_settings, 1, h.settings_len, f) == h.settings_len; if (ok) { g_settings[h.settings_len] = 0; g_settings_len = h.settings_len; } }
    if (ok) ok = (!h.nframes || fread(g_fr, sizeof *g_fr, h.nframes, f) == h.nframes) && (!h.patch_bytes || fread(g_patch, 1, h.patch_bytes, f) == h.patch_bytes) &&
                 (!h.nevents || fread(g_ev, sizeof *g_ev, h.nevents, f) == h.nevents);
    for (u32 i = 0; ok && i < h.nmic; ) {
        u16 rec[2]; ok = fread(rec, sizeof rec, 1, f) == 1 && rec[0] && i + rec[0] <= h.nmic;
        for (u32 j = 0; ok && j < rec[0]; j++) g_mic[i++] = (s16)rec[1];
    }
    fclose(f);
    if (!ok) { snprintf(why, nwhy, "the clip's file is damaged"); return 0; }
    for (u32 i = 0; i < h.nframes; i++) if ((u64)g_fr[i].patch_off + g_fr[i].patch_len > h.patch_bytes) { snprintf(why, nwhy, "the clip's file is damaged"); return 0; }
    g_nfr = h.nframes; g_nmic = h.nmic; g_npatch = h.patch_bytes; g_nev = h.nevents; g_start_frame = h.start_frame; g_start_time = h.start_time;
    return 1;
}
/* the settings that steer the game's own code and differ from the clip's: their names, into out */
static void settings_differ(char *out, size_t n) {
    out[0] = 0; if (!g_settings) return;
    static const char *const k_play[] = {"text_speed", "widescreen", "language", "language_eur", "train_speed", "no_dizziness", "sailing_speed", NULL};   /* (the settings file's own keys) */
    char *now = malloc(65536); if (!now) return;
    settings_text(now, 65536);
    size_t used = 0;
    for (int i = 0; k_play[i]; i++) {
        char pat[80]; snprintf(pat, sizeof pat, "%s=", k_play[i]);
        const char *a = NULL, *b = NULL;
        for (char *p = g_settings; p && *p; ) { if (!strncmp(p, pat, strlen(pat)) && (p == g_settings || p[-1] == '\n')) { a = p + strlen(pat); break; } p = strchr(p, '\n'); if (p) p++; }
        for (char *p = now; p && *p; ) { if (!strncmp(p, pat, strlen(pat)) && (p == now || p[-1] == '\n')) { b = p + strlen(pat); break; } p = strchr(p, '\n'); if (p) p++; }
        size_t la = 0, lb = 0; while (a && a[la] && a[la] != '\n') la++; while (b && b[lb] && b[lb] != '\n') lb++;   /* (no strcspn: a new import would move the pins) */
        if ((a != NULL) != (b != NULL) || la != lb || (a && strncmp(a, b, la)))
            if (used + 32 < n) used += (size_t)snprintf(out + used, n - used, "%s%s", used ? ", " : "", k_play[i]);
    }
    free(now);
}
int clips_play(const char *name) {
    if (!g_before_main) g_before_main = malloc(MAIN_SIZE);
    if (!g_before_dtcm) g_before_dtcm = malloc(sizeof g_dtcm);
    if (!g_keep_sav) g_keep_sav = malloc(CLIP_SAVE_MAX);
    if (!g_before_main || !g_before_dtcm || !g_keep_sav) { snprintf(g_msg, sizeof g_msg, "Can't play: out of memory"); single_toast(g_msg); return 0; }
    /* another clip picked while one plays: the player's moment and save stay kept, the new clip's start loads */
    int switching = (g_mode == CL_PLAY || g_mode == CL_LOADING) && g_have_return && g_keep_sav_on;
    if (g_mode != CL_IDLE && !switching) { snprintf(g_msg, sizeof g_msg, "a clip is already %s", clips_recording() ? "recording" : "playing"); return 0; }
    char why[96];
    if (!name_ok(name)) { snprintf(g_msg, sizeof g_msg, "Can't play: no clip \"%s\"", name); single_toast(g_msg); return 0; }
    if (switching && g_export) export_close();
    if (!read_clip(name, why, sizeof why)) {
        snprintf(g_msg, sizeof g_msg, "Can't play: %s", why);
        if (switching) replay_end(1);   /* (the clip that was playing is gone from memory: back to the player's moment) */
        single_toast(g_msg); return 0;
    }
    snprintf(g_name, sizeof g_name, "%s", name);
    clip_path(name, ".phst", g_state_path, sizeof g_state_path);
    g_k = 0; g_micpos = 0; g_evpos = 0; g_drift = -1; g_paused = g_step = 0; g_seek = g_seek_after = -1;
    if (switching) {
        if (!load_start()) { replay_end(1); snprintf(g_msg, sizeof g_msg, "Can't play: the clip's start is missing"); single_toast(g_msg); return 0; }
        return 1;
    }
    {   /* the start must be there before the player's moment is taken */
        FILE *f = fopen(g_state_path, "rb"); if (!f) { snprintf(g_msg, sizeof g_msg, "Can't play: the clip's start is missing"); single_toast(g_msg); return 0; }
        fclose(f);
    }
    g_mode = CL_SNAP; g_loading_frames = 0;   /* (clips_frame_start keeps the player's moment, then loads the start) */
    return 1;
}
/* quitting, restarting or importing a save during a replay: no frames are left to go back in; the player's save is
 * put back at once (the game in memory is the clip's, but the program is about to end or start over) */
void clips_abandon(void) {
    if (g_mode == CL_REC || g_mode == CL_STARTING) { clips_stop(); return; }
    if (clips_busy_replay()) { if (g_export) export_close(); g_mode = CL_IDLE; g_paused = g_step = 0; g_seek = g_seek_after = -1; drop_return(); save_back(); }
}
void clips_play_failed(const char *err) {
    if (g_mode != CL_LOADING) return;
    if (!g_wavf) g_export = 0;   /* (an export asked for and not opened yet: nothing was written, see export_open) */
    replay_end(1); snprintf(g_msg, sizeof g_msg, "Can't play \"%s\": %s", g_name, err && *err ? err : "its start won't load"); single_toast(g_msg);
}
void clips_landed(void) {
    if (g_mode != CL_LOADING) { g_mode = CL_IDLE; return; }   /* (a clip's start loaded some other way: nothing to play) */
    g_mode = CL_PLAY; g_k = 0; g_micpos = 0; g_evpos = 0; g_drift = -1; g_paused = g_step = 0;
    g_export_drop = spu_available();
    if (g_export == 2) export_open();   /* (the files only once the start has loaded) */
    if (g_seek_after >= 0) { g_seek = g_seek_after; g_seek_after = -1; if (g_seek == 0) { g_seek = -1; g_paused = 1; } return; }   /* (scrubbing back: no notice) */
    char d[160]; settings_differ(d, sizeof d);
    if (d[0]) snprintf(g_msg, sizeof g_msg, "Replaying \"%s\" (made with other settings: %s)", g_name, d);
    else snprintf(g_msg, sizeof g_msg, "Replaying \"%s\"", g_name);
    if (!g_export) single_toast(g_msg);   /* (an export's pictures stay clean) */
}
/* any state loaded (state.c): a clip in progress ends there, unless it is a replay's own start */
void clips_any_load(int slot) {
    if (slot == CLIP_SLOT) return;
    if (g_mode == CL_REC || g_mode == CL_STARTING) { clips_stop(); return; }
    if (g_mode == CL_PLAY || g_mode == CL_LOADING || g_mode == CL_RETURNING) { replay_end(0); snprintf(g_msg, sizeof g_msg, "Replay ended: another state was loaded"); single_toast(g_msg); }
}

/* ---- each frame ---- */
static struct { u16 keys, ext; u8 touch, tx, ty; AssistInput a; } g_in;   /* this frame's input to the button layer (recording) */
static void finish(void) {
    int was_export = g_export != 0;
    if (g_export && g_wavf) { static s16 tail[8192 * 2]; int n = spu_take(tail, 8192); if (n > 0) { if (fwrite(tail, 4, (size_t)n, g_wavf) != (size_t)n) g_wav_bad = 1; g_wav_frames += (u32)n; } }   /* (the last frames' sound, not yet taken) */
    replay_end(1);
    if (was_export) {
        if (g_export_bad || g_wav_bad)
            snprintf(g_msg, sizeof g_msg, "Export incomplete: %u of %u pictures%s couldn't be written (is the disk full?)",
                     g_export_bad, g_export_n, g_wav_bad ? " and the sound" : "");
        else snprintf(g_msg, sizeof g_msg, "Clip \"%s\" exported: %u pictures and the sound in clips/%s-export", g_name, g_export_n, g_name);
        if (g_mode != CL_RETURNING) single_toast(g_msg);
        return; }
    /* (the drift check is for tests, in "clip status": the first load of a run, a clip's or a save state's, leaves a
     * few of the ARM7's sound-player bytes off from the recording's while the game itself goes the same way, so a
     * player shown it would be told of a difference they can't see; see st-pending-notes) */
    snprintf(g_msg, sizeof g_msg, "Replay done (%.1f s)", g_nfr / 59.8261);
    if (g_mode != CL_RETURNING) single_toast(g_msg);   /* (going back: told when it lands) */
}
/* a load landed at clips_frame_start's state_save: the clip's start, or the player's own moment back */
static void landed(void) {
    if (g_mode == CL_RETURNING) {
        g_mode = CL_IDLE; drop_return(); save_back();
        char m[260]; snprintf(m, sizeof m, "%s%sback where you were", g_msg, g_msg[0] ? ": " : "");
        snprintf(g_msg, sizeof g_msg, "%s", m); single_toast(g_msg);
        return;
    }
    clips_landed();
}
/* frontend_input's end, just before the button layer: the drift check's hash; the input it is given (kept, or the
 * recording's put in) */
/* At the start of the window's frame, right after the frame loop's state_service, where save states are made: a
 * clip's start is saved here, and a replay's load lands here (returning 1). */
void clips_frame_start(void) {
    if (g_keep_sav_on && (g_mode == CL_PLAY || g_mode == CL_LOADING || g_mode == CL_RETURNING)) g_save_dirty = 0;   /* (the replay's own saves: never written, see save_keep) */
    int state_save(int k, const char **err), card_busy(void); const char *err = "";
    if (g_mode == CL_SNAP) {   /* the player's moment, kept before the clip's start loads */
        if (card_busy()) {   /* (the game is saving: its save is written first, then the moment is taken) */
            if (++g_loading_frames < 300) return;
            g_mode = CL_IDLE; snprintf(g_msg, sizeof g_msg, "Can't play: the game is saving. Try again in a moment."); single_toast(g_msg); return;
        }
        char sf[1200], rf[1200]; slot_file(sf, sizeof sf); return_file(rf, sizeof rf); remove(sf);
        int r = state_save(CLIP_SLOT, &err);
        if (r == 1) { landed(); return; }   /* (the player's moment loaded back: the replay is over) */
        if (r < 0) { g_mode = CL_IDLE; snprintf(g_msg, sizeof g_msg, "Can't play: %s", err && *err ? err : "your moment couldn't be kept"); single_toast(g_msg); return; }
        remove(rf);
        if (rename(sf, rf) != 0 && !(copy_file(sf, rf) && remove(sf) == 0)) {
            g_mode = CL_IDLE; snprintf(g_msg, sizeof g_msg, "Can't play: your moment couldn't be kept"); single_toast(g_msg); return;
        }
        g_have_return = 1;
        save_keep();
        if (!load_start()) { g_mode = CL_IDLE; drop_return(); save_back(); snprintf(g_msg, sizeof g_msg, "Can't play: the clip's start is missing"); single_toast(g_msg); }
        return;
    }
    if (g_mode != CL_STARTING && g_mode != CL_LOADING && g_mode != CL_RETURNING) return;
    if ((g_mode == CL_LOADING || g_mode == CL_RETURNING) && ++g_loading_frames < 3) return;   /* (the frame loop loads it at its next turn) */
    if (g_mode == CL_LOADING || g_mode == CL_RETURNING) {
        /* it didn't load: the replay's game was saving (state.c refuses then; its saves are never written, so the
         * flag is cleared above and the load asked again), or state.c said why */
        if (card_busy() && g_busy_wait++ < 600) { g_loading_frames = 0; return; }   /* (mid-write: asked again once it's done) */
        if (++g_load_tries < 20) { g_loading_frames = 0; state_request(2, CLIP_SLOT); return; }
        if (g_mode == CL_LOADING) { clips_play_failed(""); return; }
        g_mode = CL_IDLE; drop_return(); save_back();
        snprintf(g_msg, sizeof g_msg, "Couldn't go back to where you were: the game goes on from the clip's end"); single_toast(g_msg);
        return;
    }
    if (g_mode == CL_STARTING) { char sf[1200]; slot_file(sf, sizeof sf); remove(sf); }   /* (a replay leaves its start there: a failed write mustn't hand it on) */
    int r = state_save(CLIP_SLOT, &err);
    if (r == 1) landed();
    else clips_started(r == 0, err);
}
void clips_frame(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    if (g_mode == CL_STARTING || g_mode == CL_LOADING) return;
    if (g_mode == CL_PLAY && g_k >= g_nfr) { finish(); return; }   /* (the game goes on, the player's again) */
    if (g_mode == CL_PLAY && g_seek >= 0 && (long)g_k + 1 >= g_seek) { g_seek = -1; g_paused = 1; }   /* (this frame runs: paused after it, g_k = the target) */
    if (g_mode != CL_REC && g_mode != CL_PLAY) return;
    g_hash_now = ram_hash();
    if (g_mode == CL_REC) {
        g_in.keys = *keys; g_in.ext = *ext; g_in.touch = (u8)(*touch != 0); g_in.tx = (u8)*tx; g_in.ty = (u8)*ty; g_in.a = g_assist;
        return;
    }
    ClipFrame *f = &g_fr[g_k];
    dump_ram("play", g_k);
    if (g_drift < 0 && g_hash_now != f->hash) {
        g_drift = (long)g_k;
        LOG(0, "clips: \"%s\" differs from the recording at frame %u\n", g_name, g_k);
    }
    *keys = f->in_keys; *ext = f->in_ext; *touch = f->in_touch; *tx = f->in_tx; *ty = f->in_ty; g_assist = f->a;
    {   /* the window's direct calls that frame, in order */
        void assist_type(int), assist_shop_click(int), assist_train_click(int), assist_yard_click(int), assist_frog_click(int);
        g_injecting = 1;
        while (g_evpos < g_nev && g_ev[g_evpos].frame <= g_k) {
            ClipEvent *e = &g_ev[g_evpos++];
            switch (e->kind) {
            case 1: assist_type(e->arg); break;
            case 2: assist_shop_click(e->arg); break;
            case 3: assist_train_click(e->arg); break;
            case 4: assist_yard_click(e->arg); break;
            case 5: assist_frog_click(e->arg); break;
            }
        }
        g_injecting = 0;
    }
}
static void put_run(u32 addr, const u8 *p, u32 n) {
    while (n) {
        u32 m = n > 0xFFFF ? 0xFFFF : n;
        if (!grow((void **)&g_patch, &g_cappatch, g_npatch + 6 + m, 1)) return;
        memcpy(g_patch + g_npatch, &addr, 4); u16 l = (u16)m; memcpy(g_patch + g_npatch + 4, &l, 2); memcpy(g_patch + g_npatch + 6, p, m);
        g_npatch += 6 + m; addr += m; p += m; n -= m;
    }
}
static void diff_area(u32 base, const u8 *before, const u8 *now, u32 size) {
    for (u32 b = 0; b < size; b += 4096) {
        u32 e = b + 4096 > size ? size : b + 4096;
        if (!memcmp(before + b, now + b, e - b)) continue;
        for (u32 i = b; i < e; ) {
            if (before[i] == now[i]) { i++; continue; }
            u32 j = i + 1, same = 0;
            while (j < e && same < 8) { if (before[j] == now[j]) same++; else same = 0; j++; }
            u32 end = j - same;
            put_run(base + i, now + i, end - i); i = j;
        }
    }
}
static void revert_area(const u8 *before, u8 *now, u32 size) {   /* what the button layer wrote this frame, taken back */
    for (u32 b = 0; b < size; b += 4096) {
        u32 e = b + 4096 > size ? size : b + 4096;
        if (memcmp(before + b, now + b, e - b)) memcpy(now + b, before + b, e - b);
    }
}
/* around the button layer (assist_apply / assist_st_apply): phase 0 before it, phase 1 after it */
int clips_assist(int phase, u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    extern int g_assist_mic;
    if (g_mode != CL_REC && g_mode != CL_PLAY) return 0;
    if (g_mode == CL_PLAY && g_k >= g_nfr) return 0;
    if (phase == 0) {
        memcpy(g_before_main, g_main, MAIN_SIZE); memcpy(g_before_dtcm, g_dtcm, sizeof g_dtcm);
        if (g_mode == CL_REC) dump_ram("rec", g_nfr);
        return 0;
    }
    if (g_mode == CL_REC) {
        if (g_nfr >= CLIP_MAX_FRAMES || !grow((void **)&g_fr, &g_capfr, g_nfr + 1, sizeof *g_fr)) { clips_stop(); return 0; }
        ClipFrame *f = &g_fr[g_nfr];
        memset(f, 0, sizeof *f);
        f->hash = g_hash_now;
        f->in_keys = g_in.keys; f->in_ext = g_in.ext; f->in_touch = g_in.touch; f->in_tx = g_in.tx; f->in_ty = g_in.ty; f->a = g_in.a;
        f->keys = *keys; f->ext = *ext; f->touch = (u8)(*touch != 0); f->tx = (u8)*tx; f->ty = (u8)*ty; f->mic = (u8)g_assist_mic;
        f->patch_off = g_npatch;
        diff_area(0x02000000u, g_before_main, g_main, MAIN_SIZE);
        diff_area(g_dtcm_base, g_before_dtcm, g_dtcm, sizeof g_dtcm);
        f->patch_len = g_npatch - f->patch_off;
        g_nfr++; g_k = g_nfr;
        return 0;
    }
    ClipFrame *f = &g_fr[g_k];
    revert_area(g_before_main, g_main, MAIN_SIZE);
    revert_area(g_before_dtcm, g_dtcm, sizeof g_dtcm);
    u32 pend = f->patch_off + f->patch_len;   /* (read_clip checked it against the patch bytes) */
    for (u32 o = f->patch_off; o + 6 <= pend; ) {
        u32 a; u16 l; memcpy(&a, g_patch + o, 4); memcpy(&l, g_patch + o + 4, 2);
        if (l > pend - o - 6) break;   /* (a damaged record) */
        const u8 *p = g_patch + o + 6;
        if (a >= 0x02000000u && a - 0x02000000u <= MAIN_SIZE - l) memcpy(g_main + (a - 0x02000000u), p, l);
        else if (a >= g_dtcm_base && a - g_dtcm_base <= sizeof g_dtcm - l) memcpy(g_dtcm + (a - g_dtcm_base), p, l);
        o += 6u + l;
    }
    *keys = f->keys; *ext = f->ext; *touch = f->touch; *tx = f->tx; *ty = f->ty; g_assist_mic = f->mic;
    g_k++;
    return 0;
}
/* the button layer's direct entry points (typing, board clicks) call this first: kept while recording; 1 = drop the
 * call (a live one during a replay: the recording's are handed over at their frames) */
int clips_event(int kind, int arg) {
    if (g_mode == CL_REC) {
        if (grow((void **)&g_ev, &g_capev, g_nev + 1, sizeof *g_ev)) { ClipEvent *e = &g_ev[g_nev++]; e->frame = g_nfr; e->kind = (u16)kind; e->arg = (s16)arg; }
        return 0;
    }
    if (clips_replaying()) return !g_injecting;
    return 0;
}
/* hostmic.c's sample: recorded, or the recording's while replaying. 1 = replaced (*have, *v hold it) */
int clips_mic(int *have, int *v) {
    if (g_mode == CL_REC) {
        if (grow((void **)&g_mic, &g_capmic, g_nmic + 1, sizeof *g_mic)) g_mic[g_nmic++] = (s16)(*have ? *v : -32768);
        return 0;
    }
    if (g_mode == CL_PLAY) {
        if (g_micpos < g_nmic) { s16 s = g_mic[g_micpos++]; *have = s != -32768; *v = *have ? s : 0; }
        else { *have = 0; *v = 0; }
        return 1;
    }
    return 0;
}

int clips_paused(void) { return g_paused && g_mode == CL_PLAY; }
void clips_set_paused(int on) { g_paused = on && g_mode == CL_PLAY; g_step = 0; }
void clips_step(void) { if (g_mode == CL_PLAY) { g_paused = 0; g_step = 1; g_step_from = g_k; } }
int clips_step_done(void) { if (g_step && g_k > g_step_from) { g_step = 0; return 1; } return 0; }   /* (one frame run since the step) */

/* ---- scrubbing ---- */
int clips_fast(void) { return (g_mode == CL_PLAY || g_mode == CL_LOADING) && (g_seek >= 0 || g_seek_after >= 0 || g_export); }
long clips_seek_target(void) { return g_seek >= 0 ? g_seek : g_seek_after; }
/* to clip frame `to` (paused there): forward runs fast; back loads the start again and runs fast from there */
void clips_seek(long to) {
    if (g_mode != CL_PLAY) return;
    if (to < 0) to = 0;
    if (to > (long)g_nfr - 1) to = (long)g_nfr - 1;
    g_paused = 0; g_step = 0;
    if (to == (long)g_k) { g_paused = 1; return; }   /* (already there) */
    if (to > (long)g_k) { g_seek = to; return; }
    g_seek = -1; g_seek_after = to;
    g_k = 0; g_micpos = 0; g_evpos = 0;
    if (!load_start()) { g_seek_after = -1; finish(); }
}

/* ---- export: every picture shown (PNG, the window's size) and the sound (WAV), at full speed ---- */
static void wav_head(FILE *f, u32 frames) {
    u32 rate = 32728, bytes = frames * 4, x; u16 v;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); x = 36 + bytes; fwrite(&x, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    x = 16; fwrite(&x, 4, 1, f); v = 1; fwrite(&v, 2, 1, f); v = 2; fwrite(&v, 2, 1, f);
    fwrite(&rate, 4, 1, f); x = rate * 4; fwrite(&x, 4, 1, f); v = 4; fwrite(&v, 2, 1, f); v = 16; fwrite(&v, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
}
static void export_close(void) {
    if (g_wavf) { wav_head(g_wavf, g_wav_frames); if (ferror(g_wavf)) g_wav_bad = 1; if (fclose(g_wavf) != 0) g_wav_bad = 1; g_wavf = NULL; }
    g_export = 0;
}
static void export_open(void) {
    snprintf(g_export_dir, sizeof g_export_dir, "%sclips/%s-export", save_dir(), g_name);
#ifdef _WIN32
    _mkdir(g_export_dir);
#else
    mkdir(g_export_dir, 0755);
#endif
    char p[1300]; snprintf(p, sizeof p, "%s/sound.wav", g_export_dir);
    g_wavf = fopen(p, "wb"); g_wav_frames = 0; g_export_n = 0; g_export_bad = 0; g_wav_bad = !g_wavf;
    if (g_wavf) wav_head(g_wavf, 0);
    g_export = 1;
}
int clips_export(const char *name) {
    if (!clips_play(name)) return 0;
    g_export = 2;   /* (export_open makes the folder and the sound file once the start has loaded) */
    return 1;
}
int clips_exporting(void) { return g_export && g_mode == CL_PLAY && g_k > 0; }   /* (the picture shown as the start loads is the one before) */
/* the frontend's audio step: this frame's samples (stereo 16-bit) */
void clips_audio(const s16 *buf, int n) {
    if (g_export != 1 || g_mode != CL_PLAY || !g_wavf || n <= 0) return;   /* (from the start: frame 0's sound too) */
    if (g_export_drop > 0) { long d = g_export_drop < n ? g_export_drop : n; g_export_drop -= d; buf += 2 * d; n -= (int)d; if (n <= 0) return; }
    if (fwrite(buf, 4, (size_t)n, g_wavf) != (size_t)n) g_wav_bad = 1;
    g_wav_frames += (u32)n;
}
/* the next picture's file (the frontend writes it after showing it) */
const char *clips_export_next(void) {
    static char p[1400];
    snprintf(p, sizeof p, "%s/picture_%06u.png", g_export_dir, g_export_n++);   /* (six digits: up to 108,000 frames sort by name) */
    return p;
}
void clips_export_failed(void) { g_export_bad++; }   /* (the frontend couldn't read or write a picture) */

/* ---- the menu's list (Settings > Game) ---- */
#include <dirent.h>
/* the saved clips, newest name last (names sort by their time stamp): name and length in frames */
int clips_list(char names[][64], u32 *frames, int max) {
    char dir[1200]; snprintf(dir, sizeof dir, "%sclips", save_dir());
    DIR *d = opendir(dir); if (!d) return 0;
    int n = 0; struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        size_t l = strlen(e->d_name);
        if (l < 8 || l - 7 >= 64 || strcmp(e->d_name + l - 7, ".phclip")) continue;
        char nm[64]; memcpy(nm, e->d_name, l - 7); nm[l - 7] = 0;
        if (!name_ok(nm)) continue;
        char p[1300]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        FILE *f = fopen(p, "rb"); ClipHead h;
        if (!f) continue;
        int ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, "PHCLIP1", 8) && h.version == CLIP_VERSION;
        fclose(f);
        if (!ok) continue;
        int at = n; while (at > 0 && strcmp(names[at - 1], nm) > 0) { memcpy(names[at], names[at - 1], 64); frames[at] = frames[at - 1]; at--; }
        snprintf(names[at], 64, "%s", nm); frames[at] = h.nframes; n++;
    }
    closedir(d);
    return n;
}
int clips_delete(const char *name) {
    if (!name_ok(name) || (g_mode != CL_IDLE && !strcmp(name, g_name))) return 0;
    char p[1200]; clip_path(name, ".phclip", p, sizeof p); int a = remove(p) == 0;
    clip_path(name, ".phst", p, sizeof p); remove(p);
    return a;
}
/* a new clip named by the time ("clip_2026-12-23_16-40-05") */
int clips_record_now(void) {
    time_t t = time(NULL); struct tm *tm = localtime(&t); char nm[64];
    snprintf(nm, sizeof nm, "clip_%04d-%02d-%02d_%02d-%02d-%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
    return clips_record(nm);
}
/* Ctrl+F12 in play: start, or stop and keep */
void clips_toggle_record(void) {
    if (clips_recording()) clips_stop();
    else if (g_mode == CL_IDLE) { if (!clips_record_now()) single_toast(g_msg); }
}
/* the harness: "clip ..." */
int clips_status(char *out, int n) {
    static const char *const k_m[] = {"idle", "starting", "recording", "loading", "playing", "keeping your moment", "going back"};
    return snprintf(out, (size_t)n, "%s \"%s\" frame %u of %u patch %u events %u mic %u drift %ld", k_m[g_mode], g_name, g_k, g_nfr, g_npatch, g_nev, g_nmic, g_drift);
}
const char *clips_message(void) { return g_msg; }
