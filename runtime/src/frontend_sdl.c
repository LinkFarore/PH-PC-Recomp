/* SDL2 window, input and screen layouts.
 *
 * The game always works with two logical screens (top, bottom); how they are
 * shown is entirely up to this layer:
 *   Single   (default) one picture composed from both screens by single.c: the
 *            map as a minimap, two-screen scenes stitched, menus side by side...
 *   Focus    one screen fills the window, the other is a picture-in-picture
 *   Stacked  classic DS arrangement
 *   Side     side by side
 * The mouse is the stylus wherever the bottom (touch) screen is drawn (in the
 * single layout: wherever the compositor put the touch screen's content).
 *
 * Pointer-free play (assist.c): the action inputs below are turned into the stylus
 * gestures the game expects, measured against where Link and things really are.
 *
 * Keys: arrows walk in the field (elsewhere the D-pad / menu selection), Space action,
 *       Left Shift roll / back, F slash, G spin attack, E use item, Tab Menu,
 *       B (hold) blow into the microphone, C (hold) close the lid, M (hold) map peek,
 *       X=A Z=B S=X A=Y Q=L W=R Enter=Start RShift/Backspace=Select (DS buttons),
 *       ` (backquote, hold) fast-forward, F9 mute,
 *       F1 layout, F2 swap focused screen, Tab show/hide picture-in-picture (two-screen
 *       layouts), F3 move picture-in-picture, F4 smooth/sharp scaling, F5 save state,
 *       F8 load state, F6 / F7 state slot, F10 frames per second, F11 fullscreen,
 *       F12 screenshot (screenshots/ next to the program), hold Esc for a second to quit (a tap does nothing: Steam's
 *       desktop controller layout sends Esc for B / Start, which used to close the game)
 *
 * Controllers (SDL GameController: Xbox / XInput, Steam Controller, PlayStation 4/5,
 * Switch Pro and Joy-Cons, read by place: a Switch pad's B is where Xbox's A is; button
 * names below are Xbox, PlayStation in brackets):
 *   left stick      walk / run (further = faster); menus: move the selection
 *   A [Cross]       action: talk / read / open / lift / attack, next text, choose
 *   B [Circle]      roll; menus: back       X [Square] slash    Y [Triangle] spin attack
 *   RB              use the equipped item   LB         item bar (DS A)
 *   Back [Share]    Menu                    Back+Start close the lid
 *   Start [Options] DS Start                D-pad      DS D-pad / menu selection
 *   L3 (hold)       blow into the microphone            R3 (hold) map peek
 *   right stick     moves an on-screen pointer; RT taps / drags there (hides after 3 s)
 *   LT (hold)       fast-forward     Guide/PS button: swap focused screen */
#ifdef PH_SDL
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#else
#include <sys/stat.h>
#endif
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <math.h>
#include "rt.h"

extern u32 g_screen[2][256 * 192];
int gpu_a_on_top(void);
extern int g_fold;

static SDL_Window *g_win;
static SDL_Renderer *g_ren;
#include "single.h"
#include "perf.h"
#include "settings.h"
#include "assist.h"
#include "gamestate.h"
#include "keybind.h"
#include "padbind.h"
/* layouts: 0 focus + picture-in-picture, 1 stacked, 2 side by side, 3 single screen */
#define LAYOUT_SINGLE 3
static int g_canvas_w, g_canvas_h;
/* the single-screen layout is built from Phantom Hourglass's game state (single.c); until
 * Spirit Tracks has its own, it gets the two-screen layouts (side by side by default) */
static int layout_for_game(int l) { return l; }   /* (both games have the single-screen layout now; ST via gamestate.c) */
int single_main_layer(const u32 **px, int *w, int *h, float *x, float *y, float *dw, float *dh);
const u32 *single_overlay(int *w, int *h);
int single_overlay_dirty(int (*r)[4], int max);

/* ------------------------------------------------------------ the window's pictures
 * Two ways to put pictures in the window: with OpenGL in the window's own context
 * (gl3d.c glshow_*: the default; the high-resolution 3D then stays on the graphics
 * card), or through SDL's renderer (when there is no OpenGL 3.3, or the setting says
 * so). Positions are in window units (g_ux, g_uy turn them into output pixels). */
#include "gpu3d_poly.h"
static int g_gls;   /* drawn with OpenGL */
int g_present_gpu = 1;   /* settings: "Picture shown by" (takes effect at the next start) */
enum { T_TOP, T_BOT, T_CANVAS, T_MAIN, T_MENU, T_N };   /* [T_TOP] logical top, [T_BOT] logical bottom screen */
static SDL_Texture *g_stex[T_N]; static int g_stw[T_N], g_sth[T_N];
static SDL_BlendMode g_premult; static int g_premult_ok;
static float g_ux = 1, g_uy = 1;
static void out_size(int *ow, int *oh) {
    if (g_gls) SDL_GL_GetDrawableSize(g_win, ow, oh); else SDL_GetRendererOutputSize(g_ren, ow, oh);
}
/* make the picture w x h; 1 when it was (re)made and holds nothing yet */
static int tex_size(int slot, int w, int h) {
    if (g_gls) return glshow_texture(slot, w, h);
    if (g_stex[slot] && g_stw[slot] == w && g_sth[slot] == h) return 0;
    if (g_stex[slot]) SDL_DestroyTexture(g_stex[slot]);
    g_stex[slot] = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    g_stw[slot] = w; g_sth[slot] = h;
    return 1;
}
static void tex_put(int slot, int x, int y, int w, int h, const u32 *px, int stride) {
    if (g_gls) { glshow_upload(slot, x, y, w, h, px, stride); return; }
    if (!g_stex[slot]) return;
    SDL_Rect r = {x, y, w, h};
    SDL_UpdateTexture(g_stex[slot], &r, px, stride * 4);
}
/* blend: 0 opaque, 1 alpha, 2 premultiplied alpha */
static void tex_draw(int slot, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, int blend, int alpha, int smooth) {
    if (g_gls) { glshow_draw(slot, sx, sy, sw, sh, dx * g_ux, dy * g_uy, dw * g_ux, dh * g_uy, blend, alpha, smooth); return; }
    if (!g_stex[slot]) return;
    SDL_SetTextureBlendMode(g_stex[slot], blend == 0 ? SDL_BLENDMODE_NONE : blend == 2 && g_premult_ok ? g_premult : SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaMod(g_stex[slot], (Uint8)alpha);
    SDL_SetTextureScaleMode(g_stex[slot], smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
    SDL_Rect src = {(int)sx, (int)sy, (int)sw, (int)sh};
    SDL_FRect dst = {dx, dy, dw, dh};
    SDL_RenderCopyF(g_ren, g_stex[slot], &src, &dst);
}
static void fill_rect(float x, float y, float w, float h, int r, int g, int b, int a) {
    if (g_gls) { glshow_fill(x * g_ux, y * g_uy, w * g_ux, h * g_uy, (u32)a << 24 | (u32)r << 16 | (u32)g << 8 | (u32)b); return; }
    SDL_SetRenderDrawColor(g_ren, (Uint8)r, (Uint8)g, (Uint8)b, (Uint8)a);
    SDL_FRect q = {x, y, w, h};
    SDL_RenderFillRectF(g_ren, &q);
}
/* a new picture, black; ww x wh: the window's size in its own units */
static void frame_clear(int ww, int wh) {
    int ow, oh; out_size(&ow, &oh);
    if (g_gls) { g_ux = ww > 0 ? (float)ow / ww : 1; g_uy = wh > 0 ? (float)oh / wh : 1; glshow_begin(ow, oh); return; }
    g_ux = g_uy = 1;
    SDL_RenderSetLogicalSize(g_ren, ww, wh);
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
}
static int frame_read(u32 *buf, int ow, int oh) {
    if (g_gls) return glshow_read(buf, ow, oh);
    return SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_ARGB8888, buf, ow * 4) == 0;
}
static u64 g_swap_at;   /* when the last picture was handed over (with V-sync: about when the monitor took it) */
static void frame_show(void) { if (g_gls) glshow_present(); else SDL_RenderPresent(g_ren); g_swap_at = SDL_GetPerformanceCounter(); }
/* V-sync (settings): the picture waits for the monitor. With OpenGL "adaptive" when the
 * card has it: a late picture is shown at once instead of waiting a whole refresh. */
static int g_vsync = 1;
static struct { int ok, smooth, cw, ch, split, ww, wh; float dx, dy, dw, dh; SDL_Rect rc; } g_sub;   /* how the last picture was drawn (frames in between) */
static void vsync_apply(void) {
    extern int g_control;
    int on = g_vsync && !g_control;
    if (g_gls) { if (!on) SDL_GL_SetSwapInterval(0); else if (SDL_GL_SetSwapInterval(-1) != 0) SDL_GL_SetSwapInterval(1); }
    else if (g_ren) SDL_RenderSetVSync(g_ren, on);
}
static SDL_Rect g_rect_canvas;
static int g_show_fps;
static int g_layout = LAYOUT_SINGLE, g_focus = 1, g_pip = 1, g_pip_corner = 1, g_smooth = 0, g_fast = 0;
static int g_headless;
/* closing the game: the moment is kept as the resume state (state.c), written at the
 * next frame, which then exits; the save file is written at exit as always */
static int g_quitting;
static void quit_game(void) {
    void state_request(int op, int k); int clips_recording(void), clips_busy_replay(void), clips_stop(void); void clips_abandon(void);
    if (clips_recording()) clips_stop();   /* (a clip being recorded is kept) */
    /* during a replay the game in memory is the clip's: the player's save is put back and the program ends here (the
     * moment kept as "continue where you quit" stays the one from before) */
    if (clips_busy_replay()) { clips_abandon(); exit(0); }
    if (g_quitting++) exit(0);   /* asked twice: just go */
    state_request(3, 0);
}
static u64 g_next_tick;
static u64 g_frame_t0;   /* when this frame's time began (the pacing's schedule) */
static int g_pad_fast;   /* (below) */
static int g_mon_hz;     /* the monitor's refresh rate (asked now and then; 0 not known) */
/* Frame interpolation (gpu2d.c, interp3d.c): when the picture being made now will be seen, in
 * frames since this frame began. Each picture's 3D is then the moment it is seen (a fixed time
 * behind), whether it is the frame's own picture (shown after the game's work, which takes a
 * varying time) or one in between: even movement. With V-sync the picture is seen at the
 * monitor's next refresh after the last one. */
int clips_fast(void);   /* (clips.c: a clip seeking or exporting runs as fast-forward does) */
double frontend_present_frac(void) {
    extern int g_control;
    if (g_control || g_fast || g_pad_fast || clips_fast() || !g_gls || !g_frame_t0) return 0;
    u64 freq = SDL_GetPerformanceFrequency(), frame = (u64)(freq / 59.8261);
    u64 now = SDL_GetPerformanceCounter(), seen = now;
    if (g_vsync && g_mon_hz > 0 && g_swap_at) {
        u64 P = freq / (u64)g_mon_hz;
        seen = g_swap_at + P;
        if (seen < now) seen += ((now - seen) / P + 1) * P;
    }
    double f = seen > g_frame_t0 ? (double)(seen - g_frame_t0) / (double)frame : 0;
    return f > 2 ? 2 : f;
}
static double *g_after_wait;
static SDL_Rect g_rect_top, g_rect_bot;
/* pixel width of each logical screen's picture and how many of those columns are
 * widescreen extension on each side (only the screen showing engine A widens) */
static int g_w_top = 256, g_w_bot = 256, g_ext_top = 0, g_ext_bot = 0;
extern u32 g_screen_wide[2][192 * WIDE_WMAX]; extern int g_screen_wide_w, g_screen_wide_ext;
int gpu2d_wide_to_ds(int e, int X, int Y);
extern int g_wide_ext; void gpu3d_set_wide(int ext);
static const struct { const char *name; int ext; } g_wide_modes[] = {
    {"16:9", 43}, {"21:9", 96}, {"4:3 (DS)", 0}, {"16:10", 26}};
static void wide_cycle(void) {
    int n = (int)(sizeof g_wide_modes / sizeof g_wide_modes[0]), k = 0;
    for (int i = 0; i < n; i++) if (g_wide_modes[i].ext == g_wide_ext) k = i;
    k = (k + 1) % n;
    gpu3d_set_wide(g_wide_modes[k].ext);
    char m[64]; snprintf(m, sizeof m, "widescreen %s", g_wide_modes[k].name);
    void title_note_ext(const char *msg, unsigned ms); title_note_ext(m, 2500);
}
static u16 g_host_keys = 0x3FF, g_host_ext = 0x7F;
static int g_kb_cam;   /* the free camera's keys held: 1 left, 2 right, 4 lower, 8 higher */
static int g_mouse_touch, g_mtx, g_mty;

/* ---- audio ---- */
int spu_take(s16 *out, int max_frames);
int spu_available(void);
static SDL_AudioDeviceID g_audio;
static int g_mute;
/* settings (frontend_menu.inc) */
static int g_volume = 100, g_mute_bg = 0, g_prompt_mode = 0, g_deadzone = 22, g_focus_lost, g_menu_request;
static void prompts_apply(void);
static void settings_apply(void);

static void audio_init(void) {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) { LOG(0, "audio: %s\n", SDL_GetError()); return; }
    SDL_AudioSpec want = {0}, have;
    want.freq = 32728;          /* the DS mixer rate (33.513982 MHz / 1024); SDL resamples */
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 512;
    g_audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!g_audio) { LOG(0, "audio: %s\n", SDL_GetError()); return; }
    SDL_PauseAudioDevice(g_audio, 0);
}

