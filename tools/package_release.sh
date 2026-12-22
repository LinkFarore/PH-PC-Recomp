#!/usr/bin/env bash
# The release zips: the Windows builds (build/win, win-eur, win-jp) and the Linux builds (build/native, native-eur,
# native-jp), each with the player's documents and the licences. One program per release of the game: ph-native (USA),
# ph-native-eur (Europe), ph-native-jp (Japan); each hands another release's game file to the program that plays it.
#   tools/package_release.sh            -> dist/release/Phantom-Hourglass-PC-v<VERSION>-windows-x64.zip
#                                          dist/release/Phantom-Hourglass-PC-v<VERSION>-linux-x64.zip
#                                          dist/release/Phantom-Hourglass-PC-v<VERSION>-linux-x64.tar.gz (the same files)
# Each holds recomplauncher.json at its top (RecompLauncher reads it from the release: how to set the game up and
# start it; https://recomplauncher.com). RecompLauncher takes the .tar.gz on Linux.
# Never put a ROM, BIOS, save, state or anything from build/ other than the program in it.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
VER=$(tr -d ' \r\n' < "$HERE/VERSION")
NAME="Phantom-Hourglass-PC-v$VER"
OUT="$HERE/dist/release"; STAGE="$OUT/$NAME"
rm -rf "$STAGE"; mkdir -p "$STAGE/licenses"
cp "$HERE/build/win/ph-native.exe" "$HERE/build/win/SDL2.dll" "$STAGE/"
for r in eur jp; do cp "$HERE/build/win-$r/ph-native-$r.exe" "$STAGE/"; done
cp "$HERE/docs/CONTROLS.txt" "$STAGE/"
cp "$HERE/recomplauncher.json" "$STAGE/"
cp "$HERE/LICENSE" "$STAGE/LICENSE.txt"
cp "$HERE/THIRD-PARTY.md" "$STAGE/licenses/THIRD-PARTY.md"
cp "$HERE/runtime/third_party/hqx/COPYING" "$STAGE/licenses/hqx-LGPL-2.1.txt"
cp "$HERE/runtime/data/fonts/OFL-RocknRollOne.txt" "$STAGE/licenses/RocknRollOne-OFL-1.1.txt"
SDLL=$(ls "$HERE"/third_party/win/sdl/SDL2-*/LICENSE.txt 2>/dev/null | head -1); [ -n "$SDLL" ] && cp "$SDLL" "$STAGE/licenses/SDL2-LICENSE.txt"
printf '@echo off\r\nrem Plays the game for a minute on a copy of your save and writes selftest\\report.html\r\nstart "" "%%~dp0ph-native.exe" --selftest\r\n' > "$STAGE/Run self-test.bat"
cat > "$STAGE/README.txt" <<TXT
Phantom Hourglass PC Recomp $VER
================================

A native PC port of The Legend of Zelda: Phantom Hourglass (Nintendo DS): the USA, European
and Japanese releases.

You need your own copy of the game: your dump of the cartridge (.nds) and the DS BIOS files
bios7.bin and bios9.bin from your own DS. Nothing of the game comes with this program, and
this program is not made or endorsed by Nintendo.

There is one program for each release: ph-native (USA), ph-native-eur (Europe: English,
French, German, Italian, Spanish) and ph-native-jp (Japan). Start whichever you like: the
one that plays your game file takes over. The Korean release isn't supported yet.

1. Put the .nds file and bios7.bin / bios9.bin next to ph-native.exe (or in the folder
   above it, or in a BIOS folder). Or skip this: the game asks for each file once.
2. Double-click ph-native.exe.

Settings: Esc (keyboard), the Guide / PS button, or Back + Start (controller).
All the controls: CONTROLS.txt.  Your save: PhantomHourglass.sav (next to the program).
Problems: run "Run self-test.bat", then report it at
https://github.com/LinkFarore/PH-PC-Recomp/issues with the selftest folder and ph-native.log.
Updates: Settings > Game > Updates.

