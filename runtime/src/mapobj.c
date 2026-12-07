/* What a map object is.
 *
 * Map objects (signs, pots, rocks, chests, doors, ... everything the map file places
 * that isn't an actor) live in the object manager (*027E0F68: +0xC array, +0x10
 * count); each knows its tile (+0x14/+0x15) and position (+0x18), but its kind only
 * through its class. The map file (Map/<course>/mapNN.bin: an LZ10 NARC holding a
 * BPAM file whose MPOB section lists the objects: type, tile x, tile z, params) gives
 * the type, which is the same number everywhere in the game. Objects are matched to
 * the entries by tile, against the course's map file that matches best. */
#include "rt.h"
#include "romfs.h"

#define G_MAPMANAGER 0x027E0E60u
#define G_OBJMGR     0x027E0F68u

static int in_ram(u32 a) { return a >= 0x02000000u && a < 0x02400000u; }

typedef struct { u8 type, tx, tz; } Ent;
typedef struct { Ent *e; int n, idx; } MapList;   /* idx: the NN of mapNN.bin */
static MapList g_maps[64];
static int g_nmaps;
static char g_course[17];

static void free_maps(void) {
    for (int i = 0; i < g_nmaps; i++) free(g_maps[i].e);
    g_nmaps = 0;
}

static void load_map(const char *name, void *ctx) {
    (void)ctx;
    if (strncmp(name, "map", 3) || g_nmaps >= 64) return;
    char path[96]; snprintf(path, sizeof path, "Map/%s/%s", g_course, name);
    u32 n; const u8 *raw = romfs_file(path, &n);
    if (!raw) return;
    u32 dn = 0; u8 *d = lz10_decode(raw, n, &dn);
    const u8 *nd = d ? d : raw; u32 nn = d ? dn : n;
    int cnt = narc_count(nd, nn);
    for (int i = 0; i < cnt; i++) {
        u32 fs; const u8 *f = narc_member(nd, nn, i, &fs);
        if (!f || fs < 0x28 || memcmp(f, "BPAM", 4)) continue;
        for (u32 p = 0x20; p + 8 <= fs;) {
            u32 sz; memcpy(&sz, f + p + 4, 4);
            if (!memcmp(f + p, "BOPM", 4) && p + 12 <= fs) {
                u16 k; memcpy(&k, f + p + 8, 2);
                MapList *m = &g_maps[g_nmaps++];
                m->e = calloc(k ? k : 1, sizeof(Ent)); m->n = 0; m->idx = atoi(name + 3);
                for (u32 j = 0; j < k && p + 12 + 28 * (j + 1) <= fs; j++) {
                    const u8 *q = f + p + 12 + 28 * j;
                    m->e[m->n++] = (Ent){q[0], q[4], q[5]};
                }
                break;
            }
            if (sz < 8) break;
            p += sz;
        }
        break;
    }
    free(d);
}

/* per object: its address, class and tile when typed, and the type */
typedef struct { u32 obj, vt; u16 tile; s16 type; } Typed;
static Typed g_typed[512];
static int g_ntyped;
static u32 g_sig;