/* Move this frame's samples to the device. Video pacing is the master clock;
 * the queue is kept between ~1 and ~4 frames deep by dropping samples when it
 * runs long (e.g. after a stall) so latency stays low. */
static void audio_pump(void) {
    static s16 buf[8192 * 2];
    int n = spu_take(buf, 8192);
    { void clips_audio(const s16 *, int); clips_audio(buf, n); }   /* (a clip's export keeps the sound) */
    if (!g_audio || g_mute || g_fast || clips_fast() || (g_mute_bg && g_focus_lost)) return;
    u32 queued = SDL_GetQueuedAudioSize(g_audio) / 4;
    if (queued > 547 * 4) return;
    if (g_volume < 100) {   /* the settings menu's volume (a curve: half way sounds half as loud) */
        float k = (g_volume / 100.0f) * (g_volume / 100.0f);
        for (int i = 0; i < n * 2; i++) buf[i] = (s16)(buf[i] * k);
    }
    SDL_QueueAudio(g_audio, buf, (u32)n * 4);
}

/* ---- game controllers ---- */
#define MAX_PADS 4
static SDL_GameController *g_pads[MAX_PADS];
static u16 g_pad_keys = 0x3FF, g_pad_ext = 0x7F;
static AssistInput g_pad_assist, g_kb_assist;
int clips_replaying(void), clips_paused(void); void clips_set_paused(int on); int clips_step_done(void); void clips_step(void); int clips_stop(void);
int clips_fast(void), clips_exporting(void); void clips_seek(long to); unsigned clips_frame_now(void);
static int g_pad_lid, g_kb_arrows, g_kb_fold;   /* arrows: bit 0 right, 1 left, 2 up, 3 down */
static int g_pad_fast;
static float g_cur_x = 128, g_cur_y = 96;   /* pointer on the touch screen */
/* Spirit Tracks' train: the right stick (and J / L / I / K) look round, as at sea in Phantom Hourglass */
static int st_train_look(void) { return !g_game_ph && gs_mode() == GS_ADVENTURE && gs_is_train(); }
static int g_cur_visible; static u32 g_cur_seen;   /* the pad pointer hides after 3 s unused */
static int pointer_live(void) { return g_cur_visible && (u32)g_frames - g_cur_seen <= 180; }
static float pointer_maxx(void);
static int g_pad_touch, g_ptx, g_pty;

static void title_note(const char *msg, u32 ms);
/* the in-game text follows the device last used (dialogue.c): keyboard and mouse,
 * or a controller (PlayStation pads get their button symbols, Nintendo Switch pads
 * their own letters: the buttons are read by place, so Action is the bottom button,
 * labelled B there) */
#include "dialogue.h"
static int g_kbm_used;
static int pad_scheme(SDL_GameController *p) {
    if (!p) return DLG_XBOX;
    SDL_GameControllerType t = SDL_GameControllerGetType(p);
    if (t == SDL_CONTROLLER_TYPE_PS3 || t == SDL_CONTROLLER_TYPE_PS4 || t == SDL_CONTROLLER_TYPE_PS5) return DLG_PS;
    if (t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO) return DLG_NS;
#if SDL_VERSION_ATLEAST(2, 24, 0)
    if (t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT || t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT ||
        t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR) return DLG_NS;
#endif
    return DLG_XBOX;
}
/* the Nintendo layout: a Switch pad's face buttons by their letters (A, the right one, does
 * what an Xbox pad's A does). SDL reads them by place (SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS
 * "0" below), so they are swapped here, for Switch pads only, and can change at any time */
static int g_ns_layout;
static int pad_btn(SDL_GameController *p, int b) {
    if (!g_ns_layout || pad_scheme(p) != DLG_NS) return b;
    return b == PS_A ? PS_B : b == PS_B ? PS_A : b == PS_X ? PS_Y : b == PS_Y ? PS_X : b;
}
static void scheme_from_pad(SDL_GameController *p) {
    if (g_prompt_mode) { prompts_apply(); return; }
    dialogue_set_scheme(pad_scheme(p));
}
static void scheme_from_kbm(void) { g_kbm_used = 1; if (g_prompt_mode) prompts_apply(); else dialogue_set_scheme(DLG_KBM); }
static void pad_open(int idx) {
    if (!SDL_IsGameController(idx)) {
        /* a joystick SDL has no button mapping for: report it so it can be added */
        char guid[64]; SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(idx), guid, sizeof guid);
        LOG(0, "joystick without a controller mapping: %s (GUID %s)\n", SDL_JoystickNameForIndex(idx), guid);
        char m[160]; snprintf(m, sizeof m, "unsupported joystick: %s", SDL_JoystickNameForIndex(idx) ? SDL_JoystickNameForIndex(idx) : "?");
        title_note(m, 6000);
        return;
    }
    SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(idx);
    for (int i = 0; i < MAX_PADS; i++)
        if (g_pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[i])) == id) return;   /* already open */
    for (int i = 0; i < MAX_PADS; i++)
        if (!g_pads[i]) {
            g_pads[i] = SDL_GameControllerOpen(idx);
            if (g_pads[i]) {
                LOG(0, "controller connected: %s\n", SDL_GameControllerName(g_pads[i]));
                if (!g_kbm_used) scheme_from_pad(g_pads[i]);
                char m[160]; snprintf(m, sizeof m, "controller connected: %s", SDL_GameControllerName(g_pads[i]));
                title_note(m, 5000);
            }
            return;
        }
}
static void pad_close(SDL_JoystickID id) {
    for (int i = 0; i < MAX_PADS; i++)
        if (g_pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[i])) == id) {
            SDL_GameControllerClose(g_pads[i]); g_pads[i] = NULL;
            title_note("controller disconnected", 3000);
        }
}
static float axis(SDL_GameController *p, SDL_GameControllerAxis a) {
    float v = SDL_GameControllerGetAxis(p, a) / 32767.0f;
    return v < -1 ? -1 : v > 1 ? 1 : v;
}
/* radial dead zone with rescale so motion starts smoothly at the edge of it */
static void stick(SDL_GameController *p, SDL_GameControllerAxis ax, SDL_GameControllerAxis ay, float *x, float *y) {
    float sx = axis(p, ax), sy = axis(p, ay), m = sqrtf(sx * sx + sy * sy);
    const float dz = g_deadzone / 100.0f;
    if (m < dz) { *x = *y = 0; return; }
    float k = (m > 1 ? 1 : (m - dz) / (1 - dz)) / m;
    *x = sx * k; *y = sy * k;
}

/* debug: PH_VPAD="A@100-110,LX=0.8@200-300,..." drives an SDL virtual controller,
 * so the controller path can be exercised without hardware. */
static SDL_Joystick *g_vjoy;
static void vpad_init(void) {
    { const char *l = getenv("PH_NSLAYOUT"); if (l) { g_ns_layout = atoi(l); padbind_set_ns_layout(g_ns_layout); } }   /* (tests: the Switch pad layout) */
    if (!getenv("PH_VPAD")) return;
    int idx;
    unsigned vid = 0, pid = 0;   /* PH_VPAD_ID=057e:2009: a pad with those USB ids (a Switch Pro Controller), for its type */
    const char *id = getenv("PH_VPAD_ID");
    if (id && sscanf(id, "%x:%x", &vid, &pid) == 2) {
        SDL_VirtualJoystickDesc d; SDL_zero(d); d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
        d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER; d.naxes = SDL_CONTROLLER_AXIS_MAX; d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
        d.vendor_id = (Uint16)vid; d.product_id = (Uint16)pid; d.name = "virtual pad";
        idx = SDL_JoystickAttachVirtualEx(&d);
    } else idx = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    if (idx < 0) { LOG(0, "vpad: %s\n", SDL_GetError()); return; }
    g_vjoy = SDL_JoystickOpen(idx);
}
static void vpad_drive(void) {
    const char *spec = getenv("PH_VPAD");
    if (!g_vjoy || !spec) return;
    for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) SDL_JoystickSetVirtualAxis(g_vjoy, a, 0);
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) SDL_JoystickSetVirtualButton(g_vjoy, b, 0);
    char buf[1024]; snprintf(buf, sizeof buf, "%s", spec);
    for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
        char name[16]; float v = 1; long a0, a1;
        if (sscanf(t, "%15[^=@]=%f@%ld-%ld", name, &v, &a0, &a1) != 4 && sscanf(t, "%15[^@]@%ld-%ld", name, &a0, &a1) != 3) continue;
        if ((long)g_frames < a0 || (long)g_frames > a1) continue;
        SDL_GameControllerAxis ax = SDL_GameControllerGetAxisFromString(!strcmp(name, "LX") ? "leftx" : !strcmp(name, "LY") ? "lefty" :
                                    !strcmp(name, "RX") ? "rightx" : !strcmp(name, "RY") ? "righty" : !strcmp(name, "LT") ? "lefttrigger" :
                                    !strcmp(name, "RT") ? "righttrigger" : "-");
        if (ax != SDL_CONTROLLER_AXIS_INVALID) { SDL_JoystickSetVirtualAxis(g_vjoy, ax, (Sint16)(v * 32767)); continue; }
        SDL_GameControllerButton b = SDL_GameControllerGetButtonFromString(!strcmp(name, "A") ? "a" : !strcmp(name, "B") ? "b" :
                                     !strcmp(name, "X") ? "x" : !strcmp(name, "Y") ? "y" : !strcmp(name, "START") ? "start" :
                                     !strcmp(name, "LB") ? "leftshoulder" : !strcmp(name, "RB") ? "rightshoulder" : "-");
        if (b != SDL_CONTROLLER_BUTTON_INVALID) SDL_JoystickSetVirtualButton(g_vjoy, b, 1);
    }
    SDL_JoystickUpdate();
}