Licence: GPL-2.0-or-later (LICENSE.txt); other parts: licenses\\. Source code:
https://github.com/LinkFarore/PH-PC-Recomp
TXT
sed -i 's/$/\r/' "$STAGE/README.txt" "$STAGE/CONTROLS.txt"
cd "$OUT"; rm -f "$NAME-windows-x64.zip"
python3 - "$NAME" <<'PY'
import sys, zipfile, os
name = sys.argv[1]
with zipfile.ZipFile(name + "-windows-x64.zip", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for root, _, files in os.walk(name):
        for f in sorted(files):
            p = os.path.join(root, f); z.write(p, os.path.relpath(p, name))
print("wrote", name + "-windows-x64.zip")
PY
ls -la "$OUT/$NAME-windows-x64.zip"

# ---- Linux: the program (stripped), a self-test script, the same documents with Unix line endings
LNAME="$NAME-linux"; LSTAGE="$OUT/$LNAME"
rm -rf "$LSTAGE"; mkdir -p "$LSTAGE/licenses"
strip --strip-all -o "$LSTAGE/ph-native" "$HERE/build/native/ph-native"; chmod 755 "$LSTAGE/ph-native"
for r in eur jp; do strip --strip-all -o "$LSTAGE/ph-native-$r" "$HERE/build/native-$r/ph-native-$r"; chmod 755 "$LSTAGE/ph-native-$r"; done
cp "$HERE/docs/CONTROLS.txt" "$LSTAGE/"
cp "$HERE/recomplauncher.json" "$LSTAGE/"
cp "$HERE/LICENSE" "$LSTAGE/LICENSE.txt"
cp "$HERE/THIRD-PARTY.md" "$LSTAGE/licenses/THIRD-PARTY.md"
cp "$HERE/runtime/third_party/hqx/COPYING" "$LSTAGE/licenses/hqx-LGPL-2.1.txt"
cp "$HERE/runtime/data/fonts/OFL-RocknRollOne.txt" "$LSTAGE/licenses/RocknRollOne-OFL-1.1.txt"
printf '#!/bin/sh\n# Plays the game for a minute on a copy of your save and writes selftest/report.html\ncd "$(dirname "$0")" && exec ./ph-native --selftest\n' > "$LSTAGE/run-self-test.sh"; chmod 755 "$LSTAGE/run-self-test.sh"
cat > "$LSTAGE/README.txt" <<TXT
Phantom Hourglass PC Recomp $VER (Linux, 64-bit)
================================================

A native PC port of The Legend of Zelda: Phantom Hourglass (Nintendo DS): the USA, European
and Japanese releases.

You need your own copy of the game: your dump of the cartridge (.nds) and the DS BIOS files
bios7.bin and bios9.bin from your own DS. Nothing of the game comes with this program, and
this program is not made or endorsed by Nintendo.

There is one program for each release: ph-native (USA), ph-native-eur (Europe: English,
French, German, Italian, Spanish) and ph-native-jp (Japan). Start whichever you like: the
one that plays your game file takes over. The Korean release isn't supported yet.

What your system needs: a 64-bit Linux with glibc 2.38 or newer (Ubuntu 24.04, Fedora 39,
Debian 13, Arch or later) and SDL2, which most desktops already have. If the game doesn't
start, install SDL2 from your distribution's software centre, or in a terminal:
    Ubuntu / Debian:  sudo apt install libsdl2-2.0-0
    Fedora:           sudo dnf install SDL2
    Arch:             sudo pacman -S sdl2

1. Put the .nds file and bios7.bin / bios9.bin next to ph-native (or in the folder above
   it, or in a BIOS folder). Or skip this: the game asks for each file once (with zenity
   or kdialog, if one is installed; otherwise put the files next to the program).
2. Double-click ph-native (or run ./ph-native in a terminal in this folder). If the file
   manager opens it as a document instead, right-click it > Properties > Permissions and
   tick "Allow executing file as program", or run: chmod +x ph-native

Settings: Esc (keyboard), the Guide / PS button, or Back + Start (controller).
All the controls: CONTROLS.txt.  Your save: PhantomHourglass.sav (next to the program).
Problems: run ./run-self-test.sh, then report it at
https://github.com/LinkFarore/PH-PC-Recomp/issues with the selftest folder.
Updates: download the new zip from https://github.com/LinkFarore/PH-PC-Recomp/releases and
replace the programs
(your save, settings and states stay where they are).

Licence: GPL-2.0-or-later (LICENSE.txt); other parts: licenses/. Source code:
https://github.com/LinkFarore/PH-PC-Recomp
TXT
cd "$OUT"; rm -f "$NAME-linux-x64.zip"
python3 - "$LNAME" "$NAME-linux-x64.zip" <<'PY'
import sys, zipfile, os, stat
stage, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for root, _, files in os.walk(stage):
        for f in sorted(files):
            p = os.path.join(root, f); a = os.path.relpath(p, stage)
            zi = zipfile.ZipInfo.from_file(p, a); zi.compress_type = zipfile.ZIP_DEFLATED
            zi.create_system = 3; zi.external_attr = (os.stat(p).st_mode & 0xFFFF) << 16   # (keeps the programs executable)
            with open(p, "rb") as fh: z.writestr(zi, fh.read(), compresslevel=9)
print("wrote", out)
PY
ls -la "$OUT/$NAME-linux-x64.zip"
# the same folder as a tarball (RecompLauncher installs Linux builds from a .tar.gz): files at its top, as in the zip
rm -f "$NAME-linux-x64.tar.gz"
tar -C "$LNAME" --owner=0 --group=0 --numeric-owner --sort=name -czf "$NAME-linux-x64.tar.gz" .
ls -la "$OUT/$NAME-linux-x64.tar.gz"
