/* --control: the game is driven over stdin/stdout one command per line, so a test
 * harness can play it (read state, decide, press) and compare it with a reference
 * emulator that speaks the same protocol (tools/ref).
 *
 *   run N            advance N frames with the current input held; replies "ok <frame>"
 *   keys A,B,UP,...  buttons held from now on ("keys" alone releases all)
 *   touch X Y        stylus held at X,Y on the touch screen; "untouch" lifts it
 *   peek ADDR LEN    replies "hex <bytes>" (any ARM9 address: main RAM, DTCM, ...)
 *   poke ADDR HEX    writes bytes
 *   shot PATH        PNG of the last frame, DS layout (top above bottom), 256 wide
 *   shotw PATH       the same at the widescreen width when widescreen is on
 *   shots PATH       the single-screen picture (with --single); replies "ok <layout>"
 *   ctouch CX CY     touch at a point of that picture (mapped as a mouse click is);
 *                    replies "ok <ds x> <ds y>" or an error when nothing touchable is there
 *   mappeek 0|1      release / hold the map-peek key
 *   warp2 C MAP E    the next course load goes through a door: course C, map MAP,
 *                    entrance E (interiors too); the rest of the record is the game's
 *   targets          menu-focus targets and the focused one (debug)
 *   assist NAME V    pointer-free inputs, held until changed: walk_x / walk_y (-1..1),
 *                    action, roll, spin, item, blow (0/1); replies Link's screen position
 *   msg FILE N       debug: message N of a loaded message file (as patched)
 *   device kbm|xbox|ps  the control scheme the in-game text describes (dialogue.c)
 *   frame            replies "ok <frame>"
 *   ram PATH         main RAM (4 MiB) to a file
 *   warp C M E       the next course load goes to course C, map M, entrance E instead
 *                    (e.g. arm it at the file select; loading the file then lands there)
 *   quit
 * Every command gets exactly one reply line. A FATAL ends the process (the harness
 * sees end-of-file and reads stderr). */
#include <stdarg.h>
#include "region.h"
#include "rt.h"
char g_winshot[512];
#include "single.h"
#include "assist.h"
AssistInput g_ctl_assist;   /* what the harness holds (assist NAME VALUE) */
#include "dialogue.h"
#include "keybind.h"

int g_control;
static u64 g_budget;
static u16 g_ckeys = 0x3FF, g_cext = 0x7F;
static int g_ctouch, g_ctx, g_cty;

static const char *KEYNAMES[12] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};

int write_png(const char *path, const u32 *argb, int w, int h);
void frontend_compose(u32 *out);