static void pads_poll(void) {
    vpad_drive();
    u16 keys = 0x3FF, ext = 0x7F;
    int any = 0, tap = 0, fast = 0, peek = 0, act = 0, slash = 0, spinb = 0, rollb = 0, itemb = 0, blowb = 0, lid = 0, menub = 0, menu_chord = 0, partnerb = 0;
    int trb_all[7] = {0};   /* the train's own buttons (padbind.c), from every pad */
    float wx = 0, wy = 0, camx = 0, camy = 0;
    for (int i = 0; i < MAX_PADS; i++) {
        SDL_GameController *p = g_pads[i];
        if (!p) continue;
        any = 1;
        /* the buttons as the player has them (padbind.c; defaults: the face buttons are
         * actions, assist.c; LB the item bar (DS A), Back the menu, the D-pad the DS's) */
        int held[PS_COUNT], reserved[PS_COUNT] = {0}, on[PB_COUNT];
        for (int b = 0; b < PS_GUIDE; b++) held[b] = SDL_GameControllerGetButton(p, (SDL_GameControllerButton)b);
        for (int b = PS_GUIDE + 1; b < PS_LT; b++) held[b] = SDL_GameControllerGetButton(p, (SDL_GameControllerButton)b);
        held[PS_GUIDE] = 0;
        if (pad_btn(p, PS_A) != PS_A) { int t = held[PS_A]; held[PS_A] = held[PS_B]; held[PS_B] = t; t = held[PS_X]; held[PS_X] = held[PS_Y]; held[PS_Y] = t; }
        held[PS_LT] = axis(p, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 0.5f;
        held[PS_RT] = axis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 0.5f;
        if (held[PS_BACK] && held[PS_START]) { menu_chord = 1; reserved[PS_BACK] = reserved[PS_START] = 1; }   /* Back + Start: the settings menu */
        padbind_resolve(held, reserved, on);
        int trb[7] = {0}; (void)trb;
        if (st_train_look())   /* the train's own buttons: while it is driven they do that alone */
            for (int t = PB_TR_FAST; t <= PB_TR_ROUTE; t++) if (on[t]) {
                trb[t - PB_TR_FAST] = 1; trb_all[t - PB_TR_FAST] = 1;
                for (int o = 0; o < PB_COUNT; o++)
                    if (o != t && !padbind_is_train(o) && on[o] && g_padbind[o][1] < 0 && g_padbind[o][0] == g_padbind[t][0]) on[o] = 0;
            }
        /* a message pointing at the map ("look at your map"): D-pad down shows it */
        int map_icon = single_map_icon();
        if (map_icon && on[PB_DOWN]) { peek = 1; on[PB_DOWN] = 0; }
        if (on[PB_ITEMBAR]) keys &= g_game_ph ? ~1u : ~(1u << 9);   /* PH: the item bar (DS A); ST: DS L */
        if (on[PB_START]) keys &= ~(1u << 3);
        if (on[PB_RIGHT]) keys &= ~(1u << 4);
        if (on[PB_LEFT]) keys &= ~(1u << 5);
        if (on[PB_UP]) keys &= ~(1u << 6);
        if (on[PB_DOWN]) keys &= ~(1u << 7);
        if (on[PB_TAP]) tap = 1;
        if (on[PB_MAP]) peek = 1;
        if (on[PB_ACTION]) act = 1;
        if (on[PB_SLASH]) slash = 1;
        if (on[PB_SPIN]) spinb = 1;
        if (on[PB_ROLL]) rollb = 1;
        if (on[PB_ITEM]) itemb = 1;
        if (on[PB_BLOW]) blowb = 1;
        if (on[PB_LID]) lid = 1;
        if (on[PB_MENU]) menub = 1;
        if (on[PB_FAST]) fast = 1;
        if (on[PB_PARTNER]) partnerb = 1;
        float lx, ly, rx, ry;
        stick(p, SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY, &lx, &ly);
        stick(p, SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY, &rx, &ry);
        if (lx || ly) { wx = lx; wy = ly; }
        if ((rx || ry) && assist_sea_camera()) { if (fabsf(rx) > fabsf(camx)) camx = rx; }   /* at sea: the camera */
        else if ((rx || ry) && (assist_free_camera() || assist_ship_view() || st_train_look())) {   /* on land with the free camera, or on
                                                                                         * Spirit Tracks' train: the camera, not the pointer */
            if (fabsf(rx) > fabsf(camx)) camx = rx;
            if (fabsf(ry) > fabsf(camy)) camy = ry;
        }
        else if (rx || ry) {
            /* a pointer that was hidden comes back in the middle, not where it was left */
            if (!pointer_live()) { g_cur_x = pointer_maxx() * 0.5f; g_cur_y = 96; }
            /* pointer speed: up to ~4 screen widths per second, gentle near the centre */
            float m = sqrtf(rx * rx + ry * ry), sp = 3.0f + 14.0f * m * m;
            g_cur_x += rx / m * m * sp; g_cur_y += ry / m * m * sp;
            float maxx = g_layout == LAYOUT_SINGLE && g_canvas_h ? (float)g_canvas_w * 192 / g_canvas_h - 1 : g_w_bot - 1;
            g_cur_x = g_cur_x < 0 ? 0 : g_cur_x > maxx ? maxx : g_cur_x;
            g_cur_y = g_cur_y < 0 ? 0 : g_cur_y > 191 ? 191 : g_cur_y;
            g_cur_visible = 1; g_cur_seen = (u32)g_frames;
        }
    }
    { static int was; if (menu_chord && !was) g_menu_request = 1; was = menu_chord; }
    if (!any) { g_pad_keys = 0x3FF; g_pad_ext = 0x7F; g_pad_touch = 0; g_pad_fast = 0; memset(&g_pad_assist, 0, sizeof g_pad_assist); return; }
    g_pad_keys = keys; g_pad_ext = ext; g_pad_fast = fast;
    g_pad_assist = (AssistInput){wx, wy, act, slash, rollb, spinb, itemb, blowb, menub, camx, camy, partnerb,
                                 trb_all[0], trb_all[1], trb_all[2], trb_all[3], trb_all[4], trb_all[5], trb_all[6]};
    g_pad_lid = lid;
    { static int was; if (peek != was) { single_set_peek(peek); was = peek; } }
    g_pad_touch = 0;
    {   /* the tap button only taps where the pointer is shown: pressed while it is
         * hidden (unused for 3 s), it brings the pointer back in the middle first */
        static int was_tap, armed;
        if (tap && !was_tap) {
            armed = pointer_live();
            if (!armed) { g_cur_x = pointer_maxx() * 0.5f; g_cur_y = 96; g_cur_visible = 1; g_cur_seen = (u32)g_frames; }
        }
        was_tap = tap;
        if (!armed) tap = 0;
    }
    if (tap) {                         /* pointer tap / drag */
        g_pad_touch = 1; g_pty = (int)g_cur_y; g_cur_visible = 1; g_cur_seen = (u32)g_frames;
        if (g_layout == LAYOUT_SINGLE) {
            float k = g_canvas_h / 192.0f; int tx, ty;
            if (single_touch(g_cur_x * k, g_cur_y * k, &tx, &ty)) { g_ptx = tx; g_pty = ty; } else g_pad_touch = 0;
        } else
        g_ptx = g_ext_bot > 0 ? gpu2d_wide_to_ds(gpu_a_on_top() ? 1 : 0, (int)g_cur_x, g_pty) : (int)g_cur_x;
    }   /* walking and the action buttons: assist.c, measured against Link */
}

static int pads_any_held(void) {
    for (int i = 0; i < MAX_PADS; i++) {
        SDL_GameController *p = g_pads[i];
        if (!p) continue;
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++)
            if (SDL_GameControllerGetButton(p, (SDL_GameControllerButton)b)) return 1;
        if (axis(p, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 0.3f || axis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 0.3f) return 1;
    }
    return 0;
}

/* Esc must be held to quit. Presses that coincide with a controller button are
 * ignored: those come from Steam Input's desktop layout, not the keyboard. */
static u32 g_esc_since;
static u32 g_title_reset;
/* short status messages in the window title (controller connected, hold Esc ...) */
void title_note_ext(const char *msg, unsigned ms);
static void title_note(const char *msg, u32 ms) {
    if (!g_win) return;
    char t[256]; snprintf(t, sizeof t, "%s - %s", game_title(), msg);
    SDL_SetWindowTitle(g_win, t);
    g_title_reset = SDL_GetTicks() + ms;
    if (!g_title_reset) g_title_reset = 1;
}
/* frames since the last controller button/axis event; keys Steam's desktop
 * layout emits for pad buttons are dropped while a pad is being used */
static u32 g_pad_activity_frame = 0xFFFFFFFFu;
static int steam_ghost_key(SDL_Keycode k) {
    if (g_pad_activity_frame == 0xFFFFFFFFu || (u32)g_frames - g_pad_activity_frame > 3) return 0;
    switch (k) {
    case SDLK_ESCAPE: case SDLK_RETURN: case SDLK_TAB: case SDLK_SPACE: case SDLK_BACKSPACE:
    case SDLK_LSHIFT: case SDLK_RSHIFT: case SDLK_LCTRL: case SDLK_LALT: case SDLK_LGUI:
    case SDLK_UP: case SDLK_DOWN: case SDLK_LEFT: case SDLK_RIGHT: case SDLK_PAGEUP: case SDLK_PAGEDOWN:
        return 1;
    default: return 0;
    }
}
static void esc_key(int down) {
    if (!down) { g_esc_since = 0; return; }
    if (pads_any_held()) return;
    g_esc_since = SDL_GetTicks();
    if (!g_esc_since) g_esc_since = 1;
    title_note("hold Esc to quit", 2000);
}
void title_note_ext(const char *msg, unsigned ms) { title_note(msg, ms); }
static void esc_poll(void) {
    u32 now = SDL_GetTicks();
    if (g_esc_since && pads_any_held()) g_esc_since = 0;
    if (g_esc_since && now - g_esc_since >= 1000) { g_esc_since = 0; quit_game(); }
    if (g_title_reset && (s32)(now - g_title_reset) >= 0) { SDL_SetWindowTitle(g_win, game_title()); g_title_reset = 0; }
}

static float pointer_maxx(void) { return g_layout == LAYOUT_SINGLE && g_canvas_h ? (float)g_canvas_w * 192 / g_canvas_h - 1 : g_w_bot - 1; }
static void draw_pointer(void) {
    SDL_Rect r = g_layout == LAYOUT_SINGLE ? g_rect_canvas : g_rect_bot;
    if (g_cur_visible && (u32)g_frames - g_cur_seen > 180) g_cur_visible = 0;
    if (!g_cur_visible || r.w <= 0) return;
    float uw = g_layout == LAYOUT_SINGLE && g_canvas_h ? (float)g_canvas_w * 192 / g_canvas_h : g_w_bot;
    int cx = r.x + (int)(g_cur_x * r.w / uw), cy = r.y + (int)(g_cur_y * r.h / 192);
    int s = r.w / 40 + 3;
    fill_rect(cx - s - 1, cy - 2, 2 * s + 3, 5, 0, 0, 0, 200); fill_rect(cx - 2, cy - s - 1, 5, 2 * s + 3, 0, 0, 0, 200);
    int pr = g_pad_touch ? 255 : 240, pg = g_pad_touch ? 210 : 240, pb = g_pad_touch ? 60 : 240;
    fill_rect(cx - s, cy - 1, 2 * s + 1, 3, pr, pg, pb, 255); fill_rect(cx - 1, cy - s, 3, 2 * s + 1, pr, pg, pb, 255);
}

void frontend_sdl_init(int headless) {
    g_headless = headless;
    if (headless) return;
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1");          /* Steam Controller without Steam running */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");  /* positional A/B/X/Y on Nintendo pads */
#ifdef _WIN32
    {   /* 1 ms sleeps (Windows' default is ~15.6 ms, which would make the frame
         * pacing's sleep overshoot whole frames); SDL usually does this too */
        HMODULE wm = LoadLibraryA("winmm.dll");
        typedef unsigned (__stdcall *TBP)(unsigned);
        TBP tbp = wm ? (TBP)(void *)GetProcAddress(wm, "timeBeginPeriod") : NULL;
        if (tbp) tbp(1);
    }
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER) != 0) { LOG(0, "SDL_Init: %s\n", SDL_GetError()); g_headless = 1; return; }
    int win_w = (256 + 2 * g_wide_ext) * 4, win_h = 192 * 4;
    settings_load();
    {   /* the window: as the player last left it, else 16:9 for the single-screen layout (the
         * default), at 1280 x 720 or 80% of a smaller desktop */
        int sw = setting_int("window_width", 0), sh = setting_int("window_height", 0);
        const char *lay = setting_get("layout", NULL);
        if (sw >= 320 && sh >= 240) { win_w = sw; win_h = sh; }
        else if (!lay || !strcmp(lay, "Single screen")) {
            win_w = 1280; win_h = 720;
            SDL_DisplayMode dm;
            if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0 && (dm.w * 9 < win_w * 10 || dm.h * 9 < win_h * 10)) {
                win_w = dm.w * 8 / 10; win_h = win_w * 9 / 16;
                if (win_h > dm.h * 8 / 10) { win_h = dm.h * 8 / 10; win_w = win_h * 16 / 9; }
            }
        }
    }
    { const char *e = getenv("PH_WINSIZE"); int a, b; if (e && sscanf(e, "%dx%d", &a, &b) == 2 && a >= 256 && b >= 192) { win_w = a; win_h = b; } }   /* (tests) */
    /* the window: drawn with OpenGL when the card has 3.3 (and the setting allows),
     * else through SDL's renderer */
    extern int g_control;
    settings_load();
    g_present_gpu = setting_int("picture_shown_by_gpu", 1);
    int want_gl = (g_control ? 1 : g_present_gpu) && !(getenv("PH_GLSHOW") && atoi(getenv("PH_GLSHOW")) == 0);
    const u32 wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (want_gl) {
        g_win = SDL_CreateWindow(game_title(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, win_w, win_h, wflags | SDL_WINDOW_OPENGL);
        if (g_win && glshow_start(g_win)) g_gls = 1;
        else {
            LOG(0, "[show] not drawn with OpenGL (%s): using SDL's renderer\n", g_win ? glshow_error() : SDL_GetError());
            if (g_win) SDL_DestroyWindow(g_win);
            g_win = NULL;
        }
    }
    if (!g_win) g_win = SDL_CreateWindow(game_title(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, win_w, win_h, wflags);
    if (!g_win) { LOG(0, "SDL_CreateWindow: %s\n", SDL_GetError()); g_headless = 1; return; }
    if (!g_gls) {
        g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED);
        if (!g_ren) g_ren = SDL_CreateRenderer(g_win, -1, 0);
        if (!g_ren) { LOG(0, "SDL_CreateRenderer: %s\n", SDL_GetError()); g_headless = 1; return; }
        SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
        /* premultiplied "over" for the port's overlay: then the main picture can be a layer of its own */
        g_premult = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                                               SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
        SDL_Texture *probe = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 8, 8);
        g_premult_ok = probe && SDL_SetTextureBlendMode(probe, g_premult) == 0;
        if (probe) SDL_DestroyTexture(probe);
    }
    { extern int g_split_ok; g_split_ok = (g_gls || g_premult_ok) && !getenv("PH_NOSPLIT"); }
    tex_size(T_TOP, 512, 192); tex_size(T_BOT, 512, 192);
    audio_init();
    vpad_init();
    for (int i = 0; i < SDL_NumJoysticks(); i++) pad_open(i);
    g_next_tick = SDL_GetPerformanceCounter();
    const char *l = getenv("PH_LAYOUT");
    if (l) g_layout = atoi(l) % 4;
    g_layout = layout_for_game(g_layout);
    g_single = g_layout == LAYOUT_SINGLE;
    settings_apply();
    { void update_startup(void); update_startup(); }   /* (both games: was Phantom Hourglass only, so Spirit Tracks never looked for updates at start) */
}

