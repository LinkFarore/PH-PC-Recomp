#define ONECAM_KEY (g_game_ph ? "two_screen_one_camera" : "st_two_screen_view")   /* (ST: a new key in build 21, so the old default "two halves" saved in settings.ini gives way to the seam camera) */
/* The settings menu (included by frontend_sdl.c: it changes the frontend's own state).
 *
 * Opens with Esc, the Guide / PS button, or Back + Start held together. The game
 * pauses while it is up. Every change applies at once and is written to settings.ini
 * next to the program when the menu closes. */
#include "settings.h"
#include "texpack.h"
#include "keybind.h"
#include "devtools.h"
#include "padbind.h"
#include "gpu3d_poly.h"
#include "texfilter.h"
#include "interp3d.h"
/* the highest 3D resolution: 8x on the graphics card, 4x in software */
static int hd_max(void) { return g_gl3d && gl3d_available() != 0 ? HD_SMAX : (HD_SMAX < 4 ? HD_SMAX : 4); }
int state_resume_available(void); int state_info(int k, char *buf, int n); const u32 *state_thumbnail(int k, int *w, int *h);

extern int g_free_cam;
extern int g_sea_cam_invert, g_sea_cam_speed, g_keep_chart, g_text_speed, g_hd_scale, g_sail_speed, g_tok_timer_hud;
static const char *k_text_speeds[] = {"Normal", "Fast", "Faster"};
void single_set_minimap_hidden(int h);
int single_minimap_hidden(void);
extern int g_mini_size;   /* single.c: the corner map's size, 0 smallest .. 4 largest */
const char *single_minimap_size_name(int i);

static const char *k_layouts[] = {"Focus", "Stacked", "Side by side", "Single screen"};
static const char *k_prompts[] = {"Automatic", "Keyboard", "Xbox", "PlayStation", "Nintendo"};
#define N_PROMPTS 5

