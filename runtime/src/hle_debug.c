/* Debug and harness hooks on game functions (see recomp/hle.txt). */
#include "rt.h"
#include "region.h"

void f_ov004_02100bec_orig(Cpu *c), f_ov004_02100c6c_orig(Cpu *c), hle_load_dest_orig(Cpu *c);

/* Loading mode, start of a course load: r0 = loader, [r0+0x28]+4 = destination record.
 * PH_LOADLOG prints it. (The harness warp rewrites the record earlier, as soon as the
 * game writes it: see control.c.) */
void hle_load_dest(Cpu *c) {
    u32 src = rd32(c->r[0] + 0x28) + 4;
    if (getenv("PH_LOADLOG")) {
        fprintf(stderr, "[load] f%llu dest @%08x:", (unsigned long long)g_frames, src);
        for (int i = 0; i < 20; i++) fprintf(stderr, " %02x", rd8(src + i));
        fprintf(stderr, "\n");
    }
    RGN(f_ov004_02100bec_orig, f_ov004_02100c6c_orig, hle_load_dest_orig, hle_load_dest_orig)(c);
}

void f_main_0202d3b8_orig(Cpu *c), f_main_0202d3bc_orig(Cpu *c), hle_load_file_orig(Cpu *c);
void hle_load_file(Cpu *c) {
    static int on = -1; if (on < 0) on = getenv("PH_FILELOG") != NULL;
    if (on) {
        char path[128]; int i = 0;
        for (; i < 127; i++) { path[i] = (char)rd8(c->r[2] + i); if (!path[i]) break; }
        path[i] = 0;
        fprintf(stderr, "[file] f%llu %s (r0 %08x r1 %08x r3 %08x)\n", (unsigned long long)g_frames, path, c->r[0], c->r[1], c->r[3]);
    }
    RGN(f_main_0202d3b8_orig, f_main_0202d3bc_orig, hle_load_file_orig, hle_load_file_orig)(c);
}

/* Harness "goto C M E": a course change requested the way a door does it (the
 * adventure flow, *027E0D38: when +0x14 is 1 through 0207b55c with its +0x28,
 * otherwise through 02100a60 with itself; both take an exit record: +0 course,
 * +0xC -2, +0x12 map, +0x13 entrance). Run at the end of the adventure mode's
 * update (GameModeAdventure vfunc_0c, ov009 02112f74), so the game is between
 * actions. */