static SDL_Rect fit(int x, int y, int w, int h, int sw, int sh) {
    double s = (double)w / sw < (double)h / sh ? (double)w / sw : (double)h / sh;
    int rw = (int)(sw * s), rh = (int)(sh * s);
    SDL_Rect r = {x + (w - rw) / 2, y + (h - rh) / 2, rw, rh};
    return r;
}

static void layout(int ww, int wh) {
    int wt = g_w_top, wb = g_w_bot, wmax = wt > wb ? wt : wb;
    switch (g_layout) {
    case 0: {   /* focus + picture-in-picture */
        int wf = g_focus == 1 ? wb : wt, wp = g_focus == 1 ? wt : wb;
        SDL_Rect main = fit(0, 0, ww, wh, wf, 192);
        int ph = main.h / 3, pw = ph * wp / 192, m = main.w / 64;
        SDL_Rect pip = {main.x + m, main.y + m, pw, ph};
        if (g_pip_corner == 1 || g_pip_corner == 2) pip.x = main.x + main.w - pw - m;
        if (g_pip_corner >= 2) pip.y = main.y + main.h - ph - m;
        if (g_focus == 1) { g_rect_bot = main; g_rect_top = g_pip ? pip : (SDL_Rect){0, 0, 0, 0}; }
        else { g_rect_top = main; g_rect_bot = g_pip ? pip : (SDL_Rect){0, 0, 0, 0}; }
        break;
    }
    case 1: {
        SDL_Rect all = fit(0, 0, ww, wh, wmax, 192 * 2);
        int h = all.h / 2, tw = all.w * wt / wmax, bw = all.w * wb / wmax;
        g_rect_top = (SDL_Rect){all.x + (all.w - tw) / 2, all.y, tw, h};
        g_rect_bot = (SDL_Rect){all.x + (all.w - bw) / 2, all.y + h, bw, h};
        break;
    }
    default: {
        SDL_Rect all = fit(0, 0, ww, wh, wt + wb, 192);
        int tw = all.w * wt / (wt + wb);
        g_rect_top = (SDL_Rect){all.x, all.y, tw, all.h};
        g_rect_bot = (SDL_Rect){all.x + tw, all.y, all.w - tw, all.h};
        break;
    }
    }
}

/* save states (state.c) */
void state_request(int op, int k); int state_slot(void); void state_set_slot(int k); int state_info(int k, char *buf, int n);
void single_toast(const char *msg);
static void state_slot_toast(void) {
    char info[48], msg[96]; int k = state_slot();
    if (state_info(k, info, sizeof info)) snprintf(msg, sizeof msg, "State slot %d: saved %s", k + 1, info);
    else snprintf(msg, sizeof msg, "State slot %d: empty", k + 1);
    single_toast(msg);
}
static void settings_apply(void);
void frontend_state_loaded(int slot) {
    { void clips_any_load(int); clips_any_load(slot); }   /* (another moment loaded: a clip in progress ends; a replay's own start doesn't) */
    /* the settings live partly in the game's half of memory (text speed, sailing
     * speed, 3D resolution ...): a loaded state brought back the old values */
    if (!g_headless) settings_apply();
    char msg[64]; snprintf(msg, sizeof msg, "State %d loaded", slot + 1);
    if (slot != 11) single_toast(msg);   /* (11: a clip's start, or the player's moment after a replay; clips.c says what happened) */
    if (g_audio) SDL_ClearQueuedAudio(g_audio);
    g_next_tick = SDL_GetPerformanceCounter();
}

static void set_action(int act, int down) {
    int bit = -1, ext = -1;
    switch (act) {
    case KB_DSA: bit = 0; break;
    case KB_DSB: bit = 1; break;
    case KB_SELECT: bit = 2; break;
    case KB_START: bit = 3; break;
    case KB_RIGHT: bit = 4; if (down) g_kb_arrows |= 1; else g_kb_arrows &= ~1; break;
    case KB_LEFT: bit = 5; if (down) g_kb_arrows |= 2; else g_kb_arrows &= ~2; break;
    case KB_UP: bit = 6; if (down) g_kb_arrows |= 4; else g_kb_arrows &= ~4; break;
    case KB_DOWN: bit = 7; if (down) g_kb_arrows |= 8; else g_kb_arrows &= ~8; break;
    /* pointer-free actions (assist.c) */
    case KB_ACTION: g_kb_assist.action = down; return;
    case KB_ROLL: g_kb_assist.roll = down; return;
    case KB_SLASH: g_kb_assist.slash = down; return;
    case KB_SPIN: g_kb_assist.spin = down; return;
    case KB_ITEM: g_kb_assist.item = down; return;
    case KB_BLOW: g_kb_assist.blow = down; return;
    case KB_MENU: if (g_layout == LAYOUT_SINGLE) g_kb_assist.menu = down; return;
    case KB_PARTNER: g_kb_assist.partner = down; return;
    case KB_TR_FAST: g_kb_assist.tr_fast = down; return;
    case KB_TR_SLOW: g_kb_assist.tr_slow = down; return;
    case KB_TR_LEFT: g_kb_assist.tr_left = down; return;
    case KB_TR_RIGHT: g_kb_assist.tr_right = down; return;
    case KB_TR_WHISTLE: g_kb_assist.tr_whistle = down; return;
    case KB_TR_CANNON: g_kb_assist.tr_cannon = down; return;
    case KB_TR_ROUTE: g_kb_assist.tr_route = down; return;
    case KB_DSR: bit = 8; break;
    case KB_DSL: bit = 9; break;
    case KB_DSX: ext = 0; break;
    case KB_DSY: ext = 1; break;
    case KB_LID: g_kb_fold = down; return;
    case KB_FAST: g_fast = down; return;
    case KB_MAP: single_set_peek(down); return;   /* map peek while held */
    case KB_CAML: if (down) g_kb_cam |= 1; else g_kb_cam &= ~1; return;
    case KB_CAMR: if (down) g_kb_cam |= 2; else g_kb_cam &= ~2; return;
    case KB_CAMU: if (down) g_kb_cam |= 4; else g_kb_cam &= ~4; return;
    case KB_CAMD: if (down) g_kb_cam |= 8; else g_kb_cam &= ~8; return;
    default: return;
    }
    if (bit >= 0) { if (down) g_host_keys &= ~(1u << bit); else g_host_keys |= 1u << bit; }
    if (ext >= 0) { if (down) g_host_ext &= ~(1u << ext); else g_host_ext |= 1u << ext; }
}
/* the volume while playing: - and = (and the keypad's - / +) step it by 5%, F9 mutes;
 * a slider shows it for a moment (single screen; a title-bar message in the other layouts) */