static void reply(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

static void shot_wide(const char *path) {
    extern u32 g_screen_wide[2][192 * WIDE_WMAX]; extern int g_screen_wide_w, g_screen_wide_ext;
    int gpu_a_on_top(void);
    static u32 img[512 * 392];
    if (g_screen_wide_ext <= 0) { frontend_compose(img); write_png(path, img, 256, 392); return; }
    int W = g_screen_wide_w, atop = gpu_a_on_top();
    for (int i = 0; i < W * 392; i++) img[i] = 0xFF202020;
    for (int y = 0; y < 192; y++) {
        memcpy(img + y * W, &g_screen_wide[atop ? 0 : 1][y * W], W * 4);
        memcpy(img + (200 + y) * W, &g_screen_wide[atop ? 1 : 0][y * W], W * 4);
    }
    write_png(path, img, W, 392);
}

/* warp: the game writes the destination record (course, map, entrance, ...) at
 * 0x021b2e54 when a load starts and the loading mode reads it a few frames later;
 * other code reads it in between, so it is replaced right after the write, not at the
 * read (tools/ref does the same, so both emulators see the same game state). */
u8 g_warp_pending, g_warp_rec[20];
static u32 g_warp_seen;
static int g_warp_f8 = -1, g_warp_exit;
#define WARP_REC RGN(0x021b2e54u, 0x021b2e94u, 0x021b204cu, 0u)   /* (a heap record, found with PH_LOADLOG; Korea: not yet, the warp is off) */

static void warp_check(void) {
    /* only the file-load record itself: a course number, entrance -2 ("where the file was saved") */
    if (!WARP_REC || !g_warp_pending || rd32(WARP_REC) == g_warp_seen || rd32(WARP_REC) >= 71 || rd32(WARP_REC + 12) != 0xFFFFFFFEu) return;
    /* course, map and entrance; the rest of the record stays as the game wrote it */
    for (int i = 0; i < 16; i++) if (i < 4 || (!g_warp_exit && (i < 8 || i >= 12))) wr8(WARP_REC + i, g_warp_rec[i]);
    if (g_warp_f8 >= 0 && !g_warp_exit) wr32(WARP_REC + 8, (u32)g_warp_f8);   /* optional 4th field */
    if (g_warp_exit) {   /* like walking through a door: dest map/entrance, not "where saved" */
        wr8(WARP_REC + 18, g_warp_rec[18]); wr8(WARP_REC + 19, g_warp_rec[19]);
        if (g_warp_f8 >= 0) wr32(WARP_REC + 12, (u32)g_warp_f8);
    }
    g_warp_pending = 0;
    fprintf(stderr, "[warp] f%llu record replaced\n", (unsigned long long)g_frames);
}

/* a save state was loaded (state.c): the "state load" command's answer */
void control_state_loaded(int slot) { (void)slot; reply("ok loaded %llu", (unsigned long long)g_frames); }

/* Called once per frame where the input for the next frame is decided. */
void control_input(u16 *keys, u16 *ext, int *touch, int *tx, int *ty) {
    warp_check();
    if (g_budget > 0 && --g_budget == 0) reply("ok %llu", (unsigned long long)g_frames);
    while (g_budget == 0) {
        static int greeted;
        if (!greeted) { greeted = 1; reply("ok %llu", (unsigned long long)g_frames); }
        char line[1024];
        extern int g_selftest; const char *selftest_line(void);
        if (g_selftest) { const char *l = selftest_line(); if (!l) exit(0); snprintf(line, sizeof line, "%s", l); }
        else if (!fgets(line, sizeof line, stdin)) exit(0);
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        char cmd[32] = {0}, a1[512] = {0}, a2[512] = {0}, a3[64] = {0};
        sscanf(line, "%31s %511s %511s %63s", cmd, a1, a2, a3);
        if (!strcmp(cmd, "run")) {
            g_budget = strtoull(a1, 0, 10);
            if (!g_budget) reply("ok %llu", (unsigned long long)g_frames);
        } else if (!strcmp(cmd, "keys")) {
            g_ckeys = 0x3FF; g_cext = 0x7F;
            char *s = line + 4;
            for (char *t = strtok(s, ", \t"); t; t = strtok(NULL, ", \t"))
                for (int k = 0; k < 12; k++) if (!strcmp(t, KEYNAMES[k])) { if (k < 10) g_ckeys &= ~(1u << k); else g_cext &= ~(1u << (k - 10)); }
            reply("ok");
        } else if (!strcmp(cmd, "touch")) {
            g_ctouch = 1; g_ctx = atoi(a1); g_cty = atoi(a2); reply("ok");
        } else if (!strcmp(cmd, "ctouch")) {   /* touch at a point of the single-screen canvas */
            int tx, ty;
            if (single_touch((float)atof(a1), (float)atof(a2), &tx, &ty)) { g_ctouch = 1; g_ctx = tx; g_cty = ty; reply("ok %d %d", tx, ty); }
            else reply("err not over the touch screen");
        } else if (!strcmp(cmd, "msgid")) {   /* the message on screen: FILE INDEX, or "none" */
            u32 mp = rd32(0x027E0C68 + 0x40); const char *f = NULL;
            int m = mp >= 0x02000000u && mp < 0x02400000u ? dialogue_message_at(rd32(mp + 0x12C), &f) : -1;
            if (m >= 0) reply("ok %s %d", f, m); else reply("ok none");
        } else if (!strcmp(cmd, "import")) {   /* import PATH: Settings > Game > Import a save, without the picker or the restart */
            int save_import(const char *path, char *msg, size_t n); char m[200];
            int ok = save_import(a1, m, sizeof m); reply("%s %s", ok ? "ok" : "err", m);
        } else if (!strcmp(cmd, "gimmick")) {   /* gimmick mic|lid|off: arm a DS gimmick as its message would */
            void assist_force_gimmick(int k);
            assist_force_gimmick(!strcmp(a1, "mic") ? 1 : !strcmp(a1, "lid") ? 2 : 0);
            reply("ok");
        } else if (!strcmp(cmd, "fold")) {   /* fold 1|0: close / open the DS lid */
            extern int g_fold; g_fold = atoi(a1); reply("ok");
        } else if (!strcmp(cmd, "menushot")) {   /* menushot PATH TAB: the settings menu over this frame, as a PNG */
            void frontend_menu_preview(const char *path, int tab, int cursor);
            int tab = 0, cur = 0; sscanf(line, "%*s %*s %d %d", &tab, &cur);   /* optional CURSOR (negative: that row waits for a key) */
            frontend_menu_preview(a1, tab, cur); reply("ok");
        } else if (!strcmp(cmd, "menutest")) {   /* menutest PATH TAB: (with a window) the real settings menu's picture */
            void frontend_menu_test(const char *path, int tab);
            frontend_menu_test(a1, atoi(a2)); reply("ok");
        } else if (!strcmp(cmd, "call")) {   /* call FN [R0 R1 R2] (hex): a game function, from Link's control next frame (tests) */
            void st_test_call(u32, u32, u32, u32); extern u32 g_tcall_ret; extern int g_tcall_done;
            u32 f = 0, r0 = 0, r1 = 0, r2 = 0; sscanf(line, "%*s %x %x %x %x", &f, &r0, &r1, &r2);
            if (!strcmp(a1, "ret")) reply(g_tcall_done ? "ok %08x" : "err not run yet", g_tcall_ret);   /* call ret: the last call's r0 */
            else { st_test_call(f, r0, r1, r2); reply("ok"); }
        } else if (!strcmp(cmd, "netlead")) {   /* netlead F: frames the rabbit net is thrown ahead of a rabbit (tests) */
            void assist_st_net_lead(float); assist_st_net_lead((float)atof(a1)); reply("ok");
        } else if (!strcmp(cmd, "toast")) {   /* toast: the last note shown (its count, its text) */
            int gen; const char *single_toast_text(int *gen); const char *t = single_toast_text(&gen); reply("ok %d %s", gen, t);
        } else if (!strcmp(cmd, "onecam")) {   /* onecam M: Two-screen scenes (0 two halves, 1 one camera, 2 seam camera) */
            extern int g_one_camera; g_one_camera = atoi(a1); reply("ok");
        } else if (!strcmp(cmd, "seam")) {   /* seam S CY K: the seam camera's scale, centre and list (K -1: the scene's choice) */
            extern float g_seam_scale, g_seam_cy; extern int g_seam_force_k;
            float a = 2, b = 1; int k = -1; sscanf(line, "%*s %f %f %d", &a, &b, &k);
            g_seam_scale = a; g_seam_cy = b; g_seam_force_k = k; reply("ok");
        } else if (!strcmp(cmd, "zeldamove")) {   /* zeldamove 0|1: Gameplay > Phantom Zelda (free / default move) */
            extern int g_zelda_drawn; g_zelda_drawn = atoi(a1) ? 1 : 0; reply("ok");
        } else if (!strcmp(cmd, "textspeed")) {   /* textspeed 0|1|2: the settings menu's text speed */
            extern int g_text_speed_pick; g_text_speed_pick = atoi(a1); reply("ok");
        } else if (!strcmp(cmd, "hdscale")) {   /* hdscale 1|2|3: the 3D picture's resolution for the presentation */
            extern int g_hd_scale; if (!a1[0]) reply("ok %d", g_hd_scale); else { g_hd_scale = atoi(a1); reply("ok"); }   /* (no number: the scale now, after any step-down) */
        } else if (!strcmp(cmd, "texdump")) {   /* texdump 1|0: write every texture drawn to textures/dump */
            extern int g_tex_dump; g_tex_dump = atoi(a1); reply("ok");
        } else if (!strcmp(cmd, "overlays")) {   /* overlays: the resident overlays, and the compositor's scene */
            int overlays_resident(char *, int); const char *single_context(void);
            static char ob[1024]; overlays_resident(ob, sizeof ob); reply("ok %s | %s", single_context(), ob);
        } else if (!strcmp(cmd, "winshot")) {   /* winshot PATH: the window as shown, at the next frame (PH_CONTROL_WINDOW=1) */
            extern char g_winshot[512]; snprintf(g_winshot, sizeof g_winshot, "%s", a1); reply("ok");
        } else if (!strcmp(cmd, "screenfx")) {   /* screenfx LOOK,COLOURS,SMOOTH,STRENGTH: the screen filters (Settings > Display) */
            extern int g_screen_fx, g_ds_colors, g_edge_aa, g_screen_fx_k;
            int v[4] = {0, 0, 0, 0}; sscanf(a1, "%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3]);
            g_screen_fx = v[0] & 3; g_ds_colors = v[1] != 0; g_edge_aa = v[2] != 0; if (v[3] > 0) g_screen_fx_k = v[3] < 25 ? 25 : v[3] > 100 ? 100 : v[3];
            reply("ok %d %d %d %d", g_screen_fx, g_ds_colors, g_edge_aa, g_screen_fx_k);
        } else if (!strcmp(cmd, "canvas")) {   /* canvas W H: the single-screen picture's size */
            void single_init(int, int); single_init(atoi(a1), atoi(a2)); reply("ok");
        } else if (!strcmp(cmd, "micwave")) {   /* micwave MODE PERIOD AMP JITTER: the microphone's signal while blowing (0: the port's own) */
            extern int g_mic_test[4]; g_mic_test[0] = g_mic_test[1] = g_mic_test[2] = g_mic_test[3] = 0;
            sscanf(line, "%*s %d %d %d %d", &g_mic_test[0], &g_mic_test[1], &g_mic_test[2], &g_mic_test[3]); reply("ok");
        } else if (!strcmp(cmd, "idshot")) {   /* idshot PATH: the last 1x 3D render's polygon IDs as colours */
            void gpu3d_dump_ids(const char *path); gpu3d_dump_ids(a1); reply("ok");
        } else if (!strcmp(cmd, "miclevel")) {   /* the microphone level the game hears (0..255) */
            extern int g_assist_mic; reply("ok %d", g_assist_mic);
        } else if (!strcmp(cmd, "goto")) {   /* goto C M E: change course now, like a door */
            extern int g_goto_pending, g_goto_course, g_goto_map, g_goto_ent;
            sscanf(line + 4, "%d %d %d", &g_goto_course, &g_goto_map, &g_goto_ent); g_goto_pending = 1;
            reply("ok");
        } else if (!strcmp(cmd, "spawn")) {   /* spawn TYPE X Y Z: the game spawns an actor ('FORC' ...) there (test) */
            extern int g_spawn_pending, g_spawn_pos[3]; extern u32 g_spawn_type; float x = 0, y = 0, z = 0; char t[8] = {0};
            sscanf(line + 5, "%4s %f %f %f", t, &x, &y, &z);
            g_spawn_type = (u32)(u8)t[0] << 24 | (u32)(u8)t[1] << 16 | (u32)(u8)t[2] << 8 | (u8)t[3];
            g_spawn_pos[0] = (int)(x * 4096); g_spawn_pos[1] = (int)(y * 4096); g_spawn_pos[2] = (int)(z * 4096); g_spawn_pending = 1;
            reply("ok");
        } else if (!strcmp(cmd, "dump7")) {   /* dump7 PATH: the ARM7's registers and RAM (arm7_dump) */
            void arm7_dump(const char *path); arm7_dump(a1); reply("ok");
        } else if (!strcmp(cmd, "serial")) {   /* how many 3D pictures the game has drawn (gpu3d.c) */
            extern u32 g_3d_serial; reply("ok %u %llu", g_3d_serial, (unsigned long long)g_frames);
        } else if (!strcmp(cmd, "framerate")) {   /* framerate N: Settings > Display > Frame rate (interp3d.h; 0 off, 1 = 60, 2 = 120 ...) */
            extern int g_frame_rate; g_frame_rate = atoi(a1); reply("ok %d", g_frame_rate);
        } else if (!strcmp(cmd, "sun")) {   /* sun 0|1: Settings > Display > Sun shadows */
            extern int g_sun_shadows; g_sun_shadows = atoi(a1); reply("ok %d", g_sun_shadows);
        } else if (!strcmp(cmd, "iconpng")) {   /* iconpng MODEL FILE [SIZE]: an item-get model's picture (itemicons.c), for checks */
            const u32 *itemicon_get(const char *, int, float, float, float, float); int itemicon_size_of(const u32 *);
            int write_png_alpha(const char *, const u32 *, int, int);
            const u32 *px = itemicon_get(a1, a3[0] ? atoi(a3) : 128, 0, 0.30f, 0, 0.86f);
            if (px) { int n = itemicon_size_of(px); write_png_alpha(a2, px, n, n); reply("ok %d", n); } else reply("err no model %s", a1);
        } else if (!strcmp(cmd, "trainpng")) {   /* trainpng E,C,P,F FILE W H [GLOW [SIL]]: a whole train's picture (itemicon_train), waits for it */
            const u32 *itemicon_train(const int *, int, int, int, int, float, float, int *); void itemicon_train_size(int *, int *); double host_seconds(void); int write_png_alpha(const char *, const u32 *, int, int);
            int sty[4] = {-1, -1, -1, -1}; sscanf(a1, "%d,%d,%d,%d", &sty[0], &sty[1], &sty[2], &sty[3]);
            int w = 0, h = 0, glow = -1, sil = 0; sscanf(line, "%*s %*s %*s %d %d %d %d", &w, &h, &glow, &sil);
            int ready = 0; const u32 *px = NULL; double t0 = host_seconds();
            while (host_seconds() - t0 < 20) { px = itemicon_train(sty, sil, glow, w, h, 1.15f, 0.30f, &ready); if (ready) break; void SDL_Delay(unsigned); SDL_Delay(20); }
            itemicon_train_size(&w, &h);
            if (px && ready) { write_png_alpha(a2, px, w, h); reply("ok %dx%d %.0f ms", w, h, (host_seconds() - t0) * 1e3); } else reply("err not drawn");
        } else if (!strcmp(cmd, "iconbench")) {   /* iconbench MODEL SIZE N: N turning pictures drawn (itemicon_spin), ms each; FILE written as the last */
            const u32 *itemicon_spin(const char *, int, int, int, float, float, int *); double host_seconds(void);
            int sz = a2[0] ? atoi(a2) : 288, nn = a3[0] ? atoi(a3) : 8, got = 0; double t0 = host_seconds();
            static int bk; int st = 40 + (bk++ % 50); for (int i = 0; i < nn; i++) itemicon_spin(a1, sz, i * 3, st, 0.30f, 0.86f, &got);
            reply("ok %.1f ms each at %d", (host_seconds() - t0) * 1e3 / (nn > 0 ? nn : 1), got);
        } else if (!strcmp(cmd, "textfont")) {   /* textfont 0|1: Settings > Display > Text font (the DS's, RocknRoll One) */
            extern int g_text_font; g_text_font = atoi(a1); reply("ok %d", g_text_font);
        } else if (!strcmp(cmd, "hd2dstyle")) {   /* hd2dstyle 0|1|2|3: the 2D filter's scaler (HD, xBR 4x, HQ4x, Crisp) */
            extern int g_hd2d_style; g_hd2d_style = atoi(a1); reply("ok %d", g_hd2d_style);
        } else if (!strcmp(cmd, "hd2d")) {   /* hd2d 0|1|2: Settings > Display > 2D filter (off, all, all but the HUD) */
            extern int g_hd2d; g_hd2d = atoi(a1); reply("ok %d", g_hd2d);
        } else if (!strcmp(cmd, "tfwait")) {   /* tfwait: texture filter jobs still in the background (tests run frames until 0) */
            extern int texfilter_waiting(void); reply("ok %d", texfilter_waiting());
        } else if (!strcmp(cmd, "texfilter")) {   /* texfilter N: Settings > Display > Texture filter (texfilter.h TF_*) */
            extern int g_tex_filter; g_tex_filter = atoi(a1); extern const char *gl3d_info(void); reply("ok %d %s", g_tex_filter, gl3d_info());
        } else if (!strcmp(cmd, "watch")) {   /* watch HEX [LOG]: log ARM9 writes to that main-RAM word (mem9.c), and the log level */
            extern u32 g_watch; g_watch = (u32)strtoul(a1, 0, 16) & ~3u; if (a2[0]) g_log = atoi(a2); reply("ok %08x", g_watch);
        } else if (!strcmp(cmd, "keyshud")) {   /* keyshud: the keys under the hearts (single.c draw_keys): count, the frame last drawn */
            extern int g_keys_n, g_keys_drawn; reply("ok %d %d", g_keys_n, g_keys_drawn);
        } else if (!strcmp(cmd, "teleport")) {   /* teleport X Y Z: put Link there (the game's own Teleport; world units) */
            extern int g_tele_pending, g_tele_pos[3]; float x = 0, y = 0, z = 0;
            sscanf(line + 8, "%f %f %f", &x, &y, &z);
            g_tele_pos[0] = (int)(x * 4096); g_tele_pos[1] = (int)(y * 4096); g_tele_pos[2] = (int)(z * 4096); g_tele_pending = 1;
            reply("ok");
        } else if (!strcmp(cmd, "partner")) {   /* partner N [1]: ask the game to hand control to character N (0 Link, 1 Gongoron); 1: now */
            extern int g_partner_req; g_partner_req = (atoi(a1) & 0xFF) | (atoi(a2) ? 0x100 : 0); reply("ok");
        } else if (!strcmp(cmd, "hudclick")) {   /* hudclick CX CY: a click on the port's HUD (canvas pixels) */
            reply("ok %d", single_click((float)atof(a1), (float)atof(a2)));
        } else if (!strcmp(cmd, "type")) {   /* type TEXT: characters for the name keyboard (_ = space, ~ = backspace, | = OK) */
            for (const char *q = a1; *q; q++) assist_type(*q == '_' ? ' ' : *q == '~' ? '\b' : *q == '|' ? '\n' : *q);
            reply("ok %d", assist_name_entry());
        } else if (!strcmp(cmd, "assist")) {   /* assist NAME VALUE: the pointer-free inputs (held) */
            float v = (float)atof(a2);
            if (!strcmp(a1, "walk_x")) g_ctl_assist.walk_x = v;
            else if (!strcmp(a1, "cam_x")) g_ctl_assist.cam_x = v;
            else if (!strcmp(a1, "cam_y")) g_ctl_assist.cam_y = v;
            else if (!strcmp(a1, "walk_y")) g_ctl_assist.walk_y = v;
            else if (!strcmp(a1, "action")) g_ctl_assist.action = (int)v;
            else if (!strcmp(a1, "roll")) g_ctl_assist.roll = (int)v;
            else if (!strcmp(a1, "slash")) g_ctl_assist.slash = (int)v;
            else if (!strcmp(a1, "spin")) g_ctl_assist.spin = (int)v;
            else if (!strcmp(a1, "item")) g_ctl_assist.item = (int)v;
            else if (!strcmp(a1, "blow")) g_ctl_assist.blow = (int)v;
            else if (!strcmp(a1, "menu")) g_ctl_assist.menu = (int)v;
            else if (!strcmp(a1, "partner")) g_ctl_assist.partner = (int)v;
            else if (!strcmp(a1, "aim")) g_ctl_assist.aim = (int)v;   /* (at sea, with Cannon aim on Hold LB: the crosshair) */
            else if (!strcmp(a1, "tr_fast")) g_ctl_assist.tr_fast = (int)v;
            else if (!strcmp(a1, "tr_slow")) g_ctl_assist.tr_slow = (int)v;
            else if (!strcmp(a1, "tr_left")) g_ctl_assist.tr_left = (int)v;
            else if (!strcmp(a1, "tr_right")) g_ctl_assist.tr_right = (int)v;
            else if (!strcmp(a1, "tr_whistle")) g_ctl_assist.tr_whistle = (int)v;
            else if (!strcmp(a1, "tr_cannon")) g_ctl_assist.tr_cannon = (int)v;
            else if (!strcmp(a1, "tr_route")) g_ctl_assist.tr_route = (int)v;
            else { reply("err unknown assist input"); continue; }
            g_assist = g_ctl_assist;   /* (with a window the frontend adds it to the keyboard's and the pad's) */
            { float lx, ly; assist_link_screen(&lx, &ly); const char *h = assist_action_hint();
              extern float g_assist_m[4];
              extern void assist_proj_debug(float *, float *); float jx, jy; assist_proj_debug(&jx, &jy);
              reply("ok link %.1f %.1f hint %s M %.1f %.1f %.1f %.1f proj %.1f %.1f", lx, ly, h ? h : "-", g_assist_m[0], g_assist_m[1], g_assist_m[2], g_assist_m[3], jx, jy); }
        } else if (!strcmp(cmd, "proj")) {   /* proj X Y Z: a world point on the touch screen */
            extern int assist_project_dbg(float, float, float, float *, float *);
            float sx, sy, z = 0; { char c0[32], c1[64], c2[64]; sscanf(line, "%31s %63s %63s %f", c0, c1, c2, &z); }
            if (assist_project_dbg((float)atof(a1), (float)atof(a2), z, &sx, &sy)) reply("ok %.1f %.1f", sx, sy); else reply("err");
        } else if (!strcmp(cmd, "sproj")) {   /* sproj X Y Z: a world point on the touch screen through the sailing camera */
            extern int assist_sea_project_dbg(float, float, float, float *, float *);
            float sx, sy, z = 0; { char c0[32], c1[64], c2[64]; sscanf(line, "%31s %63s %63s %f", c0, c1, c2, &z); }
            if (assist_sea_project_dbg((float)atof(a1), (float)atof(a2), z, &sx, &sy)) reply("ok %.1f %.1f", sx, sy); else reply("err");
        } else if (!strcmp(cmd, "rangelead")) {   /* rangelead FRAMES: how far ahead of a moving ghost the range shoots */
            extern float g_range_lead; extern int g_range_hold; g_range_lead = (float)atof(a1); if (atoi(a2) > 0) g_range_hold = atoi(a2); reply("ok");
        } else if (!strcmp(cmd, "range")) {   /* the shooting range's sight: on x z lock vx vz */
            extern int assist_range_text(char *, int); char t[128]; assist_range_text(t, sizeof t); reply("ok %s", t);
        } else if (!strcmp(cmd, "targets")) {
            extern int assist_targets_text(char *, int), assist_st_targets_text(char *, int);
            static char t[4096]; (g_game_ph ? assist_targets_text : assist_st_targets_text)(t, sizeof t); reply("ok %s", t);
        } else if (!strcmp(cmd, "bugreport")) {   /* bugreport: Settings > Game > Report a bug (PH_NO_BROWSER=1 keeps the browser shut) */
            int bug_report(char *msg, size_t n); char m[200]; bug_report(m, sizeof m); reply("ok %s", m);
        } else if (!strcmp(cmd, "itemhold")) {   /* itemhold 0|1 [AIMSPEED 0-2]: Settings > Gameplay > Item button (1 Toggle), Aim speed */
            extern int g_item_toggle, g_aim_speed; g_item_toggle = atoi(a1) != 0; if (a2[0]) g_aim_speed = atoi(a2); reply("ok");
        } else if (!strcmp(cmd, "inspector")) {   /* inspector 0|1: Settings > Developer > Inspector */
            extern int g_dev_inspect; g_dev_inspect = atoi(a1) != 0; reply("ok");
        } else if (!strcmp(cmd, "answers")) {   /* answers: how many answers to a question are up (0: none) */
            extern int assist_answers_up(void); reply("ok %d", assist_answers_up());
        } else if (!strcmp(cmd, "tgt")) {
            extern int assist_target_text(char *, int);
            static char t[2048]; assist_target_text(t, sizeof t); reply("ok %s", t);
        } else if (!strcmp(cmd, "mappeek")) {   /* hold (1) / release (0) the map-peek key */
            single_set_peek(atoi(a1)); reply("ok");
        } else if (!strcmp(cmd, "untouch")) {
            g_ctouch = 0; reply("ok");
        } else if (!strcmp(cmd, "peek")) {
            u32 a = (u32)strtoul(a1, 0, 16), n = (u32)strtoul(a2, 0, 0);
            if (n > 4096) n = 4096;
            static char hex[8200]; int o = 0;
            for (u32 i = 0; i < n; i++) o += sprintf(hex + o, "%02x", rd8(a + i) & 0xFF);
            hex[o] = 0;
            reply("hex %s", hex);
        } else if (!strcmp(cmd, "poke")) {
            u32 a = (u32)strtoul(a1, 0, 16);
            for (int i = 0; a2[i * 2] && a2[i * 2 + 1]; i++) { unsigned v; sscanf(a2 + i * 2, "%2x", &v); wr8(a + i, v); }
            reply("ok");
        } else if (!strcmp(cmd, "shot")) {
            static u32 img[256 * 392];
            { extern int g_wide_ext; extern void gpu2d_render_normal_now(void); if (g_wide_ext) gpu2d_render_normal_now(); }
            frontend_compose(img); write_png(a1, img, 256, 392); reply("ok");
        } else if (!strcmp(cmd, "shotw")) {
            shot_wide(a1); reply("ok");
        } else if (!strcmp(cmd, "warp") || !strcmp(cmd, "warp2")) {
            int cc = 0, mm = 0, ee = 0, ff = -1;
            sscanf(line + 4, "%d %d %d %d", &cc, &mm, &ee, &ff);
            memset(g_warp_rec, 0, 20);
            memcpy(g_warp_rec, &cc, 4); memcpy(g_warp_rec + 4, &mm, 4); memcpy(g_warp_rec + 12, &ee, 4);
            g_warp_f8 = ff;
            if (!strncmp(line, "warp2", 5)) {   /* warp2 C MAP ENTRANCE: the exit form (map, entrance bytes at +18/+19) */
                ff = -1;
                sscanf(line + 5, "%d %d %d %d", &cc, &mm, &ee, &ff);
                memset(g_warp_rec, 0, 20);
                memcpy(g_warp_rec, &cc, 4); g_warp_rec[18] = (u8)mm; g_warp_rec[19] = (u8)ee;
                g_warp_f8 = ff; g_warp_exit = 1;   /* 4th value: the word at +12 */
            } else g_warp_exit = 0;
            if (!WARP_REC) reply("error: warping isn't known for this release yet");   /* (Korea) */
            else { g_warp_pending = 1; g_warp_seen = rd32(WARP_REC); reply("ok"); }
        } else if (!strcmp(cmd, "sndvol")) {   /* sndvol MUSIC SFX: Spirit Tracks' Music / Sound effects sliders (0..100) */
            extern int g_snd_music, g_snd_sfx;
            if (a1[0]) g_snd_music = atoi(a1);
            if (a2[0]) g_snd_sfx = atoi(a2);
            reply("ok music %d effects %d", g_snd_music, g_snd_sfx);
        } else if (!strcmp(cmd, "oam")) {   /* oam E: engine E's shown sprites (0 = A, 1 = B): x,y tile pal shape/size prio */
            extern u8 g_oam[];
            int e = atoi(a1); char buf[6000]; int o = 0;
            o += snprintf(buf + o, sizeof buf - (size_t)o, "ok");
            for (int i = 0; i < 128 && o < (int)sizeof buf - 64; i++) {
                const u8 *q = &g_oam[(e ? 0x400 : 0) + i * 8];
                if ((q[1] & 3) == 2) continue;
                int x = (q[2] | q[3] << 8) & 0x1FF, y = q[0];
                if (x >= 256) x -= 512;
                if (y >= 192 && y < 224) continue;   /* (parked below the screen) */
                o += snprintf(buf + o, sizeof buf - (size_t)o, " [%d %d,%d t%d p%d s%d/%d pr%d]", i, x, y,
                              (q[4] | q[5] << 8) & 0x3FF, q[5] >> 4, q[1] >> 6, q[3] >> 6, (q[5] >> 2) & 3);
            }
            reply("%s", buf);
        } else if (!strcmp(cmd, "ctx")) {   /* debug: the single-screen view's layout this frame */
            extern const char *single_context(void);
            const char *c = single_context(); reply("ok %s", c ? c : "-");
        } else if (!strcmp(cmd, "msg")) {   /* debug: "msg FILE N" a loaded message's text */
            extern int dialogue_debug_text(const char *, int, char *, int);
            static char t[8192]; int r = dialogue_debug_text(a1, atoi(a2), t, sizeof t);
            if (r < 0) reply("err not loaded"); else reply("ok %s %s", r ? "patched" : "rom", t);
        } else if (!strcmp(cmd, "msgat")) {   /* msgat ADDR...: the message each text address lies in (FILE N, or -) */
            static char t[4096]; int o = 0; const char *f; char *s = line + 6;
            for (char *tok = strtok(s, " \t"); tok && o < (int)sizeof t - 40; tok = strtok(NULL, " \t")) {
                int m = dialogue_message_at((u32)strtoul(tok, NULL, 0), &f);
                o += m >= 0 ? snprintf(t + o, sizeof t - o, " %s:%d", f, m) : snprintf(t + o, sizeof t - o, " -");
            }
            reply("ok%s", t);
        } else if (!strcmp(cmd, "remarkforce")) {   /* remarkforce N|-1: draw sea message N as the remark (skips the width check) */
            extern int g_recent_force; extern const char *g_remark_force_file; static char ff[32];
            if (a2[0]) { snprintf(ff, sizeof ff, "st:%s", a1); g_remark_force_file = ff; g_recent_force = atoi(a2); }   /* (ST: remarkforce FILE N) */
            else { g_remark_force_file = NULL; g_recent_force = atoi(a1); }
            reply("ok");
        } else if (!strcmp(cmd, "recent")) {   /* recent FILE [AGE]: the latest message the game looked up in FILE (dialogue_recent) */
            static char t[2048]; int m = dialogue_recent(a1, *a2 ? atoi(a2) : 1 << 30, t, sizeof t);
            for (char *q = t; *q; q++) { if (*q == 1) *q = '~'; else if (*q == '\n') *q = '|'; }
            if (m < 0) reply("ok none"); else reply("ok %d %s", m, t);
        } else if (!strcmp(cmd, "device")) {
            extern void dialogue_set_scheme(int);
            dialogue_set_scheme(!strcmp(a1, "ps") ? DLG_PS : !strcmp(a1, "ns") ? DLG_NS : !strcmp(a1, "xbox") ? DLG_XBOX : DLG_KBM);
            reply("ok");
        } else if (!strcmp(cmd, "shots")) {   /* the single-screen picture (needs --single) */
            int w, h; const u32 *cv = single_canvas(&w, &h);
            if (cv) write_png(a1, cv, w, h);
            reply(cv ? "ok %s" : "err no canvas", single_context());
        } else if (!strcmp(cmd, "menuart")) {   /* menuart DIR: the settings menu's pieces from the ROM (menuart.c) as DIR/N.png */
            int menuart_load(void); typedef struct { u32 *px; int w, h; } MP; const MP *menuart(int); int write_png_alpha(const char *, const u32 *, int, int);
            int ok = menuart_load(), n = 0; char f[600];
            for (int i = 0; i < 64; i++) { const MP *p = menuart(i); if (!p || !p->px) break; snprintf(f, sizeof f, "%s/%02d.png", a1, i); write_png_alpha(f, p->px, p->w, p->h); n++; }
            reply("ok loaded %d pieces %d", ok, n);
        } else if (!strcmp(cmd, "trainart")) {   /* trainart DIR: the train boards' pieces from the ROM (menuart.c) as DIR/N.png */
            int menuart_train_load(void); typedef struct { u32 *px; int w, h; } MP; const MP *menuart_train(int); int write_png_alpha(const char *, const u32 *, int, int);
            int ok = menuart_train_load(), n = 0; char f[600];
            for (int i = 0; i < 128; i++) { const MP *p = menuart_train(i); if (!p || !p->px) break; snprintf(f, sizeof f, "%s/%02d.png", a1, i); write_png_alpha(f, p->px, p->w, p->h); n++; }
            reply("ok loaded %d pieces %d", ok, n);
        } else if (!strcmp(cmd, "shipart")) {   /* shipart DIR: the shipyard board's pieces from the ROM (menuart.c) as DIR/N.png */
            int menuart_ship_load(void); typedef struct { u32 *px; int w, h; } MP; const MP *menuart_ship(int); int write_png_alpha(const char *, const u32 *, int, int);
            int ok = menuart_ship_load(), n = 0; char f[600];
            for (int i = 0; i < 128; i++) { const MP *p = menuart_ship(i); if (!p || !p->px) break; snprintf(f, sizeof f, "%s/%02d.png", a1, i); write_png_alpha(f, p->px, p->w, p->h); n++; }
            reply("ok loaded %d pieces %d", ok, n);
        } else if (!strcmp(cmd, "objpng")) {   /* objpng FILE E I: engine E's sprite I as the engine draws it */
            int gpu2d_obj_image(int, int, u32 *, int, int, int *, int *); int write_png_alpha(const char *, const u32 *, int, int);
            static u32 px[64 * 64]; int w, h;
            if (gpu2d_obj_image(atoi(a2), atoi(a3), px, 64, 64, &w, &h)) { write_png_alpha(a1, px, w, h); reply("ok %dx%d", w, h); } else reply("err");
        } else if (!strcmp(cmd, "bgcrop")) {   /* bgcrop E BG X Y W H FILE: that text background's own pixels (DS rectangle) as a PNG */
            int single_bg_crop(int, int, int, int, int, int, u32 *); int write_png_alpha(const char *, const u32 *, int, int);
            int x, y, w, h; char f[512]; static u32 px[256 * 192];
            if (sscanf(line, "%*s %*s %*s %d %d %d %d %511s", &x, &y, &w, &h, f) == 5 && w > 0 && h > 0 && w * h <= 256 * 192
                && single_bg_crop(atoi(a1), atoi(a2), x, y, w, h, px)) { write_png_alpha(f, px, w, h); reply("ok"); }
            else { u32 dc; memcpy(&dc, &g_io9[atoi(a1) ? 0x400 : 0], 4); reply("err dispcnt %08x", dc); }
        } else if (!strcmp(cmd, "ljob")) {   /* debug: "ljob E MASK" renders that layer set next frame */
            extern void single_debug_job(int e, int mask); single_debug_job(atoi(a1), (int)strtol(a2, 0, 16)); reply("ok");
        } else if (!strcmp(cmd, "near")) {   /* near R: ST actors and map objects within R units of Link (id, distance, position, state, flags, params) */
            int assist_st_near(float r, char *out, int n); static char t[65536]; assist_st_near(a1[0] ? (float)atof(a1) : 4.0f, t, sizeof t); reply("ok %s", t);
        } else if (!strcmp(cmd, "objimg")) {   /* objimg E I PATH: sprite I of engine E as its tiles and palette hold it now (PNG) */
            int gpu2d_obj_image(int e, int i, u32 *out, int maxw, int maxh, int *pw, int *ph); int write_png_alpha(const char *, const u32 *, int, int);
            static u32 img[64 * 64]; int w = 0, h = 0, ok = gpu2d_obj_image(atoi(a1), atoi(a2), img, 64, 64, &w, &h);
            if (ok) write_png_alpha(a3, img, w, h); reply(ok ? "ok %dx%d" : "err not plain", w, h);
        } else if (!strcmp(cmd, "perf")) {   /* perf: the F10 line (running averages of a frame's parts, ms) */
            int perf_line(char *out, int n); char t[512]; perf_line(t, sizeof t); reply("ok %s", t);
        } else if (!strcmp(cmd, "where")) {   /* where the game is: the perf log's line (course, scene, room, mode, UI) */
            void game_where(char *out, int n); char w[128]; game_where(w, sizeof w); reply("ok %s", w);
        } else if (!strcmp(cmd, "menujob")) {   /* debug: menujob K PATH: a two-screen menu's layers (0/1 backdrops, 2/3 content, 4 sprites) */
            extern const u32 *single_debug_menu(int); int write_png_alpha(const char *, const u32 *, int, int); write_png_alpha(a2, single_debug_menu(atoi(a1)), 256, 192); reply("ok");
        } else if (!strcmp(cmd, "fsbgshot")) {   /* debug: the file screen's board, as rendered */
            extern const u32 *single_debug_fsbg(int *); int w; const u32 *b = single_debug_fsbg(&w);
            if (w) write_png(a1, b, w, 192); reply("ok %d", w);
        } else if (!strcmp(cmd, "wide")) {   /* wide EXT: the widescreen extension each side (16:9 is 43), as the settings menu sets it */
            extern void gpu3d_set_wide(int); gpu3d_set_wide(atoi(a1)); reply("ok");
        } else if (!strcmp(cmd, "hostkey")) {   /* hostkey NAME 1|0: a key pressed / let go in the window, as the keyboard would (SDL key names: "-", "=", "F9"; PH_CONTROL_WINDOW=1 runs) */
            void frontend_push_key(const char *name, int down); frontend_push_key(a1, atoi(a2)); reply("ok");
        } else if (!strcmp(cmd, "update")) {   /* update check|install|state: the updater (update.c); state answers its menu line */
            void update_check(void), update_install(void); const char *update_status(void); int update_state(void);
            if (!strcmp(a1, "check")) update_check(); else if (!strcmp(a1, "install")) update_install();
            reply("ok %d %s", update_state(), update_status());
        } else if (!strcmp(cmd, "cannon")) {   /* cannon: the last cannon shot's target (FourCC, distance, touch x y) */
            extern char g_cannon_dbg[]; reply("ok %s", g_cannon_dbg[0] ? g_cannon_dbg : "none");
        } else if (!strcmp(cmd, "xhair")) {   /* xhair: the manual cannon crosshair (DS touch x y), or none */
            int assist_sea_aiming(float *x, float *y); float x, y;
            if (assist_sea_aiming(&x, &y)) reply("ok %.1f %.1f", x, y); else reply("ok none");
        } else if (!strcmp(cmd, "remark")) {   /* remark: the frame a remark over the map (single.c top_remark) was last shown, or none */
            extern int g_remark_shown, g_remark_text; if (g_remark_shown) reply("ok %d %s", g_remark_shown, g_remark_text ? "text" : "picture"); else reply("ok none");
        } else if (!strcmp(cmd, "minisize")) {   /* minisize N: the corner map's size, 0 smallest .. 4 largest (2 normal), as the settings menu sets it */
            extern int g_mini_size; int k = atoi(a1); g_mini_size = k < 0 ? 0 : k > 4 ? 4 : k;
            if (atoi(a2) == 1) { void single_compose(void); single_compose(); }   /* "minisize N 1": redraw the paused picture now, as the settings menu does */
            reply("ok %d", g_mini_size);
        } else if (!strcmp(cmd, "viewport")) {   /* debug: the 3D viewport as last set */
            extern u32 gpu3d_debug_viewport(void); extern int g_3d_wide_ext; reply("ok %08x ext %d", gpu3d_debug_viewport(), g_3d_wide_ext);
        } else if (!strcmp(cmd, "objlshot")) {   /* debug: the touch screen's sprite layer as the button finder sees it */
            extern const u32 *single_obj_layer(void); const u32 *o = single_obj_layer();
            if (o) write_png(a1, o, 256, 192); reply(o ? "ok" : "err none");
        } else if (!strcmp(cmd, "ljobshot")) {
            extern const u32 *single_debug_out(void); int write_png_alpha(const char *, const u32 *, int, int); write_png_alpha(a1, single_debug_out(), 256, 192); reply("ok");
        } else if (!strcmp(cmd, "ctrace")) {   /* ctrace on | dump FILE (call-trace builds only) */
#ifdef ST_CALLTRACE
            extern int g_ctr_count_on; int ctr_dump(const char *);
            if (!strcmp(a1, "on")) { g_ctr_count_on = 1; reply("ok"); }
            else { g_ctr_count_on = 0; reply(ctr_dump(a2) ? "ok" : "err cannot write"); }
#else
            reply("err not a call-trace build");
#endif
        } else if (!strcmp(cmd, "ram")) {   /* main RAM (4 MiB) to a file */
            FILE *f = fopen(a1, "wb"); if (f) { fwrite(g_main, 1, MAIN_SIZE, f); fclose(f); }
            reply(f ? "ok" : "err cannot write");
        } else if (!strcmp(cmd, "clip")) {   /* clip record NAME | stop | play NAME | status (clips.c; files need PH_STATEFILES=1) */
            int clips_record(const char *), clips_stop(void), clips_play(const char *), clips_status(char *, int);
            const char *clips_message(void); char st[256];
            if (!strcmp(a1, "record")) { int ok = clips_record(a2); reply(ok ? "ok" : "err %s", clips_message()); }
            else if (!strcmp(a1, "stop")) { clips_stop(); clips_status(st, sizeof st); reply("ok %s", st); }
            else if (!strcmp(a1, "play")) { int ok = clips_play(a2); reply(ok ? "ok" : "err %s", clips_message()); }
            else if (!strcmp(a1, "seek")) { void clips_seek(long); clips_seek(atol(a2)); reply("ok"); }   /* clip seek FRAME (then paused there) */
            else if (!strcmp(a1, "pause")) { void clips_set_paused(int); clips_set_paused(atoi(a2)); reply("ok"); }
            else if (!strcmp(a1, "export")) { int clips_export(const char *); int ok = clips_export(a2); reply(ok ? "ok" : "err %s", clips_message()); }
            else { clips_status(st, sizeof st); reply("ok %s | %s", st, clips_message()); }
        } else if (!strcmp(cmd, "state")) {   /* state save|load SLOT (1-10): this run's save states */
            int state_save(int k, const char **err); int state_load(int k, const char **err);
            const char *err; int k = atoi(a2) - 1;
            if (!strcmp(a1, "request")) {   /* state request SLOT: saved by the frame loop, as the player's key does */
                void state_request(int op, int k); state_request(1, k); reply("ok");
            } else if (!strcmp(a1, "save")) {
                int r = state_save(k, &err);
                if (r == 0) reply("ok saved %llu", (unsigned long long)g_frames);
                else if (r < 0) reply("err %s", err);
                /* r == 1: a load landed here and has replied */
            } else if (!strcmp(a1, "load")) {
                state_load(k, &err);   /* returns only when it can't */
                reply("err %s", err);
            } else if (!strcmp(a1, "scan")) {
                void state_scan_pointers(void); state_scan_pointers(); reply("ok");
            } else if (!strcmp(a1, "req")) {   /* state req save|load SLOT: as the F5 / F8 keys do (at the next frame) */
                void state_request(int op, int k); char op[16] = {0}; int sl = 0;
                sscanf(line, "%*s %*s %15s %d", op, &sl);
                state_request(!strcmp(op, "load") ? 2 : !strcmp(op, "quit") ? 3 : !strcmp(op, "resume") ? 4 : 1, sl - 1); reply("ok");
            } else reply("err state save|load SLOT");
        } else if (!strcmp(cmd, "dev")) {   /* dev give|refill|goto N: the settings menu's Developer page */
            int dev_give_items(void), dev_refill(void); void dev_goto(int i);
            if (!strcmp(a1, "give")) reply(dev_give_items() ? "ok" : "err no game");
            else if (!strcmp(a1, "refill")) reply(dev_refill() ? "ok" : "err no game");
            else if (!strcmp(a1, "goto")) { dev_goto(atoi(a2)); reply("ok"); }
            else if (!strcmp(a1, "equip")) { int dev_equip(int k); reply(dev_equip(atoi(a2)) ? "ok" : "err not owned"); }
            else reply("err dev give|refill|goto N");
        } else if (!strcmp(cmd, "tokhud")) {   /* tokhud 1|0: the Ocean King timer under the hearts (setting) */
            extern int g_tok_timer_hud; g_tok_timer_hud = atoi(a1); reply("ok");
        } else if (!strcmp(cmd, "sailspeed")) {   /* sailspeed PERCENT: the settings menu's sailing speed */
            extern int g_sail_speed; g_sail_speed = atoi(a1); reply("ok");
        } else if (!strcmp(cmd, "trainspeed")) {   /* trainspeed N: Gameplay > Train speed, percent (100 / 150 / 200) */
            extern int g_train_speed; g_train_speed = atoi(a1); reply("ok");
        } else if (!strcmp(cmd, "freecam")) {   /* freecam 0|1: the free camera setting (test) */
            extern int g_free_cam; g_free_cam = atoi(a1) ? 1 : 0;
            reply("ok freecam %d", g_free_cam);
        } else if (!strcmp(cmd, "padbind")) {   /* padbind ACTION BUTTON: a controller button, as the settings menu sets it (test) */
            void padbind_assign(int a, int b); const char *padbind_label(int a);
            padbind_assign(atoi(a1), atoi(a2)); reply("ok %s", padbind_label(atoi(a1)));
        } else if (!strcmp(cmd, "keybind")) {   /* keybind ACTION KEYCODE: a keyboard key, as the settings menu sets it (test) */
            void keybind_assign(int a, int k); const char *keybind_label(int a);
            int a = atoi(a1), k = atoi(a2);
            if (a < 0 || a >= KB_COUNT) reply("err action 0..%d", KB_COUNT - 1); else { keybind_assign(a, k); reply("ok %s", keybind_label(a)); }
        } else if (!strcmp(cmd, "stwarp")) {   /* Spirit Tracks: stwarp SCENE ROOM SPAWN (st_warp.c) */
            void st_warp_arm(int, int, int);
            st_warp_arm(atoi(a1), a2[0] ? atoi(a2) : 255, a3[0] ? atoi(a3) : 0); reply("ok");
        } else if (!strcmp(cmd, "stgoto")) {   /* Spirit Tracks: stgoto SCENE ROOM SPAWN, now (st_warp.c, as the Developer page does) */
            void st_goto(int, int, int); st_goto(atoi(a1), a2[0] ? atoi(a2) : 255, a3[0] ? atoi(a3) : 0); reply("ok");
        } else if (!strcmp(cmd, "scenelog")) { void st_scenelog(int); st_scenelog(atoi(a1)); reply("ok"); }
        else if (!strcmp(cmd, "frame")) {
            reply("ok %llu", (unsigned long long)g_frames);
        } else if (!strcmp(cmd, "quit")) {
            reply("ok"); exit(0);
        } else reply("err unknown command");
    }
    *keys = g_ckeys; *ext = g_cext;
    *touch = g_ctouch; if (g_ctouch) { *tx = g_ctx; *ty = g_cty; }
}