static void retype(void) {
    g_ntyped = 0;
    u32 mgr = rd32(G_OBJMGR);
    if (!in_ram(mgr)) return;
    u32 arr = rd32(mgr + 0xC), n = rd32(mgr + 0x10);
    if (!in_ram(arr) || n > 512) return;
    /* the map the course's grid says Link is on (Course +0x1C grid x/y, +0x20
     * mMapGrid[x][y] = map file number); floors of one dungeon can share most of
     * their layout, so matching by tiles alone can pick a sibling floor. Otherwise
     * (or if it matches badly) the course's map file whose entries match the most */
    u32 mm = rd32(G_MAPMANAGER), c = in_ram(mm) ? rd32(mm) : 0;
    int want = -1;
    if (in_ram(c)) {
        int gx = rd8(c + 0x1C), gy = rd8(c + 0x1D);
        if (gx < 10 && gy < 10) { int v = rd8(c + 0x20 + (u32)(gx * 10 + gy)); if (v != 0xFF) want = v; }
    }
    int best = -1, best_sc = 0;
    for (int m = 0; m < g_nmaps; m++) {
        int sc = 0;
        for (u32 i = 0; i < n; i++) {
            u32 o = rd32(arr + 4 * i);
            if (!in_ram(o)) continue;
            u8 tx = rd8(o + 0x14), tz = rd8(o + 0x15);
            for (int k = 0; k < g_maps[m].n; k++) if (g_maps[m].e[k].tx == tx && g_maps[m].e[k].tz == tz) { sc++; break; }
        }
        if (sc > best_sc) { best_sc = sc; best = m; }
    }
    for (int m = 0; m < g_nmaps; m++) {
        if (g_maps[m].idx != want) continue;
        int sc = 0;
        for (u32 i = 0; i < n; i++) {
            u32 o = rd32(arr + 4 * i);
            if (!in_ram(o)) continue;
            u8 tx = rd8(o + 0x14), tz = rd8(o + 0x15);
            for (int k = 0; k < g_maps[m].n; k++) if (g_maps[m].e[k].tx == tx && g_maps[m].e[k].tz == tz) { sc++; break; }
        }
        if (sc * 2 >= best_sc) best = m;   /* the grid's map unless it plainly doesn't fit */
    }
    static u8 used[2048];
    if (best >= 0) memset(used, 0, sizeof used);
    for (u32 i = 0; i < n && g_ntyped < 512; i++) {
        u32 o = rd32(arr + 4 * i);
        if (!in_ram(o)) continue;
        u8 tx = rd8(o + 0x14), tz = rd8(o + 0x15);
        int type = -1;
        if (best >= 0) {
            const MapList *m = &g_maps[best];
            /* the first unused entry on that tile (entries keep the objects' order) */
            for (int k = 0; k < m->n && k < 2048; k++)
                if (!used[k] && m->e[k].tx == tx && m->e[k].tz == tz) { type = m->e[k].type; used[k] = 1; break; }
        }
        g_typed[g_ntyped++] = (Typed){o, rd32(o), (u16)(tx | tz << 8), (s16)type};
    }
    /* objects the map file didn't place (spawned later): by class */
    for (int i = 0; i < g_ntyped; i++) {
        if (g_typed[i].type >= 0) continue;
        for (int j = 0; j < g_ntyped; j++)
            if (g_typed[j].type >= 0 && g_typed[j].vt == g_typed[i].vt) { g_typed[i].type = g_typed[j].type; break; }
    }
}

void mapobj_frame(void) {
    u32 mm = rd32(G_MAPMANAGER);
    if (!in_ram(mm)) return;
    u32 c = rd32(mm);
    if (!in_ram(c)) return;
    char name[17];
    for (int i = 0; i < 16; i++) name[i] = (char)rd8(c + 0xC + (u32)i);
    name[16] = 0;
    for (int i = 0; name[i]; i++) if (!(name[i] == '_' || (name[i] >= 'a' && name[i] <= 'z') || (name[i] >= '0' && name[i] <= '9'))) return;
    if (!name[0]) return;
    if (strcmp(name, g_course)) {
        free_maps();
        memcpy(g_course, name, sizeof g_course);
        char dir[40]; snprintf(dir, sizeof dir, "Map/%s", name);
        romfs_list(dir, load_map, NULL);
        g_sig = 0;
    }
    u32 mgr = rd32(G_OBJMGR);
    u32 sig = 0;
    if (in_ram(mgr)) {
        u32 arr = rd32(mgr + 0xC), n = rd32(mgr + 0x10);
        sig = arr * 31u + n * 7u + rd8(c + 0x1C) * 131u + rd8(c + 0x1D) * 1031u;
        if (in_ram(arr) && n) sig ^= rd32(arr) * 17u ^ rd32(arr + 4 * (n - 1)) * 13u;
    }
    if (sig != g_sig) { g_sig = sig; retype(); }
}

int mapobj_type(u32 obj) {
    for (int i = 0; i < g_ntyped; i++)
        if (g_typed[i].obj == obj) {
            if (g_typed[i].vt != rd32(obj)) return -1;   /* freed / reused */
            return g_typed[i].type;
        }
    return -1;
}
