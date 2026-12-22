# Building the port from your own game

The port is a translation of the game's own code, so a finished `ph-native.exe`
contains code derived from the ROM. It can't be shared. What can be shared is
this repository: the translator, the runtime and the tools. Each player builds the
game on their own computer from their own ROM with one script.

The game file it needs: Phantom Hourglass (USA), `Legend of Zelda, The - Phantom Hourglass (USA)
(En,Fr,Es).nds`, game code AZEE, 67,108,864 bytes, CRC32 `8b431c41`, SHA-1
`4c8f52dd719918bbcd46e73a8bae8628139c1b85`. (The released program checks the same.)

Or the European release (game code AZEP; English, French, German, Italian and Spanish), or the
Japanese one (AZEJ). Each builds its own program, `ph-native-eur` or `ph-native-jp`, which can
sit beside `ph-native` in the same folder: each one hands another release's game file to the
program that plays it. Those dumps are checked module by module once they have been read
(Europe against the decomp's own checksums, Japan against `tools/release_check.py`), so a raw
dump of your card works too: a raw dump is still partly encrypted, so put your `bios7.bin` next
to the ROM (or in the folder above it) while it builds and it is decrypted as it is read. The
Korean cartridge isn't supported yet.

## On Windows: double-click BUILD-WINDOWS.bat

1. Get this repository (the green "Code" button on GitHub > Download ZIP, then unzip;
   or `git clone`).
2. Put your own dump of the USA game next to the repository folder (or in a `roms`
   folder beside it), or let the script ask you where it is.
3. Double-click `BUILD-WINDOWS.bat`. It checks the ROM is the USA release, downloads
   the tools it needs into `C:\PHBuild` (portable Python, the WinLibs GCC compiler, SDL,
   the decomp's layout files and its `dsd` extractor; nothing is installed and
   nothing changes outside that folder), translates the game's code to C and compiles
   `dist\ph-native-win\`. The first run downloads about 400 MB and takes a while; later
   runs reuse the downloads.
4. Put your `bios7.bin` / `bios9.bin` next to `dist\ph-native-win\ph-native.exe` (or let
   the game ask on first start) and double-click it.

To start over: `BUILD-WINDOWS.bat -Clean`. Another work folder: `BUILD-WINDOWS.bat -Work D:\PHBuild`
(no spaces in its path). The old way (Ubuntu in WSL, `bash player_build.sh "/mnt/c/.../game.nds"`)
still works.

## On Linux: bash BUILD-LINUX.sh

```
bash BUILD-LINUX.sh                   # finds your ROM nearby, or asks
bash BUILD-LINUX.sh "/path/to/Phantom Hourglass (USA).nds"
```

It asks before installing missing packages (git, python3-yaml, gcc, make, ninja-build,
libsdl2-dev). The program is in `dist/ph-native-linux/`.

## What's downloaded

- the zeldaret/ph decomp at the commit the translator was tested with (symbols and
  section layout, no game code),
- SDL 2.32 (window, sound, controllers),
- Ubuntu packages if missing: git, python3-yaml, gcc, make, ninja-build, mingw-w64,
  libsdl2-dev,
- on Windows instead: Python 3.12 (embeddable), WinLibs GCC 16.2 (UCRT), dsd v0.11.0,
  all into the work folder.

Nothing derived from the game is downloaded or uploaded. The ROM is copied into the
decomp's `extract/` folder only for the extraction step and removed afterwards.

## Still to do before this is published

- choose the licence for the port's own code (GPL-3.0 is the plan),
- an automated build check on a clean Windows PC,
- macOS and Steam Deck builds (nothing in the program needs Unicorn any more since 0.9.7).