static void settings_store(void);
void single_volume_show(int vol, int muted);
static int is_volume_key(SDL_Keycode k) {
    return k == SDLK_MINUS || k == SDLK_KP_MINUS || k == SDLK_EQUALS || k == SDLK_PLUS || k == SDLK_KP_PLUS;
}
static int key_taken(SDL_Keycode k) {   /* the player gave this key to an action */
    for (int a = 0; a < KB_COUNT; a++) if (g_keybind[a][0] == (int)k || g_keybind[a][1] == (int)k) return 1;
    return 0;
}
static void volume_show(void) {
    single_volume_show(g_volume, g_mute);
    if (g_layout != LAYOUT_SINGLE) { char t[32]; snprintf(t, sizeof t, g_mute ? "Sound muted" : "Volume %d%%", g_volume); single_toast(t); }
}
static void volume_step(int d) {
    if (d > 0) g_mute = 0;
    g_volume = g_volume + d < 0 ? 0 : g_volume + d > 100 ? 100 : g_volume + d;
    volume_show();
}
/* the harness's "hostkey": a key event as the keyboard would send it */
void frontend_push_key(const char *name, int down) {
    SDL_Event e; memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP; e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.sym = SDL_GetKeyFromName(name); e.key.keysym.scancode = SDL_GetScancodeFromKey(e.key.keysym.sym);
    SDL_PushEvent(&e);
}
static void set_key(SDL_Keycode k, int down) {
    if (is_volume_key(k) && !key_taken(k)) {
        if (down) volume_step(k == SDLK_MINUS || k == SDLK_KP_MINUS ? -5 : 5);
        else settings_store();   /* (kept for next time once the key is let go) */
        return;
    }
    switch (k) {   /* fixed keys */
    case SDLK_F9: if (down) { g_mute ^= 1; volume_show(); } else settings_store(); return;
    /* save states (this session): F5 save, F8 load, F6 / F7 choose the slot */
    case SDLK_F5: if (down) state_request(1, state_slot()); return;
    case SDLK_F8: if (down) state_request(2, state_slot()); return;
    case SDLK_F6: case SDLK_F7: if (down) { state_set_slot(state_slot() + (k == SDLK_F7 ? 1 : -1)); state_slot_toast(); } return;
    default: break;
    }
    /* the train's own keys (Spirit Tracks): while the train is driven a key bound to one of them does that and nothing
     * else; elsewhere it does its on-foot job. Let go: everything it was bound to lets go. */
    int train_key = 0;
    if (down && st_train_look())
        for (int a = 0; a < KB_COUNT; a++)
            if (keybind_is_train(a) && (g_keybind[a][0] == (int)k || g_keybind[a][1] == (int)k)) train_key = 1;
    for (int a = 0; a < KB_COUNT; a++)   /* the player's keys (keybind.c) */
        if ((g_keybind[a][0] == (int)k || g_keybind[a][1] == (int)k) && (!down || keybind_is_train(a) == train_key)) set_action(a, down);
}

static void mouse_to_touch(int mx, int my, int down) {
    if (g_layout == LAYOUT_SINGLE) {
        SDL_Rect r = g_rect_canvas;
        int tx, ty;
        float cx = (float)(mx - r.x) * g_canvas_w / (r.w ? r.w : 1), cy = (float)(my - r.y) * g_canvas_h / (r.h ? r.h : 1);
        int ok = single_touch(cx, cy, &tx, &ty);
        if (down == 1 && ok) g_mouse_touch = 1;
        else if (!down) { g_mouse_touch = 0; return; }
        if (g_mouse_touch && ok) { g_mtx = tx < 0 ? 0 : tx > 255 ? 255 : tx; g_mty = ty < 0 ? 0 : ty > 191 ? 191 : ty; }
        return;
    }
    SDL_Rect r = g_rect_bot;
    /* the picture may be wider than the DS screen: touches in the extension clamp to
     * the nearest DS column, so walking toward the edge still works */
    int X = (mx - r.x) * g_w_bot / (r.w ? r.w : 1), ty = (my - r.y) * 192 / (r.h ? r.h : 1);
    int tx = g_ext_bot > 0 ? gpu2d_wide_to_ds(gpu_a_on_top() ? 1 : 0, X, ty) : X;
    if (down == 1 && r.w > 0 && mx >= r.x && my >= r.y && mx < r.x + r.w && my < r.y + r.h) g_mouse_touch = 1;
    else if (!down) { g_mouse_touch = 0; return; }
    if (g_mouse_touch) {
        g_mtx = tx < 0 ? 0 : tx > 255 ? 255 : tx;
        g_mty = ty < 0 ? 0 : ty > 191 ? 191 : ty;
    }
}

/* Rumble (Settings > Controls, off by default): the controller shakes when Link is
 * hurt (harder for more damage, long when he falls) and, in Phantom Hourglass, when the
 * ship's cannon fires. */
int g_rumble;
static void rumble_frame(void) {
    extern int g_assist_rumble;
    int pulse = g_assist_rumble; g_assist_rumble = 0;
    static int last_hp = -1;
    int lo = 0, hi = 0, ms = 0;
    u32 pm = rd32(0x027E0FBC);
    if (g_game_ph && rd32(0x027E0618) == 2 && pm >= 0x02000000u && pm < 0x02400000u) {
        int hp = (int)rd16(pm + 2), mhp = (int)rd16(pm);
        if (last_hp >= 0 && hp < last_hp && mhp > 0 && mhp <= 80) {
            int d = last_hp - hp;   /* quarter hearts */
            lo = d >= 8 ? 0xC000 : d >= 4 ? 0x9000 : 0x6000; hi = lo / 2; ms = hp == 0 ? 600 : 160 + 30 * (d > 8 ? 8 : d);
        }
        last_hp = hp;
    } else if (!g_game_ph && gs_mode() == GS_ADVENTURE && (pm = rd32(0x027E0CE0)) >= 0x02000000u && pm < 0x02400000u) {
        /* Spirit Tracks: the hearts are UnkStruct_027e0ce0 +0 (now) and +1 (most), in quarters; the train's
         * hits come off the same hearts */
        int hp = (int)rd8(pm), mhp = (int)rd8(pm + 1);
        if (last_hp >= 0 && hp < last_hp && mhp > 0 && mhp <= 80) {
            int d = last_hp - hp;
            lo = d >= 8 ? 0xC000 : d >= 4 ? 0x9000 : 0x6000; hi = lo / 2; ms = hp == 0 ? 600 : 160 + 30 * (d > 8 ? 8 : d);
        }
        last_hp = mhp > 0 && mhp <= 80 ? hp : -1;
    } else last_hp = -1;
    if (pulse && !ms) { lo = pulse * 0xFFFF / 100; hi = lo; ms = 120; }
    if (!ms || !g_rumble || g_headless) return;
    for (int i = 0; i < MAX_PADS; i++)
        if (g_pads[i]) SDL_GameControllerRumble(g_pads[i], (Uint16)lo, (Uint16)hi, (Uint32)ms);
}

/* Applies host input on top of any scripted input. */
static void frontend_input_live(u16 *keys, u16 *ext, int *touch, int *tx, int *ty);
static void clip_replay_keys(u16 keys);
void frontend_input(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    void clips_frame(u16 *, u16 *, int *, int *, int *);
    frontend_input_live(keys, ext, touch, tx, ty);
    if (clips_replaying()) clip_replay_keys(*keys);   /* (the player's keys steer the replay: Start pause, R step, Select stop) */
    clips_frame(keys, ext, touch, tx, ty);   /* (a clip records this frame's input here, or a replay puts the recording's in) */
}
/* A clip's replay (clips.c): the player's keys steer it, not the game (the recording's go to the game).
 * Start pauses / plays, R steps one frame while paused, Select stops. Paused, the frame loop waits here and the
 * picture is drawn again (the in-between pictures' way: interp3d.c draws the newest 3D again, gpu2d's last 2D goes
 * over it), so the window stays alive. */