static int clampi(int v, int a, int b) { return v < a ? a : v > b ? b : v; }
/* the button names: automatic follows the device last used */
static void prompts_apply(void) {
    if (g_prompt_mode == 1) dialogue_set_scheme(DLG_KBM);
    else if (g_prompt_mode == 2) dialogue_set_scheme(DLG_XBOX);
    else if (g_prompt_mode == 3) dialogue_set_scheme(DLG_PS);
    else if (g_prompt_mode == 4) dialogue_set_scheme(DLG_NS);
}
static void set_layout(int l) {
    g_layout = layout_for_game(l & 3); g_single = g_layout == LAYOUT_SINGLE;
    extern int g_3d_ext_override; if (!g_single) g_3d_ext_override = -1;
}
static int wide_index(void) {
    int n = (int)(sizeof g_wide_modes / sizeof g_wide_modes[0]);
    for (int i = 0; i < n; i++) if (g_wide_modes[i].ext == g_wide_ext) return i;
    return 0;
}
static void set_fullscreen(int on) { if (g_win) SDL_SetWindowFullscreen(g_win, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0); }
static int is_fullscreen(void) { return g_win && (SDL_GetWindowFlags(g_win) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0; }

static int g_mic_on, g_mic_gain = 1;   /* the real microphone (hostmic.c) */
int hostmic_set(int on, int gain); int hostmic_active(void); int hostmic_level(void);
int hostmic_device_count(void); const char *hostmic_device_name(int i); void hostmic_choose(const char *name);
const char *hostmic_chosen(void); const char *hostmic_open_name(void);
static int g_dev_tools, g_dev_place, g_dev_item;
static int g_auto_update = 1;   /* look for updates at start (update.c) */   /* the Developer page is shown / the place chosen there */
static int g_profile_now = 1, g_profile_pick = 1;   /* the save profile in use / chosen on the Game page */
/* settings.ini -> the running game (at start) */
static void settings_apply(void) {
    settings_load();
    const char *l = setting_get("layout", NULL);
    if (l) for (int i = 0; i < 4; i++) if (!strcmp(l, k_layouts[i])) set_layout(i);
    const char *w = setting_get("widescreen", NULL);
    if (!w) w = "16:9";   /* widescreen unless the player chose otherwise (both games; PH since its public release) */
    if (w) for (unsigned i = 0; i < sizeof g_wide_modes / sizeof g_wide_modes[0]; i++)
        if (!strcmp(w, g_wide_modes[i].name)) gpu3d_set_wide(g_wide_modes[i].ext);
    if (setting_int("fullscreen", 0)) set_fullscreen(1);
    g_smooth = setting_int("smooth", g_smooth);
    g_volume = clampi(setting_int("volume", 100), 0, 100);
    { extern int g_snd_music, g_snd_sfx;
      g_snd_music = clampi(setting_int("music_volume", 100), 0, 100); g_snd_sfx = clampi(setting_int("sound_effects_volume", 100), 0, 100); }
    g_mute = setting_int("muted", 0);
    g_mute_bg = setting_int("mute_in_background", 0);
    g_mic_on = setting_int("microphone", 0); g_mic_gain = clampi(setting_int("microphone_sensitivity", 1), 0, 2);
    hostmic_choose(setting_get("microphone_device", ""));
    hostmic_set(g_mic_on, g_mic_gain);
    const char *p = setting_get("button_prompts", NULL);
    if (p) for (int i = 0; i < N_PROMPTS; i++) if (!strcmp(p, k_prompts[i])) g_prompt_mode = i;
    if (!getenv("PH_NSLAYOUT")) { const char *l = setting_get("switch_pad_layout", NULL); g_ns_layout = l && !strcmp(l, "Nintendo style"); padbind_set_ns_layout(g_ns_layout); }
    prompts_apply();
    g_deadzone = setting_int("stick_dead_zone", 22);
    { extern int g_direct_move; if (!getenv("PH_DIRECT")) g_direct_move = setting_int("direct_movement", 1) ? 1 : 0; }
    g_sea_cam_invert = setting_int("sea_camera_inverted", 0);
    { extern int g_rumble; g_rumble = setting_int("rumble", 0); }
    g_sea_cam_speed = setting_int("sea_camera_speed", 100);
    g_keep_chart = setting_int("route_chart_on_leaving_port", 0);
    g_sail_speed = clampi(setting_int("sailing_speed", 100), 100, 200);
    { extern int g_train_speed; g_train_speed = clampi(setting_int("train_speed", 100), 100, 200); }
    g_free_cam = setting_int("free_camera", 0) ? 1 : 0;
    g_tok_timer_hud = setting_int("ocean_king_timer_hud", 0);
    g_text_speed = clampi(setting_int("text_speed", 0), 0, 2);
    { extern int g_zelda_drawn; g_zelda_drawn = setting_int("zelda_movement", 0) ? 1 : 0; }
    g_gl3d = setting_int("renderer_gpu", 1);
    g_hd_scale = clampi(setting_int("3d_resolution", 2), 1, hd_max());
    { extern int g_tex_filter; g_tex_filter = clampi(setting_int("texture_filter", 0), 0, TF_COUNT - 1); }
    { extern int g_hd2d; g_hd2d = clampi(setting_int("filter_2d", 0), 0, 2); }
    { extern int g_hd2d_style; g_hd2d_style = clampi(setting_int("filter_2d_style", 0), 0, 3); }
    { extern int g_sun_shadows; g_sun_shadows = setting_int("sun_shadows", 0) != 0; }
    { extern int g_glow; g_glow = clampi(setting_int("glow", 0), 0, 2); }
    { extern int g_item_icons; g_item_icons = setting_int("item_icons", 0) != 0; }
    { extern int g_text_font; g_text_font = setting_int("text_font", 0) != 0; }
    g_frame_rate = clampi(setting_int("frame_rate", 0), 0, FR_COUNT - 1);
    g_tex_packs = setting_int("texture_pack", 1);
    g_tex_dump = setting_int("dump_textures", 0);
    single_set_minimap_hidden(setting_int("corner_map_hidden", 0));
    g_mini_size = clampi(setting_int("corner_map_size", g_game_ph ? 2 : 0), 0, 4);   /* (Spirit Tracks: Smallest by default) */
    g_show_fps = setting_int("show_fps", 0);
    g_vsync = setting_int("vsync", 1); vsync_apply();
    { extern int g_one_camera; g_one_camera = setting_int(ONECAM_KEY, g_game_ph ? 1 : 2); }   /* ST: the seam camera by default (one picture; scenes staged per screen keep the halves, single.c st_halves_scene) */
    g_dev_tools = setting_int("developer_tools", 0);
    g_auto_update = setting_int("check_for_updates", 1);
    keybind_load();
    padbind_load();
    { int save_profile(void); g_profile_now = g_profile_pick = save_profile(); }
}
/* the running game -> settings.ini (when the menu closes) */
static void settings_store(void) {
    setting_set("layout", k_layouts[g_layout & 3]);
    setting_set("widescreen", g_wide_modes[wide_index()].name);
    setting_set_int("fullscreen", is_fullscreen());
    if (g_win && !is_fullscreen() && !(SDL_GetWindowFlags(g_win) & SDL_WINDOW_MAXIMIZED)) {   /* the window as the player left it */
        int ww, wh; SDL_GetWindowSize(g_win, &ww, &wh);
        if (ww >= 320 && wh >= 240) { setting_set_int("window_width", ww); setting_set_int("window_height", wh); }
    }
    setting_set_int("smooth", g_smooth);
    setting_set_int("volume", g_volume);
    { extern int g_snd_music, g_snd_sfx; setting_set_int("music_volume", g_snd_music); setting_set_int("sound_effects_volume", g_snd_sfx); }
    setting_set_int("muted", g_mute);
    setting_set_int("mute_in_background", g_mute_bg);
    setting_set_int("microphone", g_mic_on);
    setting_set_int("microphone_sensitivity", g_mic_gain);
    setting_set("microphone_device", hostmic_chosen());
    setting_set("button_prompts", k_prompts[g_prompt_mode % N_PROMPTS]);
    setting_set("switch_pad_layout", g_ns_layout ? "Nintendo style" : "Xbox style");
    setting_set_int("stick_dead_zone", g_deadzone);
    { extern int g_direct_move; if (g_direct_move >= 0) setting_set_int("direct_movement", g_direct_move); }
    setting_set_int("sea_camera_inverted", g_sea_cam_invert);
    { extern int g_rumble; setting_set_int("rumble", g_rumble); }
    setting_set_int("sea_camera_speed", g_sea_cam_speed);
    setting_set_int("route_chart_on_leaving_port", g_keep_chart);
    setting_set_int("sailing_speed", g_sail_speed);
    { extern int g_train_speed; setting_set_int("train_speed", g_train_speed); }
    setting_set_int("free_camera", g_free_cam);
    setting_set_int("ocean_king_timer_hud", g_tok_timer_hud);
    setting_set_int("text_speed", g_text_speed);
    { extern int g_zelda_drawn; setting_set_int("zelda_movement", g_zelda_drawn); }
    setting_set_int("3d_resolution", g_hd_scale);
    { extern int g_tex_filter; setting_set_int("texture_filter", g_tex_filter); }
    { extern int g_hd2d; setting_set_int("filter_2d", g_hd2d); }
    { extern int g_hd2d_style; setting_set_int("filter_2d_style", g_hd2d_style); }
    { extern int g_sun_shadows; setting_set_int("sun_shadows", g_sun_shadows); }
    { extern int g_glow; setting_set_int("glow", g_glow); }
    { extern int g_item_icons; setting_set_int("item_icons", g_item_icons); }
    { extern int g_text_font; setting_set_int("text_font", g_text_font); }
    setting_set_int("frame_rate", g_frame_rate);
    setting_set_int("renderer_gpu", g_gl3d);
    setting_set_int("texture_pack", g_tex_packs);
    setting_set_int("dump_textures", g_tex_dump);
    setting_set_int("corner_map_hidden", single_minimap_hidden());
    setting_set_int("corner_map_size", g_mini_size);
    setting_set_int("show_fps", g_show_fps);
    setting_set_int("vsync", g_vsync);
    setting_set_int("picture_shown_by_gpu", g_present_gpu);
    { extern int g_one_camera; setting_set_int(ONECAM_KEY, g_one_camera); }
    setting_set_int("developer_tools", g_dev_tools);
    setting_set_int("check_for_updates", g_auto_update);
    keybind_store();
    padbind_store();
    settings_save();
}

/* ---- the keyboard keys (keybind.c): three pages under Controls ---- */
static int g_keys_page;      /* 0: the Controls page; 1..3: the key pages; 4..6: the controller pages */
static int g_capture = -1;   /* the action waiting for its new key */
static int g_pcapture = -1;  /* the action waiting for its new controller button */
static const int k_pad_pages[3][8] = {
    {PB_ACTION, PB_ROLL, PB_SLASH, PB_SPIN, PB_ITEM, PB_ITEMBAR, -1},
    {PB_MENU, PB_START, PB_BLOW, PB_MAP, PB_FAST, PB_TAP, -1},
    {PB_LID, PB_UP, PB_DOWN, PB_LEFT, PB_RIGHT, PB_PARTNER, -1},
};
static const int k_key_pages[3][12] = {
    {KB_UP, KB_DOWN, KB_LEFT, KB_RIGHT, KB_ACTION, KB_ROLL, KB_SLASH, KB_SPIN, -1},
    {KB_ITEM, KB_MENU, KB_BLOW, KB_LID, KB_MAP, KB_FAST, KB_DSA, KB_DSB, -1},
    {KB_DSX, KB_DSY, KB_DSL, KB_DSR, KB_START, KB_SELECT, KB_CAML, KB_CAMR, KB_CAMU, KB_CAMD, KB_PARTNER, -1},
};

/* ---- the pages ----
 * Each row has an id, so a row can be shown for one game only (Phantom Hourglass's sea
 * and Ocean King rows, Spirit Tracks' own) without the rows below it changing meaning.
 * The tabs are per game too: v->tab counts the tabs shown, tab_id() names it. */
enum { TAB_DISPLAY, TAB_SOUND, TAB_CONTROLS, TAB_GAMEPLAY, TAB_GAME, TAB_DEV, NTABS_ALL };
static int g_tab_ids[NTABS_ALL], g_ntab_ids;
static int tabs_build(void) {
    g_ntab_ids = 0;
    for (int t = 0; t < NTABS_ALL; t++) {
        if (t == TAB_DEV && !g_dev_tools) continue;
        g_tab_ids[g_ntab_ids++] = t;
    }
    return g_ntab_ids;
}
static int ntabs(void) { return tabs_build(); }
#define NTABS ntabs()
static int tab_id(int shown) { tabs_build(); return g_tab_ids[(shown % g_ntab_ids + g_ntab_ids) % g_ntab_ids]; }
static int tab_shown(int id) { tabs_build(); for (int i = 0; i < g_ntab_ids; i++) if (g_tab_ids[i] == id) return i; return 0; }
enum { ACT_NONE, ACT_RESUME, ACT_QUIT };
enum {
    R_NONE,
    R_LAYOUT, R_WIDE, R_FULL, R_HDSCALE, R_GL3D, R_TEXFILTER, R_HD2D, R_HD2DSTYLE, R_TEXTFONT, R_SUN, R_GLOW, R_ITEMICONS, R_FRAMERATE, R_SMOOTH, R_MINIMAP, R_MINISIZE, R_TEXPACK, R_TEXDUMP, R_FPS, R_ONECAM, R_VSYNC, R_PRESENT,
    R_VOLUME, R_MUSIC, R_SFX, R_MUTE, R_MUTEBG, R_MIC, R_MICDEV, R_MICGAIN,
    R_PAGE, R_BIND, R_RESETBINDS,
    R_PROMPTS, R_NSLAYOUT, R_DEADZONE, R_MOVEMENT, R_SEACAM, R_SEACAMSPD, R_KEYS, R_PADS, R_RUMBLE,
    R_TEXTSPD, R_PORT, R_SAILSPD, R_TRAINSPD, R_TOKTIMER, R_FREECAM, R_ZELDAMOVE,
    R_BACK, R_RESUMEQ, R_SLOT, R_SAVESTATE, R_LOADSTATE, R_PROFILE, R_IMPORT, R_DEVTOOLS, R_UPDATES, R_AUTOUPDATE, R_QUIT,
    R_GOTO, R_GIVE, R_REFILL, R_EQUIP,
};
static int g_rid[MENU_MAX_ITEMS];   /* each shown row's id */
static int g_cursor_to;             /* put the cursor on this row when the page is next built */
static void menu_rows(MenuView *v) {
    static const char *tabs[] = {"Display", "Sound", "Controls", "Gameplay", "Game", "Developer"};
    v->ntabs = NTABS;
    v->pic = NULL; v->pic_caption = NULL;
    for (int i = 0; i < v->ntabs; i++) v->tabs[i] = tabs[g_tab_ids[i]];
    int n = 0, ph = g_game_ph;
#define ROW(id, lab, help_, arr, ...) do { if (n >= MENU_MAX_ITEMS) break; g_rid[n] = id; MenuRow *r_ = &v->rows[n++]; r_->label = lab; r_->help = help_; r_->arrows = arr; r_->slider = -1; snprintf(r_->value, sizeof r_->value, __VA_ARGS__); } while (0)
    switch (tab_id(v->tab)) {
    case TAB_DISPLAY:
        ROW(R_LAYOUT, "Layout", "How the game's two screens are shown. Single screen turns them into one picture.", 1, "%s", k_layouts[g_layout & 3]);
        ROW(R_WIDE, "Widescreen", "The 3D world is drawn wider than the DS screen; 4:3 is the original shape.", 1, "%s", g_wide_modes[wide_index()].name);
        ROW(R_FULL, "Fullscreen", "Fill the whole monitor (F11 also switches).", 1, "%s", is_fullscreen() ? "On" : "Off");
        ROW(R_HDSCALE, "3D resolution", "The 3D world drawn at up to 8 times the DS's resolution with the graphics card, 4 with the processor (single-screen layout).", 1, "%dx%s", g_hd_scale, g_hd_scale == 1 ? " (DS)" : "");
        ROW(R_GL3D, "3D drawn by", "The graphics card (OpenGL) is fast at high resolutions; the processor is the exact reference. If the card can't, the processor takes over.", 1, "%s",
            !g_gl3d ? "Processor" : gl3d_available() == 0 ? "Processor (no OpenGL 3.3)" : "Graphics card");
        { extern int g_tex_filter;
          ROW(R_TEXFILTER, "Texture filter", "Smooths the 3D world's textures. xBR and HQ redraw each one 2 to 4 times larger with rounded edges; HD 4x and 6x turn its areas into smooth painted shapes. Needs the graphics card.", 1, "%s",
              k_tex_filter_names[g_tex_filter % TF_COUNT]); }
        { extern int g_hd2d; static const char *const k_hd2d_names[3] = { "Off (as the DS)", "All", "All but the HUD" };
          ROW(R_HD2D, "2D filter", "Redraws the 2D pictures (text boxes, menus, maps, the HUD) with the HD filter's smooth shapes. All but the HUD keeps the hearts, buttons and minimap as the DS's pixel art.", 1, "%s",
              k_hd2d_names[g_hd2d % 3]); }
        { extern int g_hd2d_style; static const char *const k_hd2d_styles[4] = { "HD", "xBR 4x", "HQ4x", "Crisp" };
          ROW(R_HD2DSTYLE, "2D filter style", "How the 2D filter redraws: HD makes smooth painted shapes (as the HD texture filter); xBR rounds edges and keeps details; HQ softens edges least; Crisp gives text and outlines clean smooth edges, like the remasters.", 1, "%s",
              k_hd2d_styles[g_hd2d_style % 4]); }
        { extern int g_text_font;
          ROW(R_TEXTFONT, "Text font", "The game's text (talk, signs, menus) drawn in RocknRoll One, a smooth font, at the picture's full resolution instead of the DS's small pixel font. Letters stay where the DS puts them. Text already on screen changes with the next line.", 1, "%s",
              g_text_font ? "RocknRoll One" : "Game (DS)"); }
        { extern int g_sun_shadows;
          ROW(R_SUN, "Sun shadows", "A sun above and to the left casts soft shadows from everything solid (in place of the DS's round shadows under characters). Needs the graphics card.", 1, "%s",
              g_sun_shadows ? "On" : "Off"); }
        { extern int g_glow;
          ROW(R_GLOW, "Glow", "Light glows: fairies, sparkles, flames, orbs and magic softly light up what is around them. Needs the graphics card.", 1, "%s",
              g_glow == 2 ? "Strong" : g_glow ? "Soft" : "Off"); }
        if (ph) { extern int g_item_icons;
          ROW(R_ITEMICONS, "Item icons", "The items on the Items bar and the item button drawn from the game's own 3D models of them (shaded, outlined) instead of the DS's small pictures.", 1, "%s",
              g_item_icons ? "3D models" : "DS pictures"); }
        ROW(R_FRAMERATE, "Frame rate", "The game draws its 3D 30 times a second; more adds pictures in between (shown 1/30 s later). With V-sync on, choose your monitor's rate.", 1, "%s",
            k_frame_rate_names[g_frame_rate % FR_COUNT]);
        ROW(R_SMOOTH, "Scaling", "Sharp keeps the DS pixels crisp in the two-screen layouts; smooth blends them.", 1, "%s", g_smooth ? "Smooth" : "Sharp");
        ROW(R_MINIMAP, "Corner map", "The small map in the corner while you play (M / R3 also switches).", 1, "%s", single_minimap_hidden() ? "Hidden" : "Shown");
        ROW(R_MINISIZE, "Corner map size", "How big the map in the corner is. The picture behind this menu shows each size as you choose it.", 1, "%s", single_minimap_size_name(g_mini_size));
        ROW(R_TEXPACK, "Texture pack", "Pictures in the textures folder next to the game replace the game's textures.", 1, "%s", g_tex_packs ? "On" : "Off");
        ROW(R_TEXDUMP, "Save textures", "Writes every texture the game draws to textures/dump, to start a texture pack from.", 1, "%s", g_tex_dump ? "On" : "Off");
        ROW(R_FPS, "Frame counter", "Frames per second at the top of the picture, and where each frame's time goes (F10 also switches). The game runs at 60.", 1, "%s", g_show_fps ? "Shown" : "Hidden");
        { extern int g_one_camera;
          ROW(R_ONECAM, "Two-screen scenes", "Scenes the DS shows on both screens. Seam camera: one view aimed where the screens meet. One camera: the lower view widened, with what only the upper screen showed. Two halves: the DS's two pictures joined.", 1, "%s",
              g_one_camera == 2 ? "Seam camera" : g_one_camera ? "One camera" : "Two halves (DS)"); }
        ROW(R_VSYNC, "V-sync", "Each picture waits for the monitor, so the picture never tears. Off: shown at once (a little less delay; may tear).", 1, "%s", g_vsync ? "On" : "Off");
        ROW(R_PRESENT, "Window drawn by", "The graphics card (OpenGL) keeps the 3D picture on the card: the fastest. Compatible is the older way, if the picture looks wrong. Takes effect the next time the game starts.", 1, "%s",
            g_present_gpu == g_gls ? (g_gls ? "Graphics card" : "Compatible") : g_present_gpu ? "Graphics card (after restart)" : "Compatible (after restart)");
        break;
    case TAB_SOUND:
        ROW(R_VOLUME, "Volume", "Everything the game plays. Left / right (or click and drag the bar) in steps of 5; while playing, - and = too.", 1, "%d%%", g_volume);
        v->rows[n - 1].slider = g_volume;
        if (!ph) {   /* Spirit Tracks: music and effects each on their own (st_sound.c) */
            extern int g_snd_music, g_snd_sfx;
            ROW(R_MUSIC, "Music", "The music only (the sound effects stay as they are). Within the volume above.", 1, "%d%%", g_snd_music);
            v->rows[n - 1].slider = g_snd_music;
            ROW(R_SFX, "Sound effects", "Everything but the music: the sword, footsteps, the train, voices. Within the volume above.", 1, "%d%%", g_snd_sfx);
            v->rows[n - 1].slider = g_snd_sfx;
        }
        ROW(R_MUTE, "Sound", "F9 also switches.", 1, "%s", g_mute ? "Muted" : "On");
        ROW(R_MUTEBG, "In the background", "When another window is in front of the game.", 1, "%s", g_mute_bg ? "Mute" : "Keep playing");
        {   /* the real microphone, with a meter to try it: blow across it and the bar should fill */
            char bar[16]; int lv = hostmic_level() / 10, k = 0;
            for (; k < lv && k < 10; k++) bar[k] = '|';
            bar[k] = 0;
            ROW(R_MIC, "Blowing and shouting", ph
                ? "Buttons: hold Blow to blow, mash Action to shout. Microphone: the game also hears your own microphone, as on the DS (blow across it to put out candles, shout when someone asks you to); the buttons still work."
                : "Buttons: hold Blow to blow. Microphone: the game also hears your own microphone, as on the DS (blow across it to play the Spirit Flute, send a whirlwind or blow dust away); the buttons still work.", 1, "%s%s%s",
                !g_mic_on ? "Buttons" : hostmic_active() ? "Microphone" : "Microphone (none found)", g_mic_on && k ? "  " : "", g_mic_on ? bar : "");
            {   /* which microphone: the system's default or one by name (kept by name in settings.ini) */
                const char *ch = hostmic_chosen(), *shown = ch[0] ? ch : "System default";
                char nm[40]; snprintf(nm, sizeof nm, "%s", shown);
                if (strlen(shown) > 36) memcpy(nm + 33, "...", 4);
                ROW(R_MICDEV, "Microphone device", "Which microphone to listen to. System default follows the one your computer uses. Plug a new one in, then pick it here; if the chosen one is missing the default is used.", 1, "%s", nm);
            }
            ROW(R_MICGAIN, "Microphone sensitivity", "How much your microphone is amplified. A breath across it should fill the meter above; raise this if it doesn't, lower it if talking fills it.", 1, "%s",
                g_mic_gain == 0 ? "Low" : g_mic_gain == 1 ? "Normal" : "High");
        }
        break;
    case TAB_CONTROLS:
        if (g_keys_page >= 4) {
            const int *pg = k_pad_pages[g_keys_page - 4];
            int ps = g_prompt_mode == 3 ? 1 : g_prompt_mode == 4 ? 2 : g_prompt_mode == 0 ? dlg_pad_style(dialogue_scheme()) : 0;   /* name style */
            ROW(R_PAGE, "Controller buttons", "Left / right: the other pages. Enter or B: back to the controls.", 1, "page %d of 3", g_keys_page - 3);
            for (int i = 0; pg[i] >= 0; i++)
                ROW(R_BIND, padbind_label(pg[i]), "A (or click), then press the new button; Guide or Esc cancels. An action that had that button gets this one's old button.",
                    0, "%s", g_pcapture == pg[i] ? "press a button..." : padbind_name(pg[i], ps));
            if (g_keys_page == 6) ROW(R_RESETBINDS, "Reset all buttons", "Every button back to how the game came. Back + Start always opens this menu.", 0, "%s", "");
            break;
        }
        if (g_keys_page) {
            const int *pg = k_key_pages[g_keys_page - 1];
            ROW(R_PAGE, "Keyboard keys", "Left / right: the other pages. Enter or Esc: back to the controls.", 1, "page %d of 3", g_keys_page);
            for (int i = 0; pg[i] >= 0; i++)
                ROW(R_BIND, keybind_label(pg[i]), "Enter (or click), then press the new key; Esc cancels. An action that had that key gets this one's old key.",
                    0, "%s", g_capture == pg[i] ? "press a key..." : keybind_names(pg[i]));
            if (g_keys_page == 3) ROW(R_RESETBINDS, "Reset all keys", "Every key back to how the game came.", 0, "%s", "");
            break;
        }
        ROW(R_PROMPTS, "Button prompts", "Which buttons the text and prompts show. Automatic follows what you last pressed. Nintendo: a Switch pad's own letters.", 1, "%s", k_prompts[g_prompt_mode % N_PROMPTS]);
        ROW(R_NSLAYOUT, "Switch pad layout", "Switch pads only. Nintendo style: A (right) does Action and Select, B (bottom) Roll and Back, as on a Switch. Xbox style: as an Xbox pad has them.", 1, "%s", g_ns_layout ? "Nintendo style" : "Xbox style");
        ROW(R_DEADZONE, "Stick dead zone", "How far a stick must move before Link does. Raise it if he drifts.", 1, "%d%%", g_deadzone);
        if (ph) {
            extern int g_direct_move;
            ROW(R_MOVEMENT, "Movement", "Direct: the stick walks Link through the game's own walking: exact directions, quicker stops, quicker Sword and Roll. Simulated touch: an invisible stylus held where the stick points, as up to 0.9.5.", 1, "%s", g_direct_move != 0 ? "Direct" : "Simulated touch");
            ROW(R_SEACAM, "Sea camera", "Which way the right stick (Q / W) turns the camera at sea.", 1, "%s", g_sea_cam_invert ? "Inverted" : "Normal");
            ROW(R_SEACAMSPD, "Sea camera speed", "How fast the camera turns round the ship.", 1, "%d%%", g_sea_cam_speed);
        }
        ROW(R_KEYS, "Keyboard keys", "Choose which key does what. The game's text and prompts name your keys.", 0, "%s", keybind_changed() ? "your own" : "as the game came");
        ROW(R_PADS, "Controller buttons", "Choose which button does what. The game's text and prompts name your buttons.", 0, "%s", padbind_changed() ? "your own" : "as the game came");
        { extern int g_rumble; ROW(R_RUMBLE, "Rumble", ph ? "The controller shakes when Link is hurt and when the ship's cannon fires." : "The controller shakes when Link or the train is hurt.", 1, "%s", g_rumble ? "On" : "Off"); }
        break;
    case TAB_GAMEPLAY:
        ROW(R_TEXTSPD, "Text speed", "How fast messages are written out. The action button still finishes a line at once.", 1, "%s", k_text_speeds[g_text_speed % 3]);
        if (!ph) { extern int g_zelda_drawn;
            ROW(R_ZELDAMOVE, "Phantom Zelda", g_zelda_drawn ? "Default move: press the Zelda key, then steer to draw her path, as on the DS (or hold the key and steer). Let go of the stick and she walks it while you move Link." :
                "Free move: a press of the Zelda key gives her the stick and another gives it back. For puzzles where both must move at once, use Default move.", 1, "%s", g_zelda_drawn ? "Default move" : "Free move");
            { extern int g_train_speed;
              ROW(R_TRAINSPD, "Train speed", "How fast the Spirit Train runs in each gear on the realms' tracks (the Dark Realm and train fights keep the DS speed). Normal is the DS speed.", 1, "%s",
                  g_train_speed >= 200 ? "Faster (2x)" : g_train_speed >= 150 ? "Fast (1.5x)" : "Normal"); } }
        if (ph) {
            ROW(R_PORT, "Leaving port", "Sail straight off (steer with the stick), or draw a route on the chart first as on the DS.", 1, "%s", g_keep_chart ? "Show the route chart" : "Sail straight off");
            ROW(R_SAILSPD, "Sailing speed", "How fast the ship crosses the sea when you sail it. Normal is the DS speed.", 1, "%s",
                g_sail_speed >= 200 ? "Faster (2x)" : g_sail_speed >= 150 ? "Fast (1.5x)" : "Normal");
            ROW(R_TOKTIMER, "Ocean King timer", "Also show the Temple of the Ocean King's sand timer under the hearts (the game shows it on the map).", 1, "%s",
                g_tok_timer_hud ? "Under the hearts too" : "On the map");
            ROW(R_FREECAM, "Free camera", "On land the right stick (I J K L) turns the camera round Link and raises or lowers it. Off keeps the DS view; the camera returns to it in scenes.", 1, "%s", g_free_cam ? "On" : "Off");
        }
        break;
    case TAB_GAME:
        {   /* the chosen slot's picture beside the rows (the resume state's while that row is selected) */
            static char cap[96]; int pk = state_slot(), res = state_resume_available();
            if (res && v->cursor == 1) pk = 10;
            v->pic = state_thumbnail(pk, &v->pw, &v->ph);
            char when[48]; int full = state_info(pk, when, sizeof when);
            if (pk == 10) snprintf(cap, sizeof cap, "Where you quit: %s", when);
            else if (full) snprintf(cap, sizeof cap, "Slot %d: %s", pk + 1, when);
            else snprintf(cap, sizeof cap, "Slot %d", pk + 1);
            v->pic_caption = cap;
        }
        ROW(R_BACK, "Back to the game", "Close this menu (Esc / B also closes it).", 0, "%s", "");
        if (state_resume_available())
            ROW(R_RESUMEQ, "Continue where you quit", "Back to the moment the game was closed last time. Closing the game keeps that moment; saving in the game replaces it.", 0, "%s", "");
        {   static char info[48];
            int full = state_info(state_slot(), info, sizeof info);
            ROW(R_SLOT, "State slot", "Save states keep the moment exactly, also after the game is closed. They never change your save file. F6 / F7 also choose.", 1, "%d", state_slot() + 1);
            ROW(R_SAVESTATE, "Save state", "Keep this moment in the slot above (F5).", 0, "%s", "");
            ROW(R_LOADSTATE, "Load state", "Go back to the moment in the slot above (F8).", 0, "%s", full ? "" : "empty");
        }
        {   static char pv[24];
            if (g_profile_pick == g_profile_now) snprintf(pv, sizeof pv, "%d", g_profile_now);
            else snprintf(pv, sizeof pv, "%d (Enter: switch)", g_profile_pick);
            ROW(R_PROFILE, "Save profile", "Three separate save files, each with the game's two files and its own save states. Switching restarts the game at the title.", 1, "%s", pv);
        }
        ROW(R_IMPORT, "Import a save", "Use a save from another emulator or an Action Replay (.sav, .duc, .dsv) as this profile's save. The old one is kept as a .bak file; the game restarts.", 0, "%s", "");
        ROW(R_DEVTOOLS, "Developer tools", ph ? "A Developer page for testing: go to any island or minigame, get every item, refill."
                                              : "A Developer page for testing: go to any village, sanctuary, temple or boss.", 1, "%s", g_dev_tools ? "Shown" : "Hidden");
        if (ph) {   /* the updater (update.c) */
            const char *update_status(void), *ph_version(void);
            static char uh[160]; snprintf(uh, sizeof uh, "This is version %s. Enter asks GitHub for a newer one; Enter again downloads and installs it (your saves, states and settings stay), then the game restarts.", ph_version());
            ROW(R_UPDATES, "Updates", uh, 0, "%s", update_status());
            ROW(R_AUTOUPDATE, "Look for updates at start", "A quiet check when the game starts; a message says when a new version is out. Nothing is installed without you.", 1, "%s", g_auto_update ? "On" : "Off");
        }
        ROW(R_QUIT, "Quit the game", "Your save is written first. The game itself saves where it always does.", 0, "%s", "");
        break;
    case TAB_DEV:
        ROW(R_GOTO, "Go to", "Enter: travel there now (like going through a door). Left / right: choose the place.", 1, "%s", dev_place_name(g_dev_place));
        if (ph) {
            ROW(R_GIVE, "Give every item", "Sword, shield, boomerang, shovel, bombs, bow, grappling hook, bombchus and hammer, with full ammo.", 0, "%s", "");
            ROW(R_REFILL, "Refill", "Full hearts and ammo, and 500 rupees.", 0, "%s", "");
            ROW(R_EQUIP, "Equip", "Enter: hold this item (as choosing it on the item bar does). Left / right: choose.", 1, "%s", k_dev_items[g_dev_item]);
        }
        break;
    }
#undef ROW
    v->nrows = n;
    /* the corner map's size: preview it in the picture behind the menu (single screen only) */
    v->peek = g_layout == LAYOUT_SINGLE && v->cursor >= 0 && v->cursor < n && g_rid[v->cursor] == R_MINISIZE;
    if (g_cursor_to) { for (int i = 0; i < n; i++) if (g_rid[i] == g_cursor_to) v->cursor = i; g_cursor_to = 0; }
    if (v->cursor >= n) v->cursor = n - 1;
    if (v->cursor < 0) v->cursor = 0;
}
static void menu_backdrop(void);
/* left / right (dir -1 / +1) or select (dir 0: the next value, or the button) */
/* a slider row set from the mouse: x across its track (single.c's g_menu_slider), in steps of 5 */
static void menu_slider_set(int row, float mx) {
    MenuBox b = g_menu_slider[row];
    if (b.w <= 0) return;
    float f = (mx - b.x) / b.w;
    int pct = (int)lrintf((f < 0 ? 0 : f > 1 ? 1 : f) * 20.0f) * 5;
    extern int g_snd_music, g_snd_sfx;
    switch (g_rid[row]) {
    case R_VOLUME: g_volume = pct; if (pct > 0) g_mute = 0; break;   /* (turning it up unmutes) */
    case R_MUSIC: g_snd_music = pct; break;
    case R_SFX: g_snd_sfx = pct; break;
    default: break;
    }
}
static int menu_change(MenuView *v, int dir) {
    int step = dir ? dir : 1, row = v->cursor, id = row >= 0 && row < v->nrows ? g_rid[row] : R_NONE;
    switch (id) {
    case R_LAYOUT: set_layout((g_layout + step + 4) % 4); break;
    case R_WIDE: { int n = (int)(sizeof g_wide_modes / sizeof g_wide_modes[0]); gpu3d_set_wide(g_wide_modes[(wide_index() + step + n) % n].ext); break; }
    case R_FULL: set_fullscreen(!is_fullscreen()); break;
    case R_HDSCALE: { int m = hd_max(); g_hd_scale = (g_hd_scale - 1 + step + m) % m + 1; break; }
    case R_FRAMERATE: g_frame_rate = (g_frame_rate + step + FR_COUNT) % FR_COUNT; break;
    case R_TEXFILTER: { extern int g_tex_filter; g_tex_filter = (g_tex_filter + step + TF_COUNT) % TF_COUNT; break; }
    case R_HD2D: { extern int g_hd2d; g_hd2d = (g_hd2d + step + 3) % 3; break; }
    case R_HD2DSTYLE: { extern int g_hd2d_style; g_hd2d_style = (g_hd2d_style + step + 4) % 4; break; }
    case R_SUN: { extern int g_sun_shadows; g_sun_shadows ^= 1; break; }
    case R_GLOW: { extern int g_glow; g_glow = (g_glow + step + 3) % 3; break; }
    case R_ITEMICONS: { extern int g_item_icons; g_item_icons ^= 1; break; }
    case R_TEXTFONT: { extern int g_text_font; g_text_font ^= 1; break; }
    case R_GL3D: g_gl3d ^= 1; if (g_hd_scale > hd_max()) g_hd_scale = hd_max(); break;
    case R_SMOOTH: g_smooth ^= 1; break;
    case R_MINIMAP: single_set_minimap_hidden(!single_minimap_hidden()); break;
    case R_MINISIZE:   /* left / right stop at the ends; Enter goes round */
        g_mini_size = dir ? clampi(g_mini_size + dir, 0, 4) : (g_mini_size + 1) % 5;
        single_set_minimap_hidden(0);   /* (choosing a size: show it) */
        if (g_layout == LAYOUT_SINGLE) { single_compose(); menu_backdrop(); }   /* the paused picture, redrawn with it */
        break;
    case R_TEXPACK: g_tex_packs ^= 1; break;
    case R_TEXDUMP: g_tex_dump ^= 1; break;
    case R_FPS: g_show_fps ^= 1; break;
    case R_ONECAM: { extern int g_one_camera; g_one_camera = (g_one_camera + 1) % 3; break; }   /* seam camera -> one camera -> two halves */
    case R_VSYNC: g_vsync ^= 1; vsync_apply(); break;
    case R_PRESENT: g_present_gpu ^= 1; break;

    case R_VOLUME: g_volume = dir ? clampi(g_volume + 5 * dir, 0, 100) : (g_volume >= 100 ? 0 : g_volume + 10); if (dir > 0) g_mute = 0; break;
    case R_MUSIC: case R_SFX: {   /* (st_sound.c picks the new value up on the next frame) */
        extern int g_snd_music, g_snd_sfx;
        int *p = id == R_MUSIC ? &g_snd_music : &g_snd_sfx;
        *p = dir ? clampi(*p + 5 * dir, 0, 100) : (*p >= 100 ? 0 : *p + 10);
        break;
    }
    case R_MUTE: g_mute ^= 1; break;
    case R_MUTEBG: g_mute_bg ^= 1; break;
    case R_MIC: g_mic_on ^= 1; hostmic_set(g_mic_on, g_mic_gain); break;
    case R_MICDEV: {   /* through: System default, then each microphone plugged in */
        int n = hostmic_device_count(), cur = 0;
        const char *ch = hostmic_chosen();
        for (int i = 0; i < n && ch[0]; i++) if (!strcmp(hostmic_device_name(i), ch)) cur = i + 1;
        int nx = (cur + step + n + 1) % (n + 1);
        hostmic_choose(nx ? hostmic_device_name(nx - 1) : "");
        break;
    }
    case R_MICGAIN: g_mic_gain = (g_mic_gain + step + 3) % 3; hostmic_set(g_mic_on, g_mic_gain); break;

    case R_PAGE:   /* the key / button pages' first row: left / right turn the page, select goes back */
        if (g_keys_page >= 4) { if (dir) g_keys_page = (g_keys_page - 4 + dir + 3) % 3 + 4; else { g_keys_page = 0; g_cursor_to = R_PADS; } }
        else { if (dir) g_keys_page = (g_keys_page - 1 + dir + 3) % 3 + 1; else { g_keys_page = 0; g_cursor_to = R_KEYS; } }
        return ACT_NONE;
    case R_BIND:
        if (!dir) { if (g_keys_page >= 4) g_pcapture = k_pad_pages[g_keys_page - 4][row - 1]; else g_capture = k_key_pages[g_keys_page - 1][row - 1]; }
        return ACT_NONE;
    case R_RESETBINDS: if (!dir) { if (g_keys_page >= 4) padbind_defaults(); else keybind_defaults(); } return ACT_NONE;
    case R_KEYS: if (!dir) { g_keys_page = 1; v->cursor = 0; } return ACT_NONE;
    case R_PADS: if (!dir) { g_keys_page = 4; v->cursor = 0; } return ACT_NONE;
    case R_PROMPTS: g_prompt_mode = (g_prompt_mode + step + N_PROMPTS) % N_PROMPTS;
        if (g_prompt_mode == 0) { SDL_GameController *pad = NULL; for (int i = 0; i < MAX_PADS && !pad; i++) pad = g_pads[i];
                                  dialogue_set_scheme(g_kbm_used || !pad ? DLG_KBM : pad_scheme(pad)); }
        prompts_apply(); break;
    case R_NSLAYOUT: g_ns_layout ^= 1; padbind_set_ns_layout(g_ns_layout); break;
    case R_DEADZONE: g_deadzone = dir ? clampi(g_deadzone + 4 * dir, 6, 50) : (g_deadzone >= 50 ? 6 : g_deadzone + 4); break;
    case R_MOVEMENT: { extern int g_direct_move; g_direct_move = g_direct_move != 0 ? 0 : 1; } break;
    case R_SEACAM: g_sea_cam_invert ^= 1; break;
    case R_SEACAMSPD: g_sea_cam_speed = dir ? clampi(g_sea_cam_speed + 25 * dir, 25, 250) : (g_sea_cam_speed >= 250 ? 25 : g_sea_cam_speed + 25); break;
    case R_RUMBLE: { extern int g_rumble; g_rumble ^= 1;
        if (g_rumble) for (int i = 0; i < MAX_PADS; i++) if (g_pads[i]) SDL_GameControllerRumble(g_pads[i], 0x8000, 0x8000, 200);   /* a taste */
        break; }

    case R_TEXTSPD: g_text_speed = (g_text_speed + step + 3) % 3; break;
    case R_PORT: g_keep_chart ^= 1; break;
    case R_SAILSPD: { int k = g_sail_speed >= 200 ? 2 : g_sail_speed >= 150 ? 1 : 0; k = (k + step + 3) % 3; g_sail_speed = k == 2 ? 200 : k == 1 ? 150 : 100; break; }
    case R_TRAINSPD: { extern int g_train_speed; int k = g_train_speed >= 200 ? 2 : g_train_speed >= 150 ? 1 : 0; k = (k + step + 3) % 3; g_train_speed = k == 2 ? 200 : k == 1 ? 150 : 100; break; }
    case R_TOKTIMER: g_tok_timer_hud ^= 1; break;
    case R_FREECAM: g_free_cam ^= 1; break;
    case R_ZELDAMOVE: { extern int g_zelda_drawn; g_zelda_drawn ^= 1; break; }

    case R_BACK: return dir ? ACT_NONE : ACT_RESUME;
    case R_RESUMEQ: if (!dir) { state_request(4, 0); return ACT_RESUME; } return ACT_NONE;
    case R_SLOT: state_set_slot(state_slot() + step); return ACT_NONE;
    case R_SAVESTATE: if (!dir) { state_request(1, state_slot()); return ACT_RESUME; } return ACT_NONE;
    case R_LOADSTATE: if (!dir) { state_request(2, state_slot()); return ACT_RESUME; } return ACT_NONE;
    case R_PROFILE:   /* left / right choose, Enter switches */
        if (dir) { g_profile_pick = (g_profile_pick - 1 + dir + 3) % 3 + 1; return ACT_NONE; }
        if (g_profile_pick != g_profile_now) { setting_set_int("save_profile", g_profile_pick); settings_store(); void program_restart(void); program_restart(); }
        return ACT_NONE;
    case R_IMPORT: {
        if (dir) return ACT_NONE;
        int launcher_pick_save(char *out, size_t n), save_import(const char *path, char *msg, size_t n);
        int fs = is_fullscreen(); if (fs) set_fullscreen(0);   /* (the file picker would open behind it) */
        char path[1024], m[200];
        if (!launcher_pick_save(path, sizeof path)) {
            if (fs) set_fullscreen(1);
#ifndef _WIN32
            single_toast("No file picker found (install zenity)");
#endif
            return ACT_NONE;
        }
        int ok = save_import(path, m, sizeof m);
        single_toast(m);
        if (ok) { void program_restart(void), state_forget_resume(void); state_forget_resume(); program_restart(); }
        if (fs) set_fullscreen(1);
        return ACT_NONE;
    }
    case R_DEVTOOLS: g_dev_tools ^= 1; return ACT_NONE;
    case R_UPDATES: {
        if (dir) return ACT_NONE;
        void update_check(void), update_install(void); int update_state(void);
        int st = update_state();
        if (st == 7 /* U_NONE */) return ACT_NONE;
        if (st == 3 /* U_AVAILABLE */) update_install();
        else if (st == 5 /* U_INSTALLED */) { void program_restart(void); program_restart(); }
        else if (st != 1 && st != 4) update_check();
        return ACT_NONE;
    }
    case R_AUTOUPDATE: g_auto_update ^= 1; return ACT_NONE;
    case R_QUIT: return dir ? ACT_NONE : ACT_QUIT;

    case R_GOTO: {
        int np = dev_place_count();
        if (dir) { g_dev_place = (g_dev_place + dir + np) % np; return ACT_NONE; }
        dev_goto(g_dev_place); single_toast("Going there..."); return ACT_RESUME;
    }
    case R_GIVE: if (dir) return ACT_NONE; single_toast(dev_give_items() ? "Every item, with full ammo" : "Load a file first"); return ACT_RESUME;
    case R_REFILL: if (dir) return ACT_NONE; single_toast(dev_refill() ? "Hearts, ammo and rupees refilled" : "Load a file first"); return ACT_RESUME;
    case R_EQUIP:
        if (dir) { g_dev_item = (g_dev_item + dir + DEV_NITEMS) % DEV_NITEMS; return ACT_NONE; }
        single_toast(dev_equip(g_dev_item) ? "Equipped" : "You don't have that item (Give every item first)"); return ACT_RESUME;
    }
    return ACT_NONE;
}

/* ---- the loop: the game is paused while this runs ---- */
static u32 *g_menu_buf; static int g_menu_bw, g_menu_bh;
static u32 *g_menu_back; static int g_menu_backw, g_menu_backh;
static int g_menu_request;

static void menu_backdrop(void) {
    /* the picture the player was looking at */
    int cw, chh; const u32 *cv = g_layout == LAYOUT_SINGLE ? single_canvas(&cw, &chh) : NULL;
    if (cv) {
        free(g_menu_back); g_menu_back = malloc((size_t)cw * chh * 4);
        memcpy(g_menu_back, cv, (size_t)cw * chh * 4); g_menu_backw = cw; g_menu_backh = chh;
    } else {   /* two screens: stacked */
        free(g_menu_back); g_menu_back = malloc(256 * 384 * 4);
        memcpy(g_menu_back, g_screen[0], 256 * 192 * 4); memcpy(g_menu_back + 256 * 192, g_screen[1], 256 * 192 * 4);
        g_menu_backw = 256; g_menu_backh = 384;
    }
}

static const char *g_menu_test; static int g_menu_test_tab;   /* the harness: see frontend_menu_test */
/* mouse positions are in the window's units; the menu is laid out in output pixels */
static void menu_mouse(int *x, int *y, int ow, int oh) {
    if (!g_gls) return;   /* (SDL's renderer has converted them) */
    int ww, wh; SDL_GetWindowSize(g_win, &ww, &wh);
    if (ww > 0 && wh > 0) { *x = *x * ow / ww; *y = *y * oh / wh; }
}
static void menu_run(void) {
    MenuView v; memset(&v, 0, sizeof v);
    g_keys_page = 0; g_capture = g_pcapture = -1;
    static int last_tab;
    v.tab = g_menu_test ? g_menu_test_tab : last_tab;
    if (g_menu_test && getenv("PH_MENUROW")) v.cursor = atoi(getenv("PH_MENUROW"));   /* (the harness: which row is chosen) */
    int test_n = 0;
    menu_backdrop();
    SDL_StartTextInput();
    int ow, oh;
    u32 opened = SDL_GetTicks();
    u32 repeat_at = 0; int held_dir = 0;   /* stick / held D-pad repeat */
    u16 pad_prev = 0;
    int done = 0, act = ACT_NONE;
    MenuBox tabs[6], rows[MENU_MAX_ITEMS], closeb;
    int drag_row = -1;   /* a slider held with the mouse */
    memset(tabs, 0, sizeof tabs); memset(rows, 0, sizeof rows); memset(&closeb, 0, sizeof closeb);
    if (g_audio) SDL_ClearQueuedAudio(g_audio);
    while (!done) {
        menu_rows(&v);
        int move = 0, change = 0, select = 0, back = 0, tabd = 0;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT: settings_store(); quit_game(); done = 1; break;
            case SDL_CONTROLLERAXISMOTION:
                if (g_pcapture >= 0 && ev.caxis.value > 20000 &&
                    (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) {
                    padbind_assign(g_pcapture, ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? PS_LT : PS_RT);
                    g_pcapture = -1;
                }
                break;
            case SDL_KEYDOWN:
                if (g_pcapture >= 0) { if (!ev.key.repeat) g_pcapture = -1; break; }
                if (g_capture >= 0) {   /* a new key for an action */
                    if (ev.key.repeat) break;
                    SDL_Keycode k = ev.key.keysym.sym;
                    if (k != SDLK_ESCAPE && keybind_bindable(k)) keybind_assign(g_capture, k);
                    g_capture = -1;
                    break;
                }
                if (ev.key.repeat && ev.key.keysym.sym != SDLK_UP && ev.key.keysym.sym != SDLK_DOWN &&
                    ev.key.keysym.sym != SDLK_LEFT && ev.key.keysym.sym != SDLK_RIGHT) break;
                if (steam_ghost_key(ev.key.keysym.sym)) break;
                scheme_from_kbm();
                switch (ev.key.keysym.sym) {
                case SDLK_UP: move = -1; break;
                case SDLK_DOWN: move = 1; break;
                case SDLK_LEFT: change = -1; break;
                case SDLK_RIGHT: change = 1; break;
                case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: select = 1; break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_LSHIFT: back = 1; break;
                case SDLK_q: case SDLK_PAGEUP: tabd = -1; break;
                case SDLK_e: case SDLK_PAGEDOWN: case SDLK_TAB: tabd = 1; break;
                case SDLK_F11: set_fullscreen(!is_fullscreen()); break;
                default: break;
                }
                break;
            case SDL_CONTROLLERDEVICEADDED: pad_open(ev.cdevice.which); break;
            case SDL_CONTROLLERDEVICEREMOVED: pad_close(ev.cdevice.which); break;
            case SDL_CONTROLLERBUTTONDOWN:
                g_pad_activity_frame = (u32)g_frames;
                if (g_capture >= 0) { g_capture = -1; break; }
                ev.cbutton.button = (Uint8)pad_btn(SDL_GameControllerFromInstanceID(ev.cbutton.which), ev.cbutton.button);   /* (the Nintendo layout) */
                if (g_pcapture >= 0) {   /* a new button for an action */
                    if (ev.cbutton.button != SDL_CONTROLLER_BUTTON_GUIDE && ev.cbutton.button < PS_LT) padbind_assign(g_pcapture, ev.cbutton.button);
                    g_pcapture = -1;
                    break;
                }
                if (g_prompt_mode == 0) scheme_from_pad(SDL_GameControllerFromInstanceID(ev.cbutton.which));
                switch (ev.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_DPAD_UP: move = -1; break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: move = 1; break;
                case SDL_CONTROLLER_BUTTON_DPAD_LEFT: change = -1; break;
                case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: change = 1; break;
                case SDL_CONTROLLER_BUTTON_A: select = 1; break;
                case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_START: case SDL_CONTROLLER_BUTTON_GUIDE: case SDL_CONTROLLER_BUTTON_BACK: back = 1; break;
                case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: tabd = -1; break;
                case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: tabd = 1; break;
                default: break;
                }
                break;
            case SDL_MOUSEMOTION: {
                menu_mouse(&ev.motion.x, &ev.motion.y, ow, oh);
                SDL_Rect r = fit(0, 0, ow ? ow : 1, oh ? oh : 1, g_menu_bw, g_menu_bh);
                float mx = (float)(ev.motion.x - r.x) * g_menu_bw / (r.w ? r.w : 1), my = (float)(ev.motion.y - r.y) * g_menu_bh / (r.h ? r.h : 1);
                if (drag_row >= 0 && (ev.motion.state & SDL_BUTTON_LMASK)) { menu_slider_set(drag_row, mx); break; }
                drag_row = -1;
                for (int i = 0; i < v.nrows; i++)
                    if (mx >= rows[i].x && mx < rows[i].x + rows[i].w && my >= rows[i].y && my < rows[i].y + rows[i].h) v.cursor = i;
                break;
            }
            case SDL_MOUSEBUTTONUP: if (ev.button.button == SDL_BUTTON_LEFT) drag_row = -1; break;
            case SDL_MOUSEBUTTONDOWN: {
                if (g_capture >= 0 || g_pcapture >= 0) { g_capture = g_pcapture = -1; break; }
                if (ev.button.button != SDL_BUTTON_LEFT) { if (ev.button.button == SDL_BUTTON_RIGHT) back = 1; break; }
                scheme_from_kbm();
                menu_mouse(&ev.button.x, &ev.button.y, ow, oh);
                SDL_Rect r = fit(0, 0, ow ? ow : 1, oh ? oh : 1, g_menu_bw, g_menu_bh);
                float mx = (float)(ev.button.x - r.x) * g_menu_bw / (r.w ? r.w : 1), my = (float)(ev.button.y - r.y) * g_menu_bh / (r.h ? r.h : 1);
#define IN(b) (mx >= (b).x && mx < (b).x + (b).w && my >= (b).y && my < (b).y + (b).h)
                extern MenuBox g_menu_board;
                if (IN(closeb) || !IN(g_menu_board)) back = 1;   /* the x, or anywhere outside the board */
                for (int i = 0; i < v.ntabs; i++) if (IN(tabs[i])) { v.tab = i; v.cursor = 0; g_keys_page = 0; }
                for (int i = 0; i < v.nrows; i++) if (IN(rows[i])) {
                    v.cursor = i;
                    MenuBox t = g_menu_slider[i];
                    if (t.w > 0 && mx >= t.x - rows[i].h * 0.4f && mx <= t.x + t.w + rows[i].h * 0.4f) {   /* on the slider's bar */
                        drag_row = i; menu_slider_set(i, mx);
                        continue;
                    }
                    /* the left third of a value row steps back, the rest forward */
                    if (v.rows[i].arrows) change = mx < rows[i].x + rows[i].w * 0.62f ? 1 : 1;
                    else select = 1;
                    if (v.rows[i].arrows && mx > rows[i].x + rows[i].w * 0.55f && mx < rows[i].x + rows[i].w * 0.72f) change = -1;
                }
#undef IN
                break;
            }
            case SDL_MOUSEWHEEL: move = ev.wheel.y > 0 ? -1 : ev.wheel.y < 0 ? 1 : 0; break;
            default: break;
            }
        }
        /* sticks: up / down / left / right with repeat */
        {
            int dir = 0;   /* 1 up 2 down 3 left 4 right */
            for (int i = 0; i < MAX_PADS; i++) if (g_pads[i]) {
                float lx = axis(g_pads[i], SDL_CONTROLLER_AXIS_LEFTX), ly = axis(g_pads[i], SDL_CONTROLLER_AXIS_LEFTY);
                if (fabsf(ly) > 0.6f && fabsf(ly) > fabsf(lx)) dir = ly < 0 ? 1 : 2;
                else if (fabsf(lx) > 0.6f) dir = lx < 0 ? 3 : 4;
            }
            u32 now = SDL_GetTicks();
            if (dir && (dir != held_dir || (s32)(now - repeat_at) >= 0)) {
                repeat_at = now + (dir != held_dir ? 380 : 110);
                if (dir == 1) move = -1; else if (dir == 2) move = 1; else if (dir == 3) change = -1; else change = 1;
            }
            held_dir = dir;
        }
        (void)pad_prev;
        if (tabd) { v.tab = (v.tab + tabd + NTABS) % NTABS; v.cursor = 0; g_keys_page = 0; }
        if (back && g_keys_page) { back = 0; g_cursor_to = g_keys_page >= 4 ? R_PADS : R_KEYS; g_keys_page = 0; }   /* Esc / B on a key page: back to Controls */
        if (move) v.cursor = (v.cursor + move + v.nrows) % (v.nrows ? v.nrows : 1);
        if (change) menu_change(&v, change);
        if (select) act = menu_change(&v, 0);
        if (back || act == ACT_RESUME) done = 1;
        if (act == ACT_QUIT) { settings_store(); quit_game(); done = 1; }   /* the next frame keeps the moment and exits */
        if (SDL_GetTicks() - opened < 250 && back) done = 0;   /* the key that opened it, still bouncing */
        /* draw */
        out_size(&ow, &oh);
        int bh = oh > 1080 ? 1080 : oh < 360 ? 360 : oh, bw = bh * 16 / 9;
        if (ow * 9 < oh * 16) bw = bh * ow / (oh ? oh : 1);   /* narrow window: use its shape */
        if (bw != g_menu_bw || bh != g_menu_bh) {
            free(g_menu_buf); g_menu_buf = malloc((size_t)bw * bh * 4); g_menu_bw = bw; g_menu_bh = bh;
        }
        tex_size(T_MENU, bw, bh);
        v.appear = (SDL_GetTicks() - opened) / 160.0f;
        menu_rows(&v);
        single_menu_draw(g_menu_buf, bw, bh, g_menu_back, g_menu_backw, g_menu_backh, &v, tabs, rows, &closeb);
        tex_put(T_MENU, 0, 0, bw, bh, g_menu_buf, bw);
        frame_clear(ow, oh);
        SDL_Rect dst = fit(0, 0, ow, oh, bw, bh);
        tex_draw(T_MENU, 0, 0, (float)bw, (float)bh, (float)dst.x, (float)dst.y, (float)dst.w, (float)dst.h, 0, 255, 1);
        if (g_menu_test && ++test_n >= 3 && v.appear >= 1.5f) {   /* the harness: this picture (opened fully), as the window has it, and out */
            u32 *buf = malloc((size_t)ow * oh * 4);
            int write_png(const char *p, const u32 *argb, int w, int h);
            if (buf && frame_read(buf, ow, oh)) write_png(g_menu_test, buf, ow, oh);
            free(buf);
            done = 1;
        }
        frame_show();
        SDL_Delay(14);
    }
    if (g_menu_test) { g_next_tick = SDL_GetPerformanceCounter(); return; }
    last_tab = v.tab;
    if (!assist_name_entry()) SDL_StopTextInput();
    settings_store();
    /* the keys and buttons that closed the menu must not reach the game */
    g_kb_assist = (AssistInput){0}; g_host_keys = 0x3FF; g_host_ext = 0x7F; g_kb_arrows = 0; g_kb_fold = 0;
    g_esc_since = 0;
    g_next_tick = SDL_GetPerformanceCounter();
}

