# Third-party parts

| Part | Used for | Licence |
|---|---|---|
| [zeldaret/ph](https://github.com/zeldaret/ph) | function list, symbols, relocations and section layout read by the recompiler at build time (no game code) | CC0-1.0 |
| [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 2.1.4 (`unicorn.dll` / `libunicorn.so`) | runs the DS's ARM7 code and code the game writes at run time | GPL-2.0 (parts LGPL-2.1) |
| [SDL 2](https://github.com/libsdl-org/SDL) 2.32 (`SDL2.dll`) | window, sound, keyboard, mouse, controllers | zlib |
| [stb_image](https://github.com/nothings/stb) 2.30 (`runtime/third_party/stb_image.h`) | texture packs (PNG), the updater's zip reader | public domain / MIT |
| [hqx](https://github.com/grom358/hqx) (`runtime/third_party/hqx`, changed: see its README) | the HQ2x / HQ3x / HQ4x texture filters | LGPL-2.1-or-later |
| Hyllian's xBR-lv2 shader ([libretro glsl-shaders](https://github.com/libretro/glsl-shaders/tree/master/xbr)), rewritten in C in `runtime/src/texfilter.c` | the xBR texture filters | MIT (notice in texfilter.c) |
| [dsd](https://github.com/AetiasHax/ds-decomp) | extracts the ROM when building from source | MIT |

Ideas, never code, were taken from these projects (their licences don't apply to this code):
[melonDS](https://github.com/melonDS-emu/melonDS) (GPL-3.0; used as the reference the port is
compared with in tests), [phantom-hourglass-button-controls](https://github.com/swyfter/phantom-hourglass-button-controls)
(GPL-3.0; notes on the Gongoron switch button) and [ph-randomizer](https://github.com/phst-randomizer/ph-randomizer) (MIT).

`tools/ref/ref.cpp` is a development tool (not part of the program): it links the melonDS core
(GPL-3.0) to play the same input on the DS emulator for comparison; a build of it is GPL-3.0.