int g_goto_pending, g_goto_course, g_goto_map, g_goto_ent;
int g_tele_pending, g_tele_pos[3];
int g_spawn_pending, g_spawn_pos[3]; u32 g_spawn_type, g_spawn_ref;   /* harness "spawn" */
int g_partner_req = -1;   /* harness "partner": character | immediate << 8 */   /* harness "teleport" (q12 world units) */
void f_ov009_02112f74_orig(Cpu *c), f_ov009_02112ff4_orig(Cpu *c), hle_adv_update_orig(Cpu *c);
void hle_adv_update(Cpu *c) {
    RGN(f_ov009_02112f74_orig, f_ov009_02112ff4_orig, hle_adv_update_orig, hle_adv_update_orig)(c);
    { void assist_shop_prices(Cpu *); assist_shop_prices(c); }   /* (the shop ledger's prices) */
    if (g_tele_pending) {   /* harness "teleport X Y Z": PlayerLinkBase::Teleport (vtable +0x34) */
        g_tele_pending = 0;
        u32 pl = rd32(0x027E0FC8u), vt = pl >= 0x02000000u && pl < 0x02400000u ? rd32(pl) : 0;
        u32 fn = vt >= 0x02000000u && vt < 0x02400000u ? rd32(vt + 0x34) : 0;
        if (fn >= 0x01FF8000u && fn < 0x02400000u) {
            u32 save[16]; memcpy(save, c->r, sizeof save);
            u32 sp = (c->r[13] - 0x60) & ~7u, v = sp + 0x20;
            wr32(v, (u32)g_tele_pos[0]); wr32(v + 4, (u32)g_tele_pos[1]); wr32(v + 8, (u32)g_tele_pos[2]);
            wr32(sp, 0); wr32(sp + 4, 0);   /* (param4, param5) */
            c->r[13] = sp; c->r[0] = pl; c->r[1] = v; c->r[2] = 0; c->r[3] = 0;
            rt_call(c, fn);
            fprintf(stderr, "[teleport] f%llu -> %d %d %d (r0 %u)\n", (unsigned long long)g_frames, g_tele_pos[0], g_tele_pos[1], g_tele_pos[2], c->r[0]);
            memcpy(c->r, save, sizeof save);
        }
    }
    if (g_spawn_pending) {   /* harness "spawn TYPE X Y Z": ActorSpawner::Spawn (ov000 020c3fe8) with default options
                              * (ActorSpawnOptions' constructor, ov000 020c32e8), as the game spawns a bombchu */
        g_spawn_pending = 0;
        u32 sp_obj = rd32(0x027E0FE8u);
        if (sp_obj >= 0x02000000u && sp_obj < 0x02400000u) {
            u32 save[16]; memcpy(save, c->r, sizeof save);
            u32 sp = (c->r[13] - 0xA0) & ~7u, pos = sp + 0x10, opt = sp + 0x20, ref = sp + 0x50;
            wr32(pos, (u32)g_spawn_pos[0]); wr32(pos + 4, (u32)g_spawn_pos[1]); wr32(pos + 8, (u32)g_spawn_pos[2]);
            for (int k = 0; k < 0x2C; k += 4) wr32(opt + k, 0);
            wr32(opt + 0x1C, 0xFFFFFFFFu); wr32(opt + 0x20, 0xFFFFFFFFu);
            wr32(ref, 0xFFFFFFFFu); wr32(ref + 4, 0xFFFFFFFFu);
            c->r[13] = sp; c->r[0] = opt; rt_call(c, RGN(0x020C32E8u, 0x020C3348u, 0x020C2C40u, 0x020C41FCu));
            wr32(opt + 0x1C, 1);
            c->r[13] = sp; wr32(sp, ref);
            c->r[0] = sp_obj; c->r[1] = g_spawn_type; c->r[2] = pos; c->r[3] = opt;
            rt_call(c, RGN(0x020C3FE8u, 0x020C4048u, 0x020C3940u, 0x020C4EFCu));
            g_spawn_ref = rd32(ref);
            fprintf(stderr, "[spawn] f%llu %08x -> %d ref %08x\n", (unsigned long long)g_frames, g_spawn_type, (int)c->r[0], g_spawn_ref);
            memcpy(c->r, save, sizeof save);
        }
    }
    if (g_partner_req >= 0) {   /* harness "partner N [now]": PlayerLink::vfunc_7c(character, immediate) */
        int ch = g_partner_req & 0xFF, now = g_partner_req >> 8; g_partner_req = -1;
        u32 pl = rd32(0x027E0FC8u), vt = pl >= 0x02000000u && pl < 0x02400000u ? rd32(pl) : 0;
        u32 fn = vt >= 0x02000000u && vt < 0x02400000u ? rd32(vt + 0x7C) : 0;
        if (fn >= 0x01FF8000u && fn < 0x02400000u) {
            u32 save[16]; memcpy(save, c->r, sizeof save);
            c->r[13] = (c->r[13] - 0x40) & ~7u; c->r[0] = pl; c->r[1] = (u32)ch; c->r[2] = (u32)now;
            rt_call(c, fn);
            memcpy(c->r, save, sizeof save);
            fprintf(stderr, "[partner] f%llu -> %d now %d (fn %08x)\n", (unsigned long long)g_frames, ch, now, fn);
        }
    }
    if (!g_goto_pending) return;
    g_goto_pending = 0;
    u32 g = rd32(0x027E0D38);
    if (g < 0x02000000 || g >= 0x02400000) return;
    u32 save[16]; memcpy(save, c->r, sizeof save);
    u32 sp = (c->r[13] - 0x40) & ~7u, ex = sp + 0x10;
    for (int i = 0; i < 24; i++) wr8(ex + i, 0);
    wr32(ex + 0, (u32)g_goto_course); wr32(ex + 0xC, 0xFFFFFFFEu);
    wr8(ex + 0x12, (u8)g_goto_map); wr8(ex + 0x13, (u8)g_goto_ent);
    c->r[13] = sp; c->r[1] = ex; c->r[2] = 1;
    if (rd32(g + 0x14) == 1) { c->r[0] = rd32(g + 0x28); rt_call(c, RGN(0x0207b55cu, 0x0207b5bcu, 0x0207B234u, 0x0207C0DCu)); }
    else { c->r[0] = g; rt_call(c, RGN(0x02100a60u, 0x02100ae0u, 0x021000C0u, 0x02101A80u)); }
    fprintf(stderr, "[goto] f%llu course %d map %d entrance %d\n", (unsigned long long)g_frames, g_goto_course, g_goto_map, g_goto_ent);
    memcpy(c->r, save, sizeof save);
}
