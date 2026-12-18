/* More stand-ins for the Phantom Hourglass functions the PH-specific layers wrap (see ph_orig_stubs.c), added after
 * Spirit Tracks v0.9.3. This file links with the movable part (runtime/link_order.mk), so adding a line here leaves the
 * runtime's fixed core, and with it earlier save states, alone. Never reached while g_game_ph is 0. */
#include "rt.h"
#ifdef GAME_ST   /* (built with -DGAME_ST: the Spirit Tracks tree) */
#define STUB(n) void n(Cpu *c) { (void)c; DIE("%s: Phantom Hourglass hook reached in Spirit Tracks\n", #n); }
STUB(f_ov000_02087070_orig)   /* (PH item 109: the camera's side planes, assist.c) */
#else
typedef int ph_orig_stubs_late_unused;   /* (an object with nothing in it in the Phantom Hourglass tree) */
#endif