static void clip_pause_loop(void) {
    extern int g_frame_rate; int fr = g_frame_rate; if (!fr) g_frame_rate = 1;   /* (gpu2d_hd_gl_sub draws only with it) */
    int gpu2d_hd_gl_sub(double frac);
    void single_toast(const char *msg); single_toast("Paused: Start plays, R / . a frame on, L / , a frame back, [ ] a second; Select stops");
    static long maxms = -1; if (maxms < 0) { const char *e = getenv("PH_CLIPPAUSEMS"); maxms = e ? atol(e) : 0; }   /* (tests: a pause ends by itself) */
    u32 t_paused = SDL_GetTicks();
    LOG(0, "clips: paused at clip frame %u\n", clips_frame_now());
    while (clips_paused() && clips_replaying()) {
        if (maxms > 0 && (long)(SDL_GetTicks() - t_paused) > maxms) { clips_set_paused(0); break; }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) { settings_store(); quit_game(); }
            int play = 0, step = 0, stop = 0;
            if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                SDL_Keycode k = ev.key.keysym.sym;
                if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) play = 1;
                else if (k == SDLK_PERIOD || k == SDLK_r) step = 1;
                else if (k == SDLK_COMMA) { clips_seek((long)clips_frame_now() - 1); }        /* a frame back */
                else if (k == SDLK_LEFTBRACKET) { clips_seek((long)clips_frame_now() - 60); }  /* a second back */
                else if (k == SDLK_RIGHTBRACKET) { clips_seek((long)clips_frame_now() + 60); } /* a second on */
                else if (k == SDLK_BACKSPACE || k == SDLK_ESCAPE) stop = 1;
            }
            if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_START) play = 1;
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) step = 1;
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) clips_seek((long)clips_frame_now() - 1);
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT) clips_seek((long)clips_frame_now() - 60);
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) clips_seek((long)clips_frame_now() + 60);
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) stop = 1;
            }
            if (play) clips_set_paused(0);
            if (step) clips_step();
            if (stop) clips_stop();
        }
        pads_poll();
        if (g_sub.ok && g_gls && gpu2d_hd_gl_sub(0.5)) {
            frame_clear(g_sub.ww, g_sub.wh);
            glshow_hd_draw(g_sub.dx, g_sub.dy, g_sub.dw, g_sub.dh, g_sub.smooth);
            tex_draw(T_CANVAS, 0, 0, (float)g_sub.cw, (float)g_sub.ch, (float)g_sub.rc.x, (float)g_sub.rc.y, (float)g_sub.rc.w, (float)g_sub.rc.h, g_sub.split ? 2 : 0, 255, 1);
            frame_show();
        }
        SDL_Delay(15);
    }
    g_frame_rate = fr;
}
static void clip_replay_keys(u16 keys) {
    static u16 was = 0x3FF;
    u16 down = (u16)(was & ~keys); was = keys;   /* (DS keys: 0 = held) */
    if (clips_step_done()) clips_set_paused(1);
    { int clips_export_on(void); if (clips_export_on()) { if (down & 0x4) clips_stop(); return; } }   /* (an export runs through: only Select stops it) */
    if (down & 0x8) clips_set_paused(!clips_paused());   /* Start */
    else if (down & 0x4) { clips_stop(); return; }       /* Select */
    if (clips_paused()) clip_pause_loop();
}
static void frontend_input_live(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    rumble_frame();
    if (g_headless) return;
    if (getenv("PH_TOUCHLOG") && (g_mouse_touch || g_pad_touch)) LOG(0, "f%llu touch %d,%d\n", (unsigned long long)g_frames, g_pad_touch ? g_ptx : g_mtx, g_pad_touch ? g_pty : g_mty);
    *keys &= g_host_keys;
    *ext &= g_host_ext;
    *keys &= g_pad_keys;
    *ext &= g_pad_ext;
    *keys &= (u16)~single_hud_keys();   /* the HUD's Map button */
    /* in play, Z (DS B) also opens the map the way D-pad down does: at sea B doesn't */
    if (g_game_ph && rd32(0x027E0618) == 2 && !(g_host_keys & 2)) *keys &= (u16)~0x80;
    {   /* pointer-free input: in the field the arrow keys walk instead of being the D-pad */
        int field = g_game_ph ? rd32(0x027E0618) == 2 && rd8(0x027E0C68 + 4) == 0
                              : gs_mode() == GS_ADVENTURE && gs_ui_mode() == 1 && !gs_ui_changing() && !gs_is_train() && !assist_nav_active();
        AssistInput a = g_pad_assist;
        float kx = ((g_kb_arrows & 1) ? 1.0f : 0.0f) - ((g_kb_arrows & 2) ? 1.0f : 0.0f);
        float ky = ((g_kb_arrows & 8) ? 1.0f : 0.0f) - ((g_kb_arrows & 4) ? 1.0f : 0.0f);
        if (field && (kx || ky)) {
            float m = sqrtf(kx * kx + ky * ky);
            a.walk_x = kx / m; a.walk_y = ky / m;
            *keys |= 0xF0;   /* not the D-pad */
        }
        a.action |= g_kb_assist.action; a.slash |= g_kb_assist.slash; a.roll |= g_kb_assist.roll;
        a.spin |= g_kb_assist.spin; a.item |= g_kb_assist.item; a.blow |= g_kb_assist.blow; a.menu |= g_kb_assist.menu;
        a.partner |= g_kb_assist.partner;
        a.tr_fast |= g_kb_assist.tr_fast; a.tr_slow |= g_kb_assist.tr_slow; a.tr_left |= g_kb_assist.tr_left; a.tr_right |= g_kb_assist.tr_right;
        a.tr_whistle |= g_kb_assist.tr_whistle; a.tr_cannon |= g_kb_assist.tr_cannon; a.tr_route |= g_kb_assist.tr_route;
        if ((assist_free_camera() || assist_ship_view() || st_train_look()) && g_kb_cam) {   /* the free camera: J / L round, I / K lower-closer / higher-farther */
            a.cam_x = ((g_kb_cam & 2) ? 1.0f : 0.0f) - ((g_kb_cam & 1) ? 1.0f : 0.0f);
            a.cam_y = ((g_kb_cam & 8) ? 1.0f : 0.0f) - ((g_kb_cam & 4) ? 1.0f : 0.0f);
        }
        if (assist_sea_camera()) {   /* at sea Q / W turn the camera (they are DS L / R elsewhere) */
            int q = !(g_host_keys & (1u << 9)), w = !(g_host_keys & (1u << 8));
            if (q != w) a.cam_x = q ? -1.0f : 1.0f;
            *keys |= 0x300;
        }
        { extern int g_control; extern AssistInput g_ctl_assist;   /* the harness's, with a window */
          if (g_control) { const AssistInput *c = &g_ctl_assist;
              if (c->walk_x || c->walk_y) { a.walk_x = c->walk_x; a.walk_y = c->walk_y; }
              if (c->cam_x) a.cam_x = c->cam_x;
              if (c->cam_y) a.cam_y = c->cam_y;
              a.action |= c->action; a.slash |= c->slash; a.roll |= c->roll; a.spin |= c->spin; a.item |= c->item; a.blow |= c->blow; a.menu |= c->menu; a.partner |= c->partner;
              a.aim |= c->aim; } }
        {   /* at sea with Cannon aim on "Hold LB": the item bar button (LB; the DS A key) held is the crosshair, not the
             * DS's A (assist.c sea_frame) */
            extern int g_sea_aim_mode;
            if (g_game_ph && g_sea_aim_mode && assist_sea_camera()) {
                if (!(g_host_keys & 1) || !(g_pad_keys & 1)) a.aim = 1;
                if (a.aim) *keys |= 1;
            }
        }
        g_assist = a;
        g_fold = g_kb_fold || g_pad_lid;
        if (!g_game_ph && a.item && !gs_is_train()) *keys &= (u16)~(1u << 8);   /* Spirit Tracks: the item button is the DS's R (on the train: Route)
                                                              * (the rest are touches, assist_st.c) */
    }
    if (g_mouse_touch) { *touch = 1; *tx = g_mtx; *ty = g_mty; }
    else if (g_pad_touch) { *touch = 1; *tx = g_ptx; *ty = g_pty; }
    {   /* input-log.txt (next to the save): the first DS button presses of each run, with where
         * they came from, to see what reaches the game when a button seems to do nothing */
        static u16 was_k = 0x3FF, was_e = 0x7F; static int lines; static FILE *f; static int opened;
        u16 dn = (u16)(was_k & ~*keys & 0x3FF), dne = (u16)(was_e & ~*ext & 3);
        if ((dn || dne) && lines < 60 && !getenv("PH_NOINPUTLOG")) {
            if (!opened) { opened = 1; char path[1100]; snprintf(path, sizeof path, "%sinput-log.txt", save_dir()); f = fopen(path, "a");
                           if (f) { time_t t = time(NULL); char st[32]; strftime(st, sizeof st, "%Y-%m-%d %H:%M:%S", localtime(&t)); fprintf(f, "== %s\n", st); } }
            if (f) {
                static const char *nm[10] = {"A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L"};
                char where[96]; game_where(where, sizeof where);
                fprintf(f, "frame %-7llu %-40s", (unsigned long long)g_frames, where);
                for (int b = 0; b < 10; b++) if (dn & (1u << b)) fprintf(f, " %s", nm[b]);
                if (dne & 1) fprintf(f, " X");
                if (dne & 2) fprintf(f, " Y");
                const AssistInput *pa = &g_pad_assist, *ka = &g_kb_assist;
                int from_kb = (g_host_keys & 0x3FF) != 0x3FF || (g_host_ext & 3) != 3 || ka->action || ka->roll || ka->slash || ka->spin || ka->item || ka->menu;
                int from_pad = (g_pad_keys & 0x3FF) != 0x3FF || (g_pad_ext & 3) != 3 || pa->action || pa->roll || pa->slash || pa->spin || pa->item || pa->menu;
                fprintf(f, "  (from %s%s%s)\n", from_kb ? "keyboard" : "", from_kb && from_pad ? " + " : "", from_pad ? "pad" : from_kb ? "" : "script");
                fflush(f); lines++;
            }
        }
        was_k = *keys; was_e = *ext;
    }
    {   /* pointer-log.txt (next to the save): each time the mouse or the pad pointer
         * touches, where in the game and what layout was on screen. The places where
         * a player still reaches for the pointer are the controls left to replace. */
        static int was; int now = g_mouse_touch || g_pad_touch;
        if (now && !was && !getenv("PH_NOPOINTERLOG")) {
            char path[1100], where[96]; game_where(where, sizeof where);
            snprintf(path, sizeof path, "%spointer-log.txt", save_dir());
            FILE *f = fopen(path, "a");
            if (f) {
                time_t t = time(NULL); char stamp[32]; strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", localtime(&t));
                const char *single_context(void);
                fprintf(f, "%s  %-40s layout %-12s %s at %d,%d (frame %llu)\n", stamp, where, g_layout == LAYOUT_SINGLE ? single_context() : "dual",
                        g_mouse_touch ? "mouse" : "pad pointer", g_mouse_touch ? g_mtx : g_ptx, g_mouse_touch ? g_mty : g_pty, (unsigned long long)g_frames);
                fclose(f);
            }
        }
        was = now;
    }
}

double host_seconds(void);
#include "frontend_menu.inc"

/* F12: the picture as shown, to screenshots/ next to the program */
static void take_screenshot(void) {
    int w = 0, h = 0; const u32 *px = g_layout == LAYOUT_SINGLE ? single_canvas(&w, &h) : NULL;
    u32 *tmp = NULL;
    if (!px) {
        tmp = malloc(256 * 384 * 4);
        if (!tmp) return;
        memcpy(tmp, g_screen[0], 256 * 192 * 4); memcpy(tmp + 256 * 192, g_screen[1], 256 * 192 * 4);
        px = tmp; w = 256; h = 384;
    }
    char dir[1100], path[1200], msg[160];
    snprintf(dir, sizeof dir, "%sscreenshots", exe_dir());
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
    time_t t = time(NULL); struct tm *tm = localtime(&t);
    char name[64];
    for (int i = 1; i < 100; i++) {
        snprintf(name, sizeof name, "%s-%04d%02d%02d-%02d%02d%02d%s%.0d.png", g_game_ph ? "ph" : "st", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                 tm->tm_hour, tm->tm_min, tm->tm_sec, i > 1 ? "-" : "", i > 1 ? i : 0);
        snprintf(path, sizeof path, "%s/%s", dir, name);
        FILE *f = fopen(path, "rb"); if (!f) break; fclose(f);
    }
    int write_png(const char *p, const u32 *argb, int w, int h);
    if (write_png(path, px, w, h) == 0) snprintf(msg, sizeof msg, "Screenshot saved: screenshots/%s", name);
    else snprintf(msg, sizeof msg, "Couldn't write the screenshot");
    single_toast(msg);
    free(tmp);
}

/* debug: PH_SUBSHOT=DIR,FRAME writes the pictures of frames FRAME..FRAME+5 (PH_SUBSHOTN: how
 * many frames; 0: the frame's own, then the ones in between) */
static void subshot(int k) {
    static int on = -1; static char dir[256]; static long at, cnt = 6;
    if (on < 0) { const char *e = getenv("PH_SUBSHOT"); on = 0; if (e) { const char *c = strrchr(e, ','); if (c) { snprintf(dir, sizeof dir, "%.*s", (int)(c - e), e); at = atol(c + 1); on = 1; const char *n = getenv("PH_SUBSHOTN"); if (n) cnt = atol(n); } } }
    if (!on || (long)g_frames < at || (long)g_frames >= at + cnt) return;
    int ow, oh; out_size(&ow, &oh);
    int write_png(const char *path, const u32 *argb, int w, int h);
    u32 *buf = malloc((size_t)ow * oh * 4); char fn[400];
    snprintf(fn, sizeof fn, "%s/sub_%06llu_%d.png", dir, (unsigned long long)g_frames, k);
    if (buf && frame_read(buf, ow, oh)) write_png(fn, buf, ow, oh);
    free(buf);
}

static double g_t_enter;   /* (this frame: when the window's part began) */
/* The program's CPU time and page faults so far, for the slow-frame line: a stall with little CPU time was a wait
 * (the disk, another program holding a file, a lock), one with the CPU busy was work; many page faults mean the
 * program's own code or data being read in from disk. (No new imports: GetProcessTimes is already linked, the page
 * faults come by GetProcAddress; on Linux clock_gettime and /proc/self/stat.) */
static double cpu_seconds(void) {
#ifdef _WIN32
    FILETIME c0, e0, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c0, &e0, &k, &u)) return 0;
    return ((double)(((unsigned long long)k.dwHighDateTime << 32) | k.dwLowDateTime) + (double)(((unsigned long long)u.dwHighDateTime << 32) | u.dwLowDateTime)) * 1e-7;
#else
    struct timespec t; if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t)) return 0;
    return t.tv_sec + t.tv_nsec * 1e-9;
