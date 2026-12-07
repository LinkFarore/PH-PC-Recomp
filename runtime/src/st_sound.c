/* Spirit Tracks: separate Music and Sound effects volumes (Settings > Sound).
 *
 * The game plays everything through Nintendo's NNS sound library. Each sound runs on one of 16
 * low-level sequence players; the library works out each player's volume every frame (a sum of
 * decibel values: the sound's own, the player's, fades) and sends it with SND_SetPlayerVolume when
 * it changes (NNSi_SndPlayerMain, main 0x020031bc; the last value sent is kept at +0x3E of the
 * library's player record). Music is started as a plain sequence (the SDAT's player 0 and the
 * jingle players); sound effects come from sequence archives, through StartSeqArc. So:
 *   - NNSi_SndPlayerStartSeq (main 0x020032c8; r0 = the player record, +0x3C = its low-level
 *     number) tags the low-level player as effects when it is called from StartSeqArc (returning
 *     to 0x02004cf8), else as music;
 *   - SND_SetPlayerVolume (main 0x0202a34c; r0 = low-level number, r1 = decibels x 10) gets the
 *     slider's own decibel value added, from the library's own table (0x02042bd4: 128 entries,
 *     0 = silent (-32768), 127 = 0 dB), so the sliders sound like the game's own volume steps;
 *   - streamed audio (NNS_SndStrmSetVolume, main 0x020067b4; r1 = decibels x 10) counts as music.
 * When a slider moves, the library's "last sent" values are spoiled so it sends them again.
 * Addresses are the same in Rev 0 and Rev 1. The tags live in the save states (this file is
 * inside the copied range); the slider values are settings (settings.c) and are not. */
#include "rt.h"
#include "game.h"

extern int g_snd_music, g_snd_sfx;   /* 0..100 (settings.c) */

#define ST_DB_TABLE     0x02042BD4u   /* s16[128]: volume 0..127 -> decibels x 10 */
#define ST_SEQ_LIST     0x020453E0u   /* NNSFndList of the active sequence players */
#define ST_STRM_PLAYERS 0x0204658Cu   /* 4 stream players, 0x174 bytes each; +0x15C the last volume sent */
#define ST_FROM_SEQARC  0x02004CF8u   /* NNSi_SndPlayerStartSeq's return address in StartSeqArc */

static u8 g_snd_kind[16];   /* per low-level player: 0 music, 1 sound effects */
static int g_snd_applied_music = 100, g_snd_applied_sfx = 100;   /* what the library has been sent with */

static s32 st_db(int pct) {
    if (pct >= 100) return 0;
    if (pct <= 0) return -32768;
    return (s16)rd16(ST_DB_TABLE + 2u * (u32)((pct * 127 + 50) / 100));
}
static u32 st_add_db(u32 v, int pct) {
    s32 x = (s32)v + st_db(pct);
    if (x < -32768) x = -32768;
    if (x > 32767) x = 32767;
    return (u32)x;
}

void hle_st_seq_start_orig(Cpu *c);
void hle_st_seq_start(Cpu *c) {
    u32 rec = c->r[0], from = c->r[14];
    hle_st_seq_start_orig(c);
    u32 no = rd8(rec + 0x3C);
    if (no < 16) g_snd_kind[no] = from == ST_FROM_SEQARC;
}

void hle_st_player_volume_orig(Cpu *c);
void hle_st_player_volume(Cpu *c) {
    u32 no = c->r[0] & 15;
    c->r[1] = st_add_db(c->r[1], g_snd_kind[no] ? g_snd_sfx : g_snd_music);
    hle_st_player_volume_orig(c);
}

void hle_st_strm_volume_orig(Cpu *c);
void hle_st_strm_volume(Cpu *c) {
    c->r[1] = st_add_db(c->r[1], g_snd_music);
    hle_st_strm_volume_orig(c);
}

/* the sliders moved (or a save state brought back older "last sent" values): have the library
 * send every player's volume again on its next update */
static void st_sound_resend(void) {
    u32 head = rd32(ST_SEQ_LIST), off = rd16(ST_SEQ_LIST + 10);
    for (int n = 0; head && n < 32; n++) {
        wr16(head + 0x3E, 0x7FFE);                 /* (never a real sum: they top out at 0 dB) */
        head = rd32(head + off + 4);               /* NNSFndLink: prev, next */
    }
    for (u32 i = 0; i < 4; i++) wr32(ST_STRM_PLAYERS + i * 0x174u + 0x15C, 0x7FFE);
}

/* once a frame while Spirit Tracks runs (main.c) */
void st_sound_frame(void) {
    if (g_game_ph) return;
    if (g_snd_applied_music == g_snd_music && g_snd_applied_sfx == g_snd_sfx) return;
    g_snd_applied_music = g_snd_music; g_snd_applied_sfx = g_snd_sfx;
    st_sound_resend();
}
