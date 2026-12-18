/* The PH-specific runtime layers (assist, dialogue, widescreen map culling, harness
 * hooks) call the original translations of the Phantom Hourglass functions they
 * wrap. Spirit Tracks doesn't wrap those addresses (recomp/hle.txt), so these weak
 * stand-ins only satisfy the linker; they are never reached while g_game_ph is 0.
 * (Plain definitions: MinGW's linker doesn't resolve weak ones across objects; remove a
 * line here if Spirit Tracks ever wraps the same address.)
 * This file is in the runtime's fixed core (runtime/link_order.mk): a line added here moves the core's code and stops
 * earlier save states from loading in the Spirit Tracks build. New stubs go in ph_orig_stubs_late.c, which links with
 * the movable part. */
#include "rt.h"
#ifdef GAME_ST   /* (built with -DGAME_ST: the Spirit Tracks tree) */
#define STUB(n) void n(Cpu *c) { (void)c; DIE("%s: Phantom Hourglass hook reached in Spirit Tracks\n", #n); }
STUB(f_main_0203b220_orig)
STUB(f_ov000_0208a404_orig)
STUB(f_itcm_01ffb7ec_orig)
STUB(f_ov009_02112f74_orig)
STUB(f_ov004_02100bec_orig)
STUB(f_main_0202d3b8_orig)
STUB(f_main_020372ac_orig)
STUB(f_main_02037214_orig)
STUB(f_ov000_0209d504_orig)
STUB(f_ov000_02087040_orig)
STUB(f_ov000_020b0aac_orig)
STUB(f_ov000_020b1270_orig)
STUB(f_ov000_020b02c8_orig)
STUB(f_ov000_020b02ec_orig)
#endif