#endif
}
static long page_faults(void) {
#ifdef _WIN32
    typedef struct { DWORD cb, PageFaultCount; SIZE_T a[8]; } Pmc;
    typedef BOOL (WINAPI *Fn)(HANDLE, Pmc *, DWORD);
    static Fn fn; static int tried;
    if (!tried) { tried = 1; HMODULE k = GetModuleHandleA("kernel32.dll"); if (k) fn = (Fn)(void *)GetProcAddress(k, "K32GetProcessMemoryInfo"); }
    Pmc m; memset(&m, 0, sizeof m); m.cb = sizeof m;
    return fn && fn(GetCurrentProcess(), &m, sizeof m) ? (long)m.PageFaultCount : -1;
#else
    FILE *f = fopen("/proc/self/stat", "r"); if (!f) return -1;
    char b[1024]; size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0;
    char *p = strrchr(b, ')'); if (!p) return -1;
    long v[10] = {0}; char st; if (sscanf(p + 2, "%c %ld %ld %ld %ld %ld %lu %ld %ld %ld", &st, &v[0], &v[1], &v[2], &v[3], &v[4], (unsigned long *)&v[5], &v[6], &v[7], &v[8]) < 10) return -1;
    return v[8];   /* (majflt: read from disk) */
#endif
}
void frontend_frame(void) {
    { void clips_frame_start(void); clips_frame_start(); }   /* (a clip's start is saved, or a replay's lands, where save states are: right after the frame loop's state_service) */
    if (g_headless) return;
    g_t_enter = host_seconds();
    {   /* a new version found by the check at start: say so once */
        static int told; int update_state(void); const char *update_status(void); void single_toast_long(const char *msg);
        if (!told && update_state() == 3) { told = 1; char m[96]; snprintf(m, sizeof m, "%s is out: Esc > Game > Updates", update_status() + 8); single_toast_long(m); }
    }
    {   /* F10: frames per second, measured over half a second */
        static double t0; static int n; double now = host_seconds();
        void single_set_fps(float fps);
        if (!t0) t0 = now;
        if (++n, now - t0 >= 0.5) { single_set_fps(g_show_fps ? (float)(n / (now - t0)) : 0); n = 0; t0 = now; }
        if (!g_show_fps) single_set_fps(0);
    }
    SDL_Event ev;
    SDL_Keycode keys_down[32]; int nkeys = 0;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_QUIT: quit_game(); break;
        case SDL_WINDOWEVENT:
            if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) g_focus_lost = 1;
            else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) g_focus_lost = 0;
            break;
        case SDL_CONTROLLERAXISMOTION:
            if (ev.caxis.value > 12000 || ev.caxis.value < -12000) {
                g_pad_activity_frame = (u32)g_frames;
                if (SDL_ShowCursor(SDL_QUERY)) SDL_ShowCursor(SDL_DISABLE);
                scheme_from_pad(SDL_GameControllerFromInstanceID(ev.caxis.which));
            }
            break;
        case SDL_CONTROLLERBUTTONUP: g_pad_activity_frame = (u32)g_frames; break;
        case SDL_KEYDOWN:
            if (ev.key.repeat && !(is_volume_key(ev.key.keysym.sym) && !key_taken(ev.key.keysym.sym))) break;   /* (held volume keys repeat) */
            if (nkeys < 32) keys_down[nkeys++] = ev.key.keysym.sym == SDLK_F12 && (ev.key.keysym.mod & KMOD_CTRL) ? (SDL_Keycode)0x7FF12 : ev.key.keysym.sym;   /* (Ctrl+F12: a clip) */
            break;
        case SDL_TEXTINPUT:   /* the name keyboard: typed characters */
            if (assist_name_entry()) for (const char *q = ev.text.text; *q; q++) if ((unsigned char)*q >= 32 && (unsigned char)*q < 127) assist_type(*q);
            break;
        case SDL_KEYUP:
            if (ev.key.keysym.sym == SDLK_ESCAPE) esc_key(0);
            else set_key(ev.key.keysym.sym, 0);
            break;
        case SDL_CONTROLLERDEVICEADDED: pad_open(ev.cdevice.which); break;
        case SDL_CONTROLLERDEVICEREMOVED: pad_close(ev.cdevice.which); break;
        case SDL_CONTROLLERBUTTONDOWN:
            g_pad_activity_frame = (u32)g_frames;
            if (SDL_ShowCursor(SDL_QUERY)) SDL_ShowCursor(SDL_DISABLE);   /* the mouse cursor isn't in the way */
            scheme_from_pad(SDL_GameControllerFromInstanceID(ev.cbutton.which));
            if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE) g_menu_request = 1;
            break;
        case SDL_MOUSEBUTTONDOWN:
            g_cur_visible = 0;
            scheme_from_kbm();
            if (ev.button.button == SDL_BUTTON_LEFT) {
                if (g_layout == LAYOUT_SINGLE) {   /* the port's own HUD buttons first */
                    SDL_Rect r = g_rect_canvas;
                    float cx = (float)(ev.button.x - r.x) * g_canvas_w / (r.w ? r.w : 1), cy = (float)(ev.button.y - r.y) * g_canvas_h / (r.h ? r.h : 1);
                    if (single_click(cx, cy)) break;
                }
                mouse_to_touch(ev.button.x, ev.button.y, 1);
            }
            break;
        case SDL_MOUSEBUTTONUP:
            if (ev.button.button == SDL_BUTTON_LEFT) mouse_to_touch(ev.button.x, ev.button.y, 0);
            break;
        case SDL_MOUSEMOTION:
            if (!SDL_ShowCursor(SDL_QUERY) && (abs(ev.motion.xrel) + abs(ev.motion.yrel) > 2)) SDL_ShowCursor(SDL_ENABLE);
            if (ev.motion.state & SDL_BUTTON_LMASK) mouse_to_touch(ev.motion.x, ev.motion.y, 2);
            break;
        }
    }
    for (int k = 0; k < nkeys; k++) {
        SDL_Keycode sym = keys_down[k];
        if (steam_ghost_key(sym) || (sym == SDLK_ESCAPE && pads_any_held())) continue;
        scheme_from_kbm();
        switch (sym) {
        case SDLK_ESCAPE: g_menu_request = 1; break;
        case SDLK_F1: g_layout = (g_layout + 1) % 4; g_single = g_layout == LAYOUT_SINGLE;
            { extern int g_3d_ext_override; if (!g_single) g_3d_ext_override = -1; } break;
        case SDLK_F2: g_focus ^= 1; break;
        case SDLK_F3: g_pip_corner = (g_pip_corner + 1) % 4; break;
        case SDLK_F4: g_smooth ^= 1; break;
        case SDLK_F10: g_show_fps ^= 1; break;
        case SDLK_F12: take_screenshot(); break;
        case 0x7FF12: { void clips_toggle_record(void); if (!clips_replaying()) clips_toggle_record(); } break;   /* Ctrl+F12: start / stop recording a clip */
        case SDLK_F11: {
            u32 fl = SDL_GetWindowFlags(g_win);
            SDL_SetWindowFullscreen(g_win, (fl & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
            break;
        }
        default:
            /* Tab: the picture-in-picture in the two-screen layouts; in the single-screen
             * one it is a game key like any other (by default, Menu) */
            if (sym == SDLK_TAB && g_layout != LAYOUT_SINGLE) { g_pip ^= 1; break; }
            if (assist_name_entry() && sym != SDLK_UP && sym != SDLK_DOWN && sym != SDLK_LEFT && sym != SDLK_RIGHT) {
                /* typing a name: keys are characters (SDL_TEXTINPUT), not DS buttons */
                if (sym == SDLK_BACKSPACE) assist_type('\b');
                else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) assist_type('\n');
            } else set_key(sym, 1);
        }
    }
    pads_poll();
    { int single_settings_request(void); if (single_settings_request()) g_menu_request = 1; }
    if (g_menu_request) { g_menu_request = 0; menu_run(); }
    {   /* a moment kept when the game was closed: say where to find it, once */
        static int hinted;
        if (!hinted && g_frames > 240) {
            hinted = 1;
            int state_resume_available(void);
            if (state_resume_available()) {
                char info[48], m[128]; state_info(10, info, sizeof info);
                snprintf(m, sizeof m, "To continue where you quit (%s): Esc > Game", info);
                void single_toast_long(const char *msg); single_toast_long(m);
            }
        }
    }
    {   /* the two-screen layouts have no room for the notices: the title bar shows them */
        static int seen; int gen; const char *single_toast_text(int *gen); const char *t = single_toast_text(&gen);
        if (gen != seen) { seen = gen; if (g_layout != LAYOUT_SINGLE) title_note(t, 3000); }
    }
    { extern int g_hd_lowered;
      if (g_hd_lowered) { char m[96]; snprintf(m, sizeof m, "3D resolution lowered to %dx to keep full speed (Settings > Display)", g_hd_lowered); title_note(m, 8000); { void single_toast_long(const char *msg); single_toast_long(m); } g_hd_lowered = 0; } }   /* (the title bar isn't seen in fullscreen) */
    esc_poll();
    audio_pump();
    double t_show = host_seconds();
    int ow, oh;
    out_size(&ow, &oh);
    int ww, wh;
    SDL_GetWindowSize(g_win, &ww, &wh);
    int atop = gpu_a_on_top();
    int ext = g_screen_wide_ext, W = g_screen_wide_w;
    /* widescreen: both screens use their wide pictures (HUD moved to the edges,
     * 2D backgrounds 9-sliced, 3D rendered wider) */
    int wa = ext > 0 ? W : 256;
    g_w_top = g_w_bot = wa; g_ext_top = g_ext_bot = ext;
    SDL_Rect src_a = {0, 0, wa, 192}, src_b = src_a;
    if (g_layout != LAYOUT_SINGLE) {   /* (the two-screen layouts show the DS screens themselves) */
        tex_put(atop ? T_TOP : T_BOT, 0, 0, wa, 192, ext > 0 ? g_screen_wide[0] : g_screen[0], wa);
        tex_put(atop ? T_BOT : T_TOP, 0, 0, wa, 192, ext > 0 ? g_screen_wide[1] : g_screen[1], wa);
    }
    SDL_Rect src_scr[2] = {src_a, src_b};
    g_sub.ok = 0;
    layout(ww, wh);
    frame_clear(ww, wh);
    if (g_layout == LAYOUT_SINGLE) {
        /* single screen: the composed canvas, 3x the DS scale and as wide as the
         * widescreen setting, fitted to the window */
        extern int g_wide_ext;
        /* composed at the window's own resolution (the port's text and buttons are
         * then drawn sharp at that size, the game's picture scaled once), between 3x
         * the DS screen and 1440 lines */
        int want_h = oh; if (want_h < 576) want_h = 576; if (want_h > 1440) want_h = 1440;
        int want_w = (int)((256 + 2 * g_wide_ext) * (want_h / 192.0f) + 0.5f);
        if (ow > 0 && want_w > ow && ow >= (256 + 2 * g_wide_ext) * 3) { want_w = ow; want_h = (int)(ow * 192.0f / (256 + 2 * g_wide_ext) + 0.5f); }
        int cw, chh; int single_size(int *w, int *h); int have = single_size(&cw, &chh);
        if (!have || cw != want_w || chh != want_h) single_init(want_w, want_h);   /* composed from the next frame */
        else {
            int fresh = tex_size(T_CANVAS, cw, chh);
            g_canvas_w = cw; g_canvas_h = chh;
            g_rect_canvas = fit(0, 0, ww, wh, cw, chh);
            extern int g_split_ok;
            /* the main picture scaled by the graphics card, the port's drawing over it
             * (premultiplied); without custom blending, the canvas is the whole picture */
            const u32 *mp; int mw, mh; float mx, my, mdw, mdh;
            int mk = single_main_layer(&mp, &mw, &mh, &mx, &my, &mdw, &mdh);
            if (g_gls) glshow_post_grid(g_rect_canvas.x * g_ux, g_rect_canvas.y * g_uy, g_rect_canvas.h * g_uy / 192.0f);
            if (mk) {
                float sx = (float)g_rect_canvas.w / cw, sy = (float)g_rect_canvas.h / chh;
                float ddx = g_rect_canvas.x + mx * sx, ddy = g_rect_canvas.y + my * sy, ddw = mdw * sx, ddh = mdh * sy;
                float pxw = ddw * g_ux;   /* output pixels across */
                if (g_gls) glshow_post_grid(ddx * g_ux, ddy * g_uy, ddh * g_uy / 192.0f);   /* (the screen filters' DS pixel grid) */
                int smooth = mk == 3 || !(fabsf(pxw / mw - roundf(pxw / mw)) < 0.01f && pxw >= mw);   /* whole multiples: sharp */
                if (mk == 2) {
                    glshow_hd_draw(ddx * g_ux, ddy * g_uy, ddw * g_ux, ddh * g_uy, smooth);   /* already on the card */
                    g_sub.ok = 1; g_sub.dx = ddx * g_ux; g_sub.dy = ddy * g_uy; g_sub.dw = ddw * g_ux; g_sub.dh = ddh * g_uy; g_sub.smooth = smooth;
                }
                else {
                    double tu = host_seconds();
                    tex_size(T_MAIN, mw, mh);
                    tex_put(T_MAIN, 0, 0, mw, mh, mp, mw);
                    perf_add(PF_UPLOAD, host_seconds() - tu);
                    tex_draw(T_MAIN, 0, 0, (float)mw, (float)mh, ddx, ddy, ddw, ddh, 0, 255, smooth);
                }
            }
            {   /* the port's overlay: only the parts that changed go to the window */
                double tu = host_seconds();
                const u32 *ov = single_overlay(&cw, &chh);
                int rc[24][4], n = single_overlay_dirty(rc, 24);
                if (fresh || n < 0) tex_put(T_CANVAS, 0, 0, cw, chh, ov, cw);
                else for (int i = 0; i < n; i++) tex_put(T_CANVAS, rc[i][0], rc[i][1], rc[i][2], rc[i][3], ov + (size_t)rc[i][1] * cw + rc[i][0], cw);
                perf_add(PF_UPLOAD, host_seconds() - tu);
            }
            tex_draw(T_CANVAS, 0, 0, (float)cw, (float)chh, (float)g_rect_canvas.x, (float)g_rect_canvas.y, (float)g_rect_canvas.w, (float)g_rect_canvas.h, g_split_ok ? 2 : 0, 255, 1);
            g_sub.cw = cw; g_sub.ch = chh; g_sub.rc = g_rect_canvas; g_sub.split = g_split_ok; g_sub.ww = ww; g_sub.wh = wh;
        }
        goto drawn;
    }
    /* draw the focused screen first so the picture-in-picture lands on top */
    int order[2] = {g_layout == 0 ? 1 - g_focus : 0, g_layout == 0 ? g_focus : 1};
    for (int k = 1; k >= 0; k--) {
        int scr = order[k];
        SDL_Rect r = scr == 0 ? g_rect_top : g_rect_bot;
        if (r.w <= 0) continue;
        if (g_gls && k == 1) glshow_post_grid(r.x * g_ux, r.y * g_uy, r.h * g_uy / 192.0f);   /* (the main screen's DS pixel grid) */
        int is_pip = g_layout == 0 && scr != g_focus;
        tex_draw(scr == 0 ? T_TOP : T_BOT, (float)src_scr[scr].x, (float)src_scr[scr].y, (float)src_scr[scr].w, (float)src_scr[scr].h,
                 (float)r.x, (float)r.y, (float)r.w, (float)r.h, is_pip ? 1 : 0, is_pip ? 230 : 255, g_smooth);
        if (is_pip) {   /* a thin frame */
            fill_rect(r.x, r.y, r.w, 1, 20, 20, 20, 255); fill_rect(r.x, r.y + r.h - 1, r.w, 1, 20, 20, 20, 255);
            fill_rect(r.x, r.y, 1, r.h, 20, 20, 20, 255); fill_rect(r.x + r.w - 1, r.y, 1, r.h, 20, 20, 20, 255);
        }
    }
drawn:
    draw_pointer();
    {   /* debug: PH_SNAP=<frame> writes the composed window to build/snap.png */
        static long snap = -2;
        if (snap == -2) { const char *e = getenv("PH_SNAP"); snap = e ? atol(e) : -1; }
        extern char g_winshot[512];
        if ((snap >= 0 && (long)g_frames == snap) || g_winshot[0]) {
            int write_png(const char *path, const u32 *argb, int w, int h);
            u32 *buf = malloc((size_t)ow * oh * 4);
            if (buf && frame_read(buf, ow, oh)) write_png(g_winshot[0] ? g_winshot : "build/snap.png", buf, ow, oh);
            g_winshot[0] = 0;
            free(buf);
        }
    }
    {   /* (fast-forward isn't held to the monitor's rate) */
        static int ff_was; int ff = g_fast || g_pad_fast || clips_fast();
        if (ff != ff_was) { ff_was = ff; if (ff) { if (g_gls) SDL_GL_SetSwapInterval(0); else SDL_RenderSetVSync(g_ren, 0); } else vsync_apply(); }
    }
    subshot(0);
    if (clips_exporting()) {   /* a clip's export: each picture shown, as a file */
        const char *clips_export_next(void); int write_png(const char *p, const u32 *argb, int w, int h);
        int ow, oh; out_size(&ow, &oh); u32 *buf = malloc((size_t)ow * oh * 4);
        void clips_export_failed(void);
        if (!(buf && frame_read(buf, ow, oh) && write_png(clips_export_next(), buf, ow, oh) == 0)) clips_export_failed();
        free(buf);
    }
    frame_show();
    {   /* where the frame's time went (perf.h): showing the picture, and the whole
         * frame before the wait; a line in perf-log.txt now and then */
        static double t_after, cpu_after; static long pf_after; double t = host_seconds();
        perf_add(PF_PRESENT, (t - t_show) - perf_pending(PF_UPLOAD));
        g_perf_window = 1;
        if (t_after > 0 && t - t_after > 0.5) {   /* a frame of over half a second, in st-native.log: where its time went (the game's
                                                   * own run before the window's part, the window's part before the picture, and the
                                                   * measured parts), to find stalls a player sees (2026-12-19: a 50-second stop in the
                                                   * opening, on one launch) */
            static int told; char where[96]; game_where(where, sizeof where);
            if (told++ < 40) {
                static const char *const k_nm[PF_N] = {"2D", "3D", "HD 3D", "card draw", "card read", "HD picture", "screen", "upload", "show"};
                char parts[320]; int k = 0; parts[0] = 0;
                for (int i = 0; i < PF_N && k < (int)sizeof parts - 32; i++) if (perf_pending(i) >= 0.001) k += snprintf(parts + k, sizeof parts - (size_t)k, ", %s %.0f", k_nm[i], perf_pending(i) * 1e3);
                long pf = page_faults();
                fprintf(stderr, "[perf] slow frame %.0f ms (frame %llu, %s): game %.0f, window %.0f%s; CPU busy %.0f ms, page faults %ld\n", (t - t_after) * 1e3, (unsigned long long)g_frames, where,
                        (g_t_enter - t_after) * 1e3, (t_show - g_t_enter) * 1e3, parts, (cpu_seconds() - cpu_after) * 1e3, pf >= 0 && pf_after >= 0 ? pf - pf_after : -1);
                fflush(stderr);
            }
        }
        perf_frame(t_after > 0 ? t - t_after : 0);
        g_after_wait = &t_after;
        cpu_after = cpu_seconds(); pf_after = page_faults();   /* (the next frame's start, for the slow-frame line) */
        static float fps; static double t_prev;
        if (t_prev > 0 && t > t_prev) fps += (1.0f / (float)(t - t_prev) - fps) * 0.05f;
        t_prev = t;
        { extern int g_control; if (!g_control || getenv("PH_PERFLOG")) {
            char setup[256], where[96];
            const char *gl3d_info(void); extern int g_hd_scale, g_gl3d;
            SDL_RendererInfo ri; const char *rn = g_gls ? "OpenGL" : SDL_GetRendererInfo(g_ren, &ri) == 0 ? ri.name : "?";
            snprintf(setup, sizeof setup, "window %dx%d, canvas %dx%d, 3D %dx on %s (%s), shown by %s", ow, oh, g_canvas_w, g_canvas_h, g_hd_scale,
                     g_gl3d ? "the card" : "the processor", gl3d_info(), rn);
            game_where(where, sizeof where);
            perf_log(save_dir(), where, fps, setup);
        } }
    }
    /* pace to the DS refresh rate (59.8261 Hz) unless fast-forwarding */
    u64 freq = SDL_GetPerformanceFrequency();
    u64 frame = (u64)(freq / 59.8261);
    g_next_tick += frame;
    {   /* more than 60 pictures a second (Settings > Display > Frame rate): until the next game
         * frame is due, pictures in between (interp3d.c), each the 3D at that moment with this
         * frame's 2D. With V-sync each waits for the monitor; without, for its own time. */
        extern int g_frame_rate; extern const int k_frame_rates[];
        int rate = g_frame_rate > 0 ? k_frame_rates[g_frame_rate] : 0;
        extern int g_control;
        if (g_frame_rate && !g_control) {   /* (with V-sync no more than the monitor shows: each picture waits for it) */
            static u64 asked;
            if (!g_mon_hz || g_frames - asked > 600) { SDL_DisplayMode dm; asked = g_frames; g_mon_hz = SDL_GetWindowDisplayMode(g_win, &dm) == 0 && dm.refresh_rate > 0 ? dm.refresh_rate : 60; }
            if (g_vsync && rate > g_mon_hz) rate = g_mon_hz;
        }
        if (rate > 60 && g_sub.ok && g_gls && !g_fast && !g_pad_fast && g_layout == LAYOUT_SINGLE) {
            int gpu2d_hd_gl_sub(double frac);
            u64 start = g_next_tick - frame, step = (u64)(freq / rate);   /* (start: when this frame's picture was due) */
            static int test = -1; if (test < 0) { const char *e = getenv("PH_SUBTEST"); test = e ? atoi(e) : 0; }   /* debug: N pictures in between, by count not time */
            for (int k = 1; k < 8; k++) {
                u64 at = start + step * k;
                u64 now = SDL_GetPerformanceCounter();
                if (test) { if (k > test) break; goto made_up; }
                if (now + step / 2 >= g_next_tick) break;   /* (the next game frame is nearly due) */
                if (!g_vsync) {
                    if (at > g_next_tick) break;
                    if (at > now) { u64 ms = (at - now) * 1000 / freq; if (ms > 2) SDL_Delay((u32)(ms - 2)); while (SDL_GetPerformanceCounter() < at) { } }
                } else if (at > now + step / 2) {   /* (V-sync: the monitor sets the time, but no more pictures than it shows, if the driver doesn't wait) */
                    u64 ms = (at - step / 2 - now) * 1000 / freq; if (ms > 0) SDL_Delay((u32)ms);
                }
                double frac; frac = frontend_present_frac();
                if (test) { made_up: frac = (double)k / (test + 1); }
                if (frac <= 0) frac = 0.01;
                if (!gpu2d_hd_gl_sub(frac)) break;
                frame_clear(g_sub.ww, g_sub.wh);
                glshow_hd_draw(g_sub.dx, g_sub.dy, g_sub.dw, g_sub.dh, g_sub.smooth);
                tex_draw(T_CANVAS, 0, 0, (float)g_sub.cw, (float)g_sub.ch, (float)g_sub.rc.x, (float)g_sub.rc.y, (float)g_sub.rc.w, (float)g_sub.rc.h, g_sub.split ? 2 : 0, 255, 1);
                draw_pointer();
                subshot(k);
                frame_show();
            }
        }
    }
    u64 now = SDL_GetPerformanceCounter();
    if (g_fast || g_pad_fast || clips_fast()) g_next_tick = now;   /* (fast-forward, or a clip seeking / exporting) */
    else if (g_next_tick > now) {
        u64 wait_ms = (g_next_tick - now) * 1000 / freq;
        if (wait_ms > 2) SDL_Delay((u32)(wait_ms - 2));   /* (sleep most of it, spin the last 2 ms) */
        while (SDL_GetPerformanceCounter() < g_next_tick) { }
    } else if (now - g_next_tick > freq / 4) g_next_tick = now;   /* fell far behind: resync */
    g_frame_t0 = g_next_tick;
    if (g_after_wait) *g_after_wait = host_seconds();
}

/* the game stopped: say so in a window (the console may be hidden) */
void frontend_fatal_notice(const char *msg, const char *report) {
    if (g_headless || !g_win) return;
    char t[1600];
    snprintf(t, sizeof t, "The game stopped: %s\n\nA report and a copy of your save were written to:\n%s\n\nPlease send the report (and say what you were doing).", msg, report);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, game_title(), t, g_win);
}
#else
#include "rt.h"
void frontend_menu_preview(const char *path, int tab, int cursor) { (void)path; (void)tab; (void)cursor; }
void frontend_menu_test(const char *path, int tab) { (void)path; (void)tab; }
void frontend_fatal_notice(const char *msg, const char *report) { (void)msg; (void)report; }
void frontend_sdl_init(int headless) { (void)headless; }
void frontend_input(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) { void clips_frame(u16 *, u16 *, int *, int *, int *); clips_frame(keys, ext, touch, tx, ty); }
void frontend_frame(void) { void clips_frame_start(void); clips_frame_start(); }
double frontend_present_frac(void) { return 0; }
void frontend_state_loaded(int slot) { (void)slot; }
#endif
