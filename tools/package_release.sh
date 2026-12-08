#!/usr/bin/env bash
# The release zip: the Windows build (build/win), the player's documents and the licences.
#   tools/package_release.sh            -> dist/release/Phantom-Hourglass-PC-v<VERSION>-windows-x64.zip
# Never put a ROM, BIOS, save, state or anything from build/ other than the program in it.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
VER=$(tr -d ' \r\n' < "$HERE/VERSION")
NAME="Phantom-Hourglass-PC-v$VER"
OUT="$HERE/dist/release"; STAGE="$OUT/$NAME"
rm -rf "$STAGE"; mkdir -p "$STAGE/licenses"
for f in ph-native.exe unicorn.dll SDL2.dll; do cp "$HERE/build/win/$f" "$STAGE/"; done
cp "$HERE/docs/CONTROLS.txt" "$STAGE/"
cp "$HERE/LICENSE" "$STAGE/LICENSE.txt"
cp "$HERE/THIRD-PARTY.md" "$STAGE/licenses/THIRD-PARTY.md"
cp "$HERE/third_party/unicorn/COPYING" "$STAGE/licenses/Unicorn-COPYING.txt" 2>/dev/null || true
cp "$HERE/runtime/third_party/hqx/COPYING" "$STAGE/licenses/hqx-LGPL-2.1.txt"
SDLL=$(ls "$HERE"/third_party/win/sdl/SDL2-*/LICENSE.txt 2>/dev/null | head -1); [ -n "$SDLL" ] && cp "$SDLL" "$STAGE/licenses/SDL2-LICENSE.txt"
printf '@echo off\r\nrem Plays the game for a minute on a copy of your save and writes selftest\\report.html\r\nstart "" "%%~dp0ph-native.exe" --selftest\r\n' > "$STAGE/Run self-test.bat"
cat > "$STAGE/README.txt" <<TXT
Phantom Hourglass PC Recomp $VER
================================

A native PC port of The Legend of Zelda: Phantom Hourglass (Nintendo DS, USA).

You need your own copy of the game: your dump of the USA cartridge (.nds) and the DS
BIOS files bios7.bin and bios9.bin from your own DS. Nothing of the game comes with this
program, and this program is not made or endorsed by Nintendo.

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
