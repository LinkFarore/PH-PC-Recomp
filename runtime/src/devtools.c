/* Developer tools (the settings menu's Developer page, when switched on): go
 * anywhere, give every item, refill. For testing items and minigames; nothing here
 * runs unless the player asks for it. */
#include "rt.h"
#include "devtools.h"

#define G_ITEMMANAGER   0x027E0FB4u   /* ItemManager*: +0x128 item flags (4 words), +0xB0 ammo (u16[11]*), +0xB4 upgrade levels */
#define G_PLAYERMANAGER 0x027E0FBCu   /* PlayerManager*: +0 max health, +2 health (quarter hearts) */
static int in_ram(u32 a) { return a >= 0x02000000u && a < 0x02400000u; }

/* names as the islands are known; the course name in brackets is the game's */
const DevPlace k_dev_places[] = {
    {"Mercay Island", 11, 0, 0}, {"Isle of Ember", 13, 0, 0}, {"Isle of Gust", 14, 0, 0},
    {"Molida Island", 12, 0, 0}, {"Goron Island", 16, 0, 0}, {"Isle of Frost", 15, 0, 0},
    {"Isle of Ruins", 18, 0, 0}, {"Cannon Island", 20, 0, 0}, {"Isle of the Dead", 21, 0, 0},
    {"Bannan Island", 19, 0, 0}, {"Zauz's Island", 22, 0, 0}, {"Spirit Island", 23, 0, 0},
    {"Harrow Island", 24, 0, 0}, {"Maze Island", 25, 0, 0}, {"Uncharted Island", 26, 0, 0},
    {"Dee Ess Island", 27, 0, 0}, {"Temple of the Ocean King", 38, 0, 0},
    {"At sea", 0, 0, 1}, {"Cannon game (sea)", 1, 0, 0}, {"Fishing (sea)", 2, 0, 0}, {"Salvage Arm (sea)", 3, 0, 0},
};
const int k_dev_nplaces = (int)(sizeof k_dev_places / sizeof k_dev_places[0]);

/* Spirit Tracks: the places by scene (decomp include/Course/Course.hpp); the realms'
 * overworlds are left out until going straight to one works */
static const struct { const char *name; int scene; } k_st_places[] = {
    {"Aboda Village", 47}, {"Hyrule Castle", 40}, {"Castle Town", 41}, {"Tower of Spirits", 19},
    {"Whittleton", 42}, {"Forest Sanctuary", 48}, {"Forest Temple", 25}, {"Stagnox", 30},
    {"Rabbit Haven", 62}, {"Trading Post", 55}, {"Bridge Worker's House", 54},
    {"Anouki Village", 43}, {"Snow Sanctuary", 49}, {"Snow Temple", 26}, {"Fraaz", 31}, {"Icy Spring", 53},
    {"Papuchia Village", 44}, {"Pirate Hideout", 58}, {"Ocean Sanctuary", 50}, {"Ocean Temple", 27}, {"Phytops", 32},
    {"Goron Village", 45}, {"Goron Target Range", 60}, {"Dark Ore Mine", 61}, {"Fire Sanctuary", 51}, {"Fire Temple", 28}, {"Cragma", 33},
    {"Sand Sanctuary", 52}, {"Sand Temple", 29}, {"Skeldritch", 34}, {"Byrne", 35},
};
int dev_place_count(void) { return g_game_ph ? k_dev_nplaces : (int)(sizeof k_st_places / sizeof k_st_places[0]); }
const char *dev_place_name(int i) {
    if (i < 0 || i >= dev_place_count()) return "";
    return g_game_ph ? k_dev_places[i].name : k_st_places[i].name;
}
void dev_goto(int i) {
    extern int g_goto_pending, g_goto_course, g_goto_map, g_goto_ent;
    if (!g_game_ph) {
        if (i < 0 || i >= dev_place_count()) return;
        void st_goto(int, int, int); st_goto(k_st_places[i].scene, 255, 0);
        return;
    }
    if (i < 0 || i >= k_dev_nplaces) return;
    g_goto_course = k_dev_places[i].course; g_goto_map = k_dev_places[i].map; g_goto_ent = k_dev_places[i].entrance;
    g_goto_pending = 1;
}
static const u16 k_max_bombs[3] = {10, 20, 30}, k_max_arrows[3] = {20, 30, 50}, k_max_chus[3] = {10, 20, 30};
static int fill_ammo(u32 im) {
    u32 ammo = rd32(im + 0xB0);
    if (!in_ram(ammo)) return 0;
    u32 lv[3] = {rd16(im + 0xB6), rd16(im + 0xB4), rd16(im + 0xB8)};   /* bomb bag, quiver, bombchu bag */
    for (int k = 0; k < 3; k++) if (lv[k] > 2) lv[k] = 2;
    u32 f = rd32(im + 0x128);
    if (f & (1u << 4)) wr16(ammo + 4 * 2, k_max_bombs[lv[0]]);
    if (f & (1u << 5)) wr16(ammo + 5 * 2, k_max_arrows[lv[1]]);
    if (f & (1u << 7)) wr16(ammo + 7 * 2, k_max_chus[lv[2]]);
    return 1;
}
/* sword, shield, boomerang, shovel, bombs, bow, grappling hook, bombchus, hammer */
int dev_give_items(void) {
    u32 im = rd32(G_ITEMMANAGER);
    if (!in_ram(im)) return 0;
    wr32(im + 0x128, rd32(im + 0x128) | 0x1FF);
    u32 ammo = rd32(im + 0xB0);
    if (in_ram(ammo)) { static const int one[] = {0, 1, 2, 3, 6, 8}; for (int k = 0; k < 6; k++) if (!rd16(ammo + one[k] * 2)) wr16(ammo + one[k] * 2, 1); }
    fill_ammo(im);
    return 1;
}
int dev_refill(void) {
    u32 pm = rd32(G_PLAYERMANAGER), im = rd32(G_ITEMMANAGER);
    int ok = 0;
    if (in_ram(pm)) { wr16(pm + 2, rd16(pm)); ok = 1; }
    if (in_ram(im)) { fill_ammo(im); u32 r = rd16(im + 0x22); wr16(im + 0x22, r + 500 > 9999 ? 9999 : r + 500); ok = 1; }
    return ok;
}
/* equip an item as the item bar does (ItemManager::SetEquippedItem: the previous one
 * kept, the load timer set; the game then loads the item's overlay and model) */
const char *const k_dev_items[DEV_NITEMS] = {"Boomerang", "Shovel", "Bombs", "Bow", "Grappling hook", "Bombchus", "Hammer"};
int dev_equip(int k) {
    u32 im = rd32(G_ITEMMANAGER);
    if (!in_ram(im) || k < 0 || k >= DEV_NITEMS) return 0;
    int flag = k + 2;
    if (!(rd32(im + 0x128) & (1u << flag))) return 0;
    wr32(im + 4, rd32(im)); wr32(im, (u32)flag); wr16(im + 0x20, 2);
    return 1;
}
