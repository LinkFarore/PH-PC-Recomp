/* In-game text for the PC controls (runtime/src/dialogue.c). */
#pragma once
#include "arm.h"

enum { DLG_KBM, DLG_XBOX, DLG_PS, DLG_NS };   /* control schemes the text is written for (NS: Nintendo Switch labels) */
/* a pad scheme's button-name style for padbind.c: 0 Xbox, 1 PlayStation, 2 Nintendo */
static inline int dlg_pad_style(int scheme) { return scheme == DLG_PS ? 1 : scheme == DLG_NS ? 2 : 0; }
void dialogue_set_scheme(int scheme);  /* the frontend: the device the player last used */
int dialogue_scheme(void);
/* the message a text address lies in (MsgProc +0x12C); -1 if none. *file: its file's name */
int dialogue_message_at(u32 addr, const char **file);
/* the latest message the game looked up in FILE, if within max_age frames (text: UTF-8, '\n'
 * between lines, "\x01" + digit at a colour change); its index or -1 */
int dialogue_recent(const char *file, int max_age, char *out, int max);
u64 dialogue_recent_frame(const char *file);   /* the frame of that lookup (0: none) */
int dialogue_rule_mentions(const char *file, int msg, const char *token);
void dialogue_frame(void);             /* once a frame: follow a change of scheme */
