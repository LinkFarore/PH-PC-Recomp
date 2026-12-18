/* Phantom Hourglass's item pictures on the touch screen (a hash of the sprite's picture, assist.c icons_frame), the
 * item-get model each shows (Player/get/<model>.nsbmd) and the turn that poses it like the DS's drawing (radians:
 * yaw, pitch, roll) with how much of its square it fills. Found with PH_ICONDUMP=1 on the Items bar. */
#define DEG(d) ((d) * 0.017453293f)
{0x557c06a74941b3deull, "gd_boomerang", DEG(0), DEG(70), DEG(-65), 0.92f},
{0x29554c625d9b3ad4ull, "gd_bomb", DEG(0), DEG(15), DEG(0), 0.88f},
{0x54455b995d42b5e0ull, "gd_bow", DEG(0), DEG(0), DEG(0), 0.92f},
{0x1a10855cf5cb12fdull, "gd_bomchu", DEG(20), DEG(20), DEG(0), 0.90f},
{0xb177ffb17f08bdc6ull, "gd_rope", DEG(0), DEG(0), DEG(0), 0.90f},
{0x551b7cfae8e793c8ull, "gd_ham", DEG(0), DEG(0), DEG(0), 0.92f},
{0x53f05ec7e7ce3134ull, "gd_scp", DEG(0), DEG(0), DEG(-30), 0.92f},
{0x6c9497cc7707080aull, "gd_rev_binY", DEG(0), DEG(0), DEG(0), 0.88f},   /* a bottle of yellow potion */
{0xfbfd25a130b99918ull, "gd_rev_bin", DEG(0), DEG(0), DEG(0), 0.88f},    /* red potion */
{0x4161fca22b1c1a1bull, "gd_rev_binP", DEG(0), DEG(0), DEG(0), 0.88f},   /* purple potion (the empty bottle keeps the DS picture) */
#undef DEG
