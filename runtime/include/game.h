/* NitroSDK addresses the runtime's thread code needs, per game.
 * Phantom Hourglass: USA, SHA1 4c8f52dd...
 * Spirit Tracks:     USA Rev 1, SHA1 9953bce6... (the playtester's cartridge; the decomp's
 *                    data is for Rev 0 and is mapped across by tools/rev1). */
#pragma once

extern int g_game_ph;

/* ITCM literal in OS_IrqHandler_ThreadSwitch holding &OSi_ThreadInfo
 * ({u16 isNeedRescheduling, u16 irqDepth, OSThread *current, ...}).
 * ST: the handler is itcm 01ffbdc8; the literal holds 027e0860 (decomp: ThreadInfo). */
#define GAME_THREAD_INFO (g_game_ph ? 0x01ffa634u : 0x01ffbf18u)
/* literal in OS_LoadContext holding the address of CP_RestoreContext
 * (ST: OS_LoadContext main 02027144, CP_RestoreContext 0202e548) */
#include "region.h"
#define GAME_CP_RESTORE_LIT (g_game_ph ? RGN(0x0200dd90u, 0x0200dd90u, 0x0200dd90u, 0x0200d31cu) : 0x02027184u)   /* (PH Korea: 0200d2dc +0x40) */