/* the harness: the menu drawn over the current frame into a PNG (no window needed) */
void frontend_menu_preview(const char *path, int tab, int cursor) {
    MenuView v; memset(&v, 0, sizeof v);
    if (tab % NTABS_ALL == TAB_DEV) g_dev_tools = 1;
    v.tab = tab_shown(tab % NTABS_ALL); v.cursor = cursor; v.appear = 1;
    if (tab >= 20 && tab < 26) { v.tab = tab_shown(TAB_CONTROLS); g_keys_page = tab - 20 + 1; }   /* 20..22: the key pages, 23..25: the controller pages */
    if (cursor < 0 && g_keys_page >= 4) { v.cursor = -cursor; g_pcapture = k_pad_pages[g_keys_page - 4][-cursor - 1]; }
    else if (cursor < 0) { v.cursor = -cursor; g_capture = k_key_pages[g_keys_page ? g_keys_page - 1 : 0][-cursor - 1]; }   /* waiting for a key */
    menu_rows(&v);
    g_keys_page = 0; g_capture = g_pcapture = -1;
    menu_backdrop();
    int bw = 1280, bh = 720;
    u32 *buf = malloc((size_t)bw * bh * 4);
    for (int i = 0; i < 24; i++)   /* (the size preview eases in over a few frames: let it settle) */
        single_menu_draw(buf, bw, bh, g_menu_back, g_menu_backw, g_menu_backh, &v, NULL, NULL, NULL);
    int write_png(const char *p, const u32 *argb, int w, int h);
    write_png(path, buf, bw, bh);
    free(buf);
}

/* the harness, with a window: the real menu, opened on a page, its third picture read
 * back from the window into a PNG, and closed again */
void frontend_menu_test(const char *path, int tab) {
    if (g_headless || !g_win) return;
    g_menu_test = path; g_menu_test_tab = tab_shown(tab % NTABS_ALL);
    menu_run();
    g_menu_test = NULL;
}
