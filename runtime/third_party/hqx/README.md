# hqx (HQ2x / HQ3x / HQ4x)

From https://github.com/grom358/hqx (commit a1c7d415f4bb7b947c4c2e47faf220b0148f4bac), by Maxim Stepin
(the original hq2x/hq3x/hq4x, 2003) and Cameron Zemek (2010). Licence: GNU LGPL 2.1 or later (`COPYING`).
Used by `runtime/src/texfilter.c` to upscale the game's 3D textures (Settings > Display > Texture filter).

Changes made for PH-PC-Recomp (2026-12-07):
- `common.h`: `rgb_to_yuv()` computes the value instead of reading the 64 MB `RGBtoYUV` table (same
  formula as the original `hqxInit()`); `Diff()` and the neighbour pattern in `hq2x.c` / `hq3x.c` / `hq4x.c`
  also treat a large alpha difference as a difference (`alpha_diff()`).
- `hqx.h`: no DLL import/export or `__stdcall`: the functions are built into the program.
- `hqx.c` (the table, `hqxInit()`, the command-line tool) is not used and not included.
