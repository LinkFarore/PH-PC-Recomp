# Third-party parts

| Part | Used for | Licence |
|---|---|---|
| [zeldaret/ph](https://github.com/zeldaret/ph) | function list, symbols, relocations and section layout read by the recompiler at build time (no game code) | CC0-1.0 |
| [SDL 2](https://github.com/libsdl-org/SDL) 2.32 (`SDL2.dll`) | window, sound, keyboard, mouse, controllers | zlib |
| [stb_image](https://github.com/nothings/stb) 2.30 (`runtime/third_party/stb_image.h`) | texture packs (PNG), the updater's zip reader | public domain / MIT |
| [stb_truetype](https://github.com/nothings/stb) 1.28 (`runtime/third_party/stb_truetype.h`) | draws the Text font setting's letters | public domain / MIT |
| [RocknRoll One](https://github.com/fontworks-fonts/RocknRoll) by Fontworks (`runtime/data/fonts/RocknRollOne-Latin.ttf`, cut down to Latin letters and punctuation; built into the program by `tools/embed_font.py`) | the Text font setting | SIL Open Font License 1.1 (`runtime/data/fonts/OFL-RocknRollOne.txt`) |
| [hqx](https://github.com/grom358/hqx) (`runtime/third_party/hqx`, changed: see its README) | the HQ2x / HQ3x / HQ4x texture filters | LGPL-2.1-or-later |
| Hyllian's xBR-lv2 shader ([libretro glsl-shaders](https://github.com/libretro/glsl-shaders/tree/master/xbr)), rewritten in C in `runtime/src/texfilter.c` | the xBR texture filters | MIT (notice in texfilter.c) |
| [dsd](https://github.com/AetiasHax/ds-decomp) | extracts the ROM when building from source | MIT |

Since 0.9.7 the program has its own ARM interpreter (`runtime/src/armcore.c`) for the DS's second
processor and for game code the recompiler never saw; up to 0.9.6 it used the
[Unicorn Engine](https://github.com/unicorn-engine/unicorn) (GPL-2.0) for both. The developer
tests in `tests/` still compare recompiled code with Unicorn's ARM946 (installed with pip when
running them; nothing of it is in the program).

Ideas, never code, were taken from these projects (their licences don't apply to this code):
[melonDS](https://github.com/melonDS-emu/melonDS) (GPL-3.0; used as the reference the port is
compared with in tests), [phantom-hourglass-button-controls](https://github.com/swyfter/phantom-hourglass-button-controls)
(GPL-3.0; notes on the Gongoron switch button) and [ph-randomizer](https://github.com/phst-randomizer/ph-randomizer) (MIT).

`tools/ref/ref.cpp` is a development tool (not part of the program): it links the melonDS core
(GPL-3.0) to play the same input on the DS emulator for comparison; a build of it is GPL-3.0.
