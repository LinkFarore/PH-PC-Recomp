/* Game state for the presentation and controls, per game (include/gamestate.h).
 *
 * Phantom Hourglass (USA): the reads single.c / assist.c always did.
 * Spirit Tracks (USA Rev 0 = the decomp's "usa", and Rev 1): from zeldaret/st:
 *   gGame               main 02049A0C  +0 the current GameModeBase*
 *   game-mode vtables   Rev 0: title 020C5A48, file select 020D1D6C, adventure 020D7B48
 *                       (decomp _ZTV19GameModeTitleScreen 020c5a40 etc., +8 = the object's vtable pointer)
 *                       Rev 1: 020C5A88, 020D1DAC, 020D7C68 (read from the running game)
 *   data_027e09a4       DTCM 027E09A4  -> UnkStruct_027e09a4: +0 EntranceInfo of the
 *                       current scene (+0 s32 sceneIndex, +0xA room)
 *   course list         ROM Course/courselist.clb (decomp tools/courselist.py): 16-byte
 *                       header (+8 count), entries {u32 size, char name[16], u32,
 *                       u8 type (unk_10), u8 numRooms, ...}; scene index = entry index */
#include "rt.h"
#include "gamestate.h"
#include "romfs.h"

static int ptr_ok(u32 p) { return p >= 0x02000000u && p < 0x02400000u; }

/* ------------------------------------------------------------ Spirit Tracks */
#define ST_MAX_COURSES 160
static char st_names[ST_MAX_COURSES][17];
static u8 st_types[ST_MAX_COURSES];
static int st_ncourses = -1;

static void st_load_courses(void) {
    if (st_ncourses >= 0) return;
    st_ncourses = 0;
    u32 n = 0;
    const u8 *d = romfs_file("Course/courselist.clb", &n);
    if (!d || n < 16) return;
    u32 count; memcpy(&count, d + 8, 4);
    u32 o = 16;
    for (u32 i = 0; i < count && i < ST_MAX_COURSES && o + 0x28 <= n; i++) {
        u32 size; memcpy(&size, d + o, 4);
        memcpy(st_names[i], d + o + 4, 16); st_names[i][16] = 0;
        st_types[i] = d[o + 0x14];
        st_ncourses = (int)i + 1;
        if (size < 0x28) break;
        o += size;
    }
}

static int st_mode(void) {
    u32 m = rd32(0x02049A0Cu);
    if (!ptr_ok(m)) return GS_LOADING;
    static const u32 vt[2][3] = { { 0x020C5A48u, 0x020D1D6Cu, 0x020D7B48u },     /* Rev 0 */
                                  { 0x020C5A88u, 0x020D1DACu, 0x020D7C68u } };   /* Rev 1 */
    const u32 *v = vt[g_gen_rom_version == 1];
    u32 t = rd32(m);
    if (t == v[0]) return GS_STARTUP;     /* GameModeTitleScreen (the attract scenes too) */
    if (t == v[1]) return GS_FILESELECT;  /* GameModeFileSelect */
    if (t == v[2]) return GS_ADVENTURE;   /* GameModeAdventure */
    return GS_OTHER;
}
static int st_scene(void) {
    u32 s = rd32(0x027E09A4u);
    if (!ptr_ok(s)) return -1;
    int i = (int)rd32(s);
    return i >= 0 && i < ST_MAX_COURSES ? i : -1;
}

/* ------------------------------------------------------------ both */
int gs_mode(void) { return g_game_ph ? (int)rd32(0x027E0618) : st_mode(); }

const char *gs_course(void) {
    static char ph[17];
    if (g_game_ph) {
        u32 mm = rd32(0x027E0E60), c = ptr_ok(mm) ? rd32(mm) : 0;
        if (!ptr_ok(c)) return "";
        for (int i = 0; i < 16; i++) { ph[i] = (char)rd8(c + 0xC + i); if (!ph[i]) break; }
        ph[16] = 0;
        return ph;
    }
    st_load_courses();
    int i = st_scene();
    return i >= 0 && i < st_ncourses ? st_names[i] : "";
}
int gs_course_is(const char *name) { return !strcmp(gs_course(), name); }

u32 gs_scene_key(void) {
    if (g_game_ph) {
        u32 mm = rd32(0x027E0E60);
        return ptr_ok(mm) ? rd32(mm + 0xC) ^ (rd32(mm + 0x1C) << 8) : 0;
    }
    u32 s = rd32(0x027E09A4u);
    return ptr_ok(s) ? (rd32(s) + 1) ^ ((u32)rd8(s + 0xA) << 8) : 0;
}

int gs_msg_halted(void) { return g_game_ph ? rd8(0x027E0C68 + 4) != 0 : 0; }

u32 gs_title_object(void) {
    if (!g_game_ph) return 0;
    u32 t = rd32(0x027E0E20);
    return ptr_ok(t) ? t : 0;
}

/* the touch-screen UI: PH's mode word at 0x027E077C; ST's UnkStruct_0204a088 (pointer at
 * 0x0204A068): +0 the current UI (an index into a table of 23 touch-screen overlays, ov000
 * 020b1d54: index i loads overlay table[i] + 1), +4 / +8 a change in progress (-1 none);
 * -1 while changing. ST values seen: 1 field (ov005), 2 map view (ov006) */
int gs_ui_mode(void) {
    if (g_game_ph) return (int)rd32(0x027E077Cu);
    u32 ui = rd32(0x0204A068u);
    if (ui < 0x02000000u || ui >= 0x02400000u) return 0;
    return (int)rd32(ui);
}
int gs_ui_changing(void) {
    if (g_game_ph) return 0;
    u32 ui = rd32(0x0204A068u);
    if (ui < 0x02000000u || ui >= 0x02400000u) return 0;
    return (int)rd32(ui + 4) != -1 || (int)rd32(ui + 8) != -1;
}

int gs_scene(void) { return g_game_ph ? -1 : st_scene(); }

int gs_is_train(void) {
    if (g_game_ph) return 0;
    st_load_courses();
    int i = st_scene();
    return i >= 0 && i < st_ncourses && (st_types[i] == 2 || st_types[i] == 4);
}
