<p align="center"><img src="docs/images/banner.png" alt="Phantom Hourglass PC Recomp" width="100%"></p>

<p align="center">
  <a href="https://github.com/LinkFarore/PH-PC-Recomp/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/LinkFarore/PH-PC-Recomp?style=flat-square&color=e8c46a&labelColor=0c2f4f"></a>
  <a href="https://github.com/LinkFarore/PH-PC-Recomp/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/LinkFarore/PH-PC-Recomp/total?style=flat-square&color=e8c46a&labelColor=0c2f4f"></a>
  <img alt="Windows and Linux" src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux-e8c46a?style=flat-square&labelColor=0c2f4f">
  <a href="LICENSE"><img alt="Licence: GPL-2.0-or-later" src="https://img.shields.io/badge/licence-GPL--2.0--or--later-e8c46a?style=flat-square&labelColor=0c2f4f"></a>
</p>

# Phantom Hourglass PC Recomp

A native Windows and Linux port of **The Legend of Zelda: Phantom Hourglass** (Nintendo DS:
the USA, European and Japanese releases), made by statically recompiling the game's own code to C and running it on a new PC
runtime, and redesigned to play on **one widescreen picture with a keyboard, mouse or
controller**: no stylus, no second screen.

> **You need your own copy of the game.** Apart from the screenshots on this page, this
> project contains no game code, pictures, sounds or text. The program asks for your own dump of the USA, European or Japanese cartridge (`.nds`) and the
> DS BIOS files (`bios7.bin`, `bios9.bin`) dumped from your own DS. It is not affiliated
> with or endorsed by Nintendo.

## What's different from the DS

- **One screen.** The two DS screens become one 16:9 picture: the field in widescreen 3D,
  the map as a corner map you can resize or hide, two-screen fights and scenes drawn from
  one camera, menus and shops laid out for a monitor.
- **No stylus needed.** Walk with the stick or arrow keys; an on-screen prompt says what the
  action button will do (Speak, Lift, Open, Grab). Sword, spin attack, roll, items with an
  aiming reticle, drawing on the map with a pen cursor, sailing with the stick, the cannon,
  the Salvage Arm, fishing, minigames: all on buttons. The mouse still works as the stylus.
- **The game's text talks about your controls.** Lines that explained the stylus or the
  microphone name your keys or your controller's buttons instead.
- **PC extras:** up to 8x 3D resolution, texture filters (Smooth, xBR, HQ2x-4x), higher frame rates (60 to
  240, with pictures made in between), save states, three save profiles, rebindable keys
  and buttons, texture packs, sea camera, faster sailing, an optional free camera, rumble,
  your own microphone if you want it. Enhancements are off unless you turn them on.

## See the difference

<p align="center"><img src="docs/images/compare-field.jpg" alt="Exploring: the DS's two screens and the port's one widescreen picture" width="100%"></p>
<p align="center"><img src="docs/images/compare-sea.jpg" alt="Sailing on the DS and in the port" width="100%"></p>
<p align="center"><img src="docs/images/compare-boss-wind.jpg" alt="A two-screen boss fight on one screen" width="100%"></p>
<p align="center"><img src="docs/images/compare-shop.jpg" alt="A shop laid out for a monitor" width="100%"></p>

## Download and play (Windows)

1. Download `Phantom-Hourglass-PC-vX.Y.Z-windows-x64.zip` from
   [Releases](../../releases) and unzip it anywhere.
2. Put your game (`.nds`) and `bios7.bin` / `bios9.bin` next to `ph-native.exe`, or in the
   folder above it, or in a `BIOS` folder. (Or just start it: it asks for each file once.)
3. Double-click `ph-native.exe`. (A European or Japanese game file is played by
   `ph-native-eur.exe` or `ph-native-jp.exe`, also in the zip; `ph-native.exe` starts the
   right one for you.)

**Settings:** Esc, the Guide / PS button, or Back + Start. **All the controls:**
`CONTROLS.txt`. **Your save:** `PhantomHourglass.sav` next to the program; saves from
melonDS, DeSmuME or an Action Replay can be imported (Settings > Game > Import a save).

Something wrong? Run **`Run self-test.bat`** and attach the `selftest` folder and
`ph-native.log` to a [bug report](../../issues/new/choose).

The game checks for updates at start (Settings > Game > Updates installs them; your saves
and settings stay).

## With RecompLauncher

The port works with [RecompLauncher](https://recomplauncher.com): each release carries a
`recomplauncher.json` that tells the launcher what the game needs. Pick your own `.nds` (and,
if you like, `bios7.bin` / `bios9.bin`) on the game's page once, and Play starts it with them;
the launcher installs new releases itself (the game's own update check stays off there).
Without the BIOS files picked, the game looks for them next to itself and asks, as usual.
Your save (`PhantomHourglass.sav`) and `settings.ini` are the files the launcher backs up.

## Download and play (Linux)

1. Download `Phantom-Hourglass-PC-vX.Y.Z-linux-x64.zip` (or the same files as `.tar.gz`) from
   [Releases](../../releases) and unzip it anywhere. It needs a 64-bit Linux with glibc 2.38 or newer (Ubuntu 24.04,
   Fedora 39, Debian 13, Arch or later) and SDL2, which most desktops already have.
2. Put your game (`.nds`) and `bios7.bin` / `bios9.bin` next to `ph-native`, as on Windows.
3. Double-click `ph-native`, or run `./ph-native` in that folder.

`README.txt` in the zip says what to install if it doesn't start. Updates: download the new
zip and replace `ph-native` (your save, settings and states stay). Self-test:
`./run-self-test.sh`. You can also build it from source with `bash BUILD-LINUX.sh` (see
[docs/BUILDING.md](docs/BUILDING.md)); the Windows build runs under Wine too.

## Building from source

The recompiler reads the [zeldaret/ph](https://github.com/zeldaret/ph) decompilation's
symbols and your ROM, writes C for all 24,616 of the game's ARM9 functions and compiles them
with the runtime. Windows: `BUILD-WINDOWS.bat`; Linux: `BUILD-LINUX.sh`. Details in
[docs/BUILDING.md](docs/BUILDING.md); how it works in [docs/TECHNICAL.md](docs/TECHNICAL.md).

## Status

Playable across the game. A scripted check plays a new game's start, saves from every
dungeon, every boss, the sea, minigames and the final battles by buttons, and passes on
every build, on Linux and on the Windows build under Wine; a full playthrough on real
Windows hardware is still in progress. Known gaps are listed in
[CHANGELOG.md](CHANGELOG.md) and the [issues](../../issues).

## Credits and licence

- The port: GPL-2.0-or-later (see [LICENSE](LICENSE)).
- [zeldaret/ph](https://github.com/zeldaret/ph) (CC0): the decompilation whose symbols and
  layout make the recompilation possible.
- [SDL 2](https://libsdl.org) (zlib), [stb_image](https://github.com/nothings/stb) (public domain),
  hqx (LGPL-2.1): see [THIRD-PARTY.md](THIRD-PARTY.md). The DS's second processor ran on the
  [Unicorn Engine](https://www.unicorn-engine.org/) up to 0.9.6; the port has its own ARM interpreter since.
- [melonDS](https://melonds.kuribo64.net/) was the reference the port was tested against.

The Legend of Zelda and Phantom Hourglass are trademarks of Nintendo.
