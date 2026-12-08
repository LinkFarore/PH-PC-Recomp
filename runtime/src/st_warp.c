/* Spirit Tracks: scene log and test warp (harness only; does nothing unless asked).
 *
 * Every scene change goes through UnkStruct_027e09a4::func_ov001_020b6924(const
 * EntranceInfo *next, bool) (the request: decides which overlays change, then calls
 * the loader func_ov001_020b6758 with the same EntranceInfo); the first load of a
 * game mode calls the loader directly. ov001 Rev 0 020b6904 / 020b6738, Rev 1 020b6944 / 020b6778
 * (recomp/hle_st*.txt); the originals are called by hook name (<hook>_orig), the same in both.
 *
 * EntranceInfo (decomp include/Unknown/UnkStruct_027e09a4.hpp):
 *   +0 s32 sceneIndex (Course/Course.hpp SceneIndex_*), +4, +8, +0xA u8 roomIndex
 *   (0xFF = the course's default), +0xB u8 spawnIndex, +0xC bool isCS,
 *   +0xD u8, +0xE u8 csIndex (0xFF none), +0xF, +0x10, +0x11, +0x12 u16; size 0x14.
 *
 *   ST_SCENELOG=1                      prints every request / load
 *   ST_WARP=scene,room,spawn[,frame]   from that frame on (default 0), the next scene
 *                                      request or load goes there instead (no cutscene)
 *                                      - once */
#include "rt.h"

void hle_st_scene_request_orig(Cpu *c);
void hle_st_scene_load_orig(Cpu *c);

static int g_log_on = -1;
static int g_w_scene = -1, g_w_room, g_w_spawn, g_w_done;
static u64 g_w_frame;

static void init(void) {
    if (g_log_on >= 0) return;
    g_log_on = getenv("ST_SCENELOG") != NULL;
    const char *w = getenv("ST_WARP");
    unsigned long long fr = 0;
    if (w && sscanf(w, "%d,%d,%d,%llu", &g_w_scene, &g_w_room, &g_w_spawn, &fr) >= 3) g_w_frame = fr;
    else g_w_scene = -1;
}

static void show(const char *what, u32 e) {
    fprintf(stderr, "[scene] f%llu %s scene %d room %u spawn %u cs %u/%u\n", (unsigned long long)g_frames, what,
            (int)rd32(e), rd8(e + 0xA), rd8(e + 0xB), rd8(e + 0xC), rd8(e + 0xE));
}

static void maybe_warp(u32 e) {
    if (g_w_scene < 0 || g_w_done || g_frames < g_w_frame) return;
    wr32(e, (u32)g_w_scene);
    wr8(e + 0xA, (u32)g_w_room); wr8(e + 0xB, (u32)g_w_spawn);
    wr8(e + 0xC, 0); wr8(e + 0xE, 0xFF);
    fprintf(stderr, "[warp] f%llu -> scene %d room %d spawn %d\n", (unsigned long long)g_frames, g_w_scene, g_w_room, g_w_spawn);
}

/* control command "stwarp S R P": the next scene request or load goes there (again) */
void st_warp_arm(int scene, int room, int spawn) {
    init();
    g_w_scene = scene; g_w_room = room; g_w_spawn = spawn; g_w_done = 0; g_w_frame = 0;
}
void st_scenelog(int on) { init(); g_log_on = on; }

void hle_st_scene_request(Cpu *c) {
    init();
    u32 e = c->r[1];
    maybe_warp(e);
    if (g_log_on) show("request", e);
    hle_st_scene_request_orig(c);
}

void hle_st_scene_load(Cpu *c) {
    init();
    u32 e = c->r[1];
    maybe_warp(e);
    if (g_log_on) show("load", e);
    int armed = g_w_scene >= 0 && !g_w_done && g_frames >= g_w_frame;
    hle_st_scene_load_orig(c);
    if (armed) g_w_done = 1;
}


/* Spirit Tracks' adventure update (ov017 020bb640, UnkStruct_027e09a4::func_ov017_020bb660,
 * once per game frame while playing): the port's own work that must happen in the game's
 * context runs after it. */
#define ST_UI_MGR 0x0204a068u   /* UnkStruct_0204a088 *: +0 current touch-screen UI, +4 / +8 a change in progress */
void hle_st_adv_update_orig(Cpu *c);
int g_st_map_exit_req;   /* (single.c / assist / harness) leave the map view */
static void st_call3(Cpu *c, u32 fn, u32 a0, u32 a1, u32 a2, u32 sp) {
    u32 save[16]; memcpy(save, c->r, sizeof save);
    c->r[13] = sp; c->r[0] = a0; c->r[1] = a1; c->r[2] = a2;
    rt_call(c, fn);
    memcpy(c->r, save, sizeof save);
}
static void st_call(Cpu *c, u32 fn, u32 a0, u32 a1) { st_call3(c, fn, a0, a1, 0, (c->r[13] - 0x40) & ~7u); }

/* st_goto: go somewhere now, as a door does (the settings menu's Developer page): a door
 * hands its EntranceInfo to the warp handler (func_ov000_02071000, Rev 0 02070fe0: the
 * scene's UnkStruct_WarpUnk1 at UnkStruct_027e09a4 +0x58, the entrance, a transition
 * type; UnkStruct_027e09a4::func_ov000_02070bd0 builds one the same way with type 7), which
 * schedules the change for the end of the frame */
static int g_goto = -1, g_goto_room, g_goto_spawn;
void st_goto(int scene, int room, int spawn) { g_goto = scene; g_goto_room = room; g_goto_spawn = spawn; }
void hle_st_adv_update(Cpu *c) {
    u32 self = c->r[0];
    hle_st_adv_update_orig(c);
    if (g_goto >= 0) {
        u32 obj = rd32(0x027E09A4u), warp = obj >= 0x02000000u && obj < 0x02400000u ? rd32(obj + 0x58) : 0;
        if (warp >= 0x02000000u && warp < 0x02400000u) {
            u32 sp = (c->r[13] - 0x100) & ~7u, e = sp + 0x40;
            for (int i = 0; i < 0x14; i += 4) wr32(e + i, 0);
            wr32(e, (u32)g_goto); wr8(e + 0xA, (u32)g_goto_room); wr8(e + 0xB, (u32)g_goto_spawn);
            wr8(e + 0xC, 0); wr8(e + 0xE, 0xFF);   /* (no cutscene) */
            fprintf(stderr, "[goto] f%llu scene %d room %d spawn %d\n", (unsigned long long)g_frames, g_goto, g_goto_room, g_goto_spawn);
            st_call3(c, g_gen_rom_version == 1 ? 0x02071014u : 0x02070fe0u, warp, e, 7, sp);
        }
        g_goto = -1;
        (void)self;
        return;
    }
    u32 ui = rd32(ST_UI_MGR);
    if (ui < 0x02000000u || ui >= 0x02400000u) { g_st_map_exit_req = 0; return; }
    int cur = (int)rd32(ui), pend = (int)rd32(ui + 4) != -1 || (int)rd32(ui + 8) != -1;
    /* g_st_map_exit_req: leave the map view (touch-screen UI 2) the way its own exit does
     * (ov006 020b68bc: UnkStruct_0204a088::func_ov000_020611fc back to the field UI) */
    if (g_st_map_exit_req && cur == 2 && !pend) {
        g_st_map_exit_req = 0;
        st_call(c, 0x020611dcu, ui, 1);
        fprintf(stderr, "[map] f%llu leaving the map view\n", (unsigned long long)g_frames);
    } else if (cur != 2) g_st_map_exit_req = 0;
}
