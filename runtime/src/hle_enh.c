/* Enhancements (the settings menu's Gameplay page) that change how the game itself
 * runs, through wrapped game functions (recomp/hle.txt). */
#include "rt.h"
#include "region.h"

/* Text speed. The message window types its text a step at a time: each update calls
 * this step (UnkStruct_020397f8::vfunc_18) once, which writes the next characters.
 * Faster text runs the step again while the window is still typing (+0x122). */
int g_text_speed;   /* 0 normal, 1 fast (2 steps), 2 faster (3 steps) */
void f_main_0203b220_orig(Cpu *c), f_main_0203b264_orig(Cpu *c), hle_msg_step_orig(Cpu *c);
void hle_msg_step(Cpu *c) {
    u32 self = c->r[0];
    u32 save[16]; memcpy(save, c->r, sizeof save);
    RGN(f_main_0203b220_orig, f_main_0203b264_orig, hle_msg_step_orig, hle_msg_step_orig)(c);
    for (int k = 0; k < g_text_speed; k++) {
        if (self < 0x02000000u || self >= 0x02400000u || !rd8(self + 0x122)) break;
        /* only plain characters: control codes (pauses, page ends, events: 0x1A),
         * line breaks and the end are left to the game's own pace */
        u32 p = rd32(self + 0x12C);
        u16 ch = rd16(p), nx = rd16(p + 2);
        if (ch < 0x20 || ch == 0x1A || nx < 0x20 || nx == 0x1A) break;
        u32 ret = c->r[0];
        memcpy(c->r, save, sizeof save);
        RGN(f_main_0203b220_orig, f_main_0203b264_orig, hle_msg_step_orig, hle_msg_step_orig)(c);
        (void)ret;
    }
}

/* Spirit Tracks: the message window writes one character per call of its character step
 * (ov000 020686b8, Rev 0 = Rev 1: the window at r0, +0xC the next character; a 0 ends the
 * text, 0x1A a code, 0x0A a line break; returns non-zero at the end). Faster text writes
 * the next plain characters in the same call, as many more as the setting asks; codes,
 * line breaks and the end keep the game's own pace. (What a step returns is the drawn glyph's, not "done".) */
void hle_st_msg_char_orig(Cpu *c);
void hle_st_msg_char(Cpu *c) {
    u32 self = c->r[0];
    u32 save[16]; memcpy(save, c->r, sizeof save);
    hle_st_msg_char_orig(c);
    u32 ret = c->r[0];
    for (int k = 0; k < g_text_speed; k++) {
        if (self < 0x02000000u || self >= 0x02400000u) break;
        u32 p = rd32(self + 0xC);
        if (p < 0x02000000u || p >= 0x02400000u) break;
        u16 ch = rd16(p), nx = rd16(p + 2);
        if (ch < 0x20 || ch == 0x1A || nx < 0x20 || nx == 0x1A) break;
        memcpy(c->r, save, sizeof save);
        hle_st_msg_char_orig(c);
        ret = c->r[0];
    }
    c->r[0] = ret;
}
