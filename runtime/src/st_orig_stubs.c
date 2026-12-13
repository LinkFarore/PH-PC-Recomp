/* The Spirit Tracks harness hooks (st_warp.c) call the original translations of the
 * Spirit Tracks functions they wrap. Phantom Hourglass doesn't wrap those addresses
 * (recomp/hle.txt), so these stand-ins only satisfy the linker; they are never reached
 * while g_game_ph is 1. The mirror of ph_orig_stubs.c: a build has one or the other
 * (-DGAME_ST picks Spirit Tracks). */
#include "rt.h"
#ifndef GAME_ST
#define STUB(n) void n(Cpu *c) { (void)c; DIE("%s: Spirit Tracks hook reached in Phantom Hourglass\n", #n); }
STUB(hle_st_scene_request_orig)
STUB(hle_st_scene_load_orig)
STUB(hle_st_adv_update_orig)
STUB(hle_st_no_touch_orig)
STUB(hle_st_seq_start_orig)
STUB(hle_st_player_volume_orig)
STUB(hle_st_strm_volume_orig)
STUB(hle_st_bmg_entry_orig)
STUB(hle_st_msg_char_orig)
STUB(hle_st_zelda_step_orig)
STUB(hle_st_zelda_pathdraw_orig)
STUB(hle_st_zelda_pathmark_orig)
#endif
