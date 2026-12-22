/* What the presentation and controls need to know about the game, per game
 * (runtime/src/gamestate.c). The core runtime never reads game memory directly;
 * single.c / assist.c ask here. Phantom Hourglass and Spirit Tracks answer from
 * their own memory layouts (g_game_ph picks). */
#pragma once
#include "arm.h"

enum { GS_LOADING = 0, GS_STARTUP = 1, GS_ADVENTURE = 2, GS_FILESELECT = 3, GS_OTHER = 4 };

int gs_mode(void);                    /* GS_* (PH: gGame +0 as is; ST: from the game-mode object) */
const char *gs_course(void);          /* the current course's name ("" when none) */
int gs_course_is(const char *name);
u32 gs_scene_key(void);               /* changes when the course or its map/room changes */
int gs_msg_halted(void);              /* a message holds the game (PH: MessageManager +4) */
u32 gs_title_object(void);            /* PH: the title-screen object (0 when not alive); ST: 0 */
int gs_ui_mode(void);
int gs_ui_changing(void);
int gs_ui_change(int *from, int *to);   /* a UI change under way: from / to (-1 none), 0 when none */   /* ST: a touch-screen UI change is in progress */                 /* PH: the touch-screen mode word (1 = play); ST: 1 in adventure */
int gs_scene(void);                   /* ST: the scene index (SceneIndex_*), -1 none; PH: -1 */
int gs_is_train(void);                /* ST: a train scene (course type 2/4) */
