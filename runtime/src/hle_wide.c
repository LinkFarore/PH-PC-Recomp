/* Widescreen support hooks into the game (see recomp/hle.txt).
 *
 * The overworld map draws only the map tiles inside a rectangle found by
 * unprojecting the screen corners (x = 0 and 255) onto the ground
 * (ov000:0208a404 -> itcm:01ffb7ec), padded by one tile. In widescreen the picture
 * extends past those corners, so objects there popped in late. While the bounds
 * routine runs, the corner x coordinates are moved out by the extension width. */
#include "rt.h"
#include "region.h"

extern int g_wide_ext;
static int g_in_bounds;

void f_ov000_0208a404_orig(Cpu *c), f_ov000_0208a464_orig(Cpu *c), hle_map_view_bounds_orig(Cpu *c);
void f_itcm_01ffb7ec_orig(Cpu *c), hle_screen_to_world_orig(Cpu *c);

void hle_map_view_bounds(Cpu *c) {
    g_in_bounds = 1;
    RGN(f_ov000_0208a404_orig, f_ov000_0208a464_orig, hle_map_view_bounds_orig, hle_map_view_bounds_orig)(c);
    g_in_bounds = 0;
}

void hle_screen_to_world(Cpu *c) {
    int wide3d_ext(void); int ext = wide3d_ext();
    if (g_in_bounds && ext > 0) {
        s32 x = (s32)c->r[0];
        if (x == 0) c->r[0] = (u32)-ext;
        else if (x == 0xFF) c->r[0] = (u32)(0xFF + ext);
    }
    RGN(f_itcm_01ffb7ec_orig, f_itcm_01ffb7ec_orig, f_itcm_01ffb7ec_orig, hle_screen_to_world_orig)(c);   /* (Korea: itcm 01ffb8b0) */
}
