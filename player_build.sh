#!/usr/bin/env bash
# Build the PC port of Phantom Hourglass from YOUR OWN game, on YOUR OWN computer.
#
# Nothing made from the game is downloaded or shipped: this script translates the
# game code from your ROM file into C and compiles it here. Run it in Ubuntu on
# Windows (WSL) or on Linux:
#
#   bash player_build.sh "/mnt/c/Users/you/Games/Phantom Hourglass (USA).nds" [--linux]
#
# Result: dist/ph-native-win/ (Windows: ph-native.exe + DLLs + CONTROLS.txt), or with
# --linux dist/ph-native-linux/. Put your bios7.bin / bios9.bin next to it or in the
# folder above (the game asks for them on first start otherwise).
#
# The USA release (AZEE) builds ph-native; Europe (AZEP: English, French, German, Italian and Spanish) ph-native-eur,
# Japan (AZEJ) ph-native-jp, all side by side in the same folder: each program hands another release's file to the
# program that plays it. (Korea, AZEK: not yet.) A raw dump of a card is still partly encrypted: put your
# bios7.bin next to the ROM (or in the folder above it) and it is decrypted while it is read.
#
# What it uses (installed with apt / pip if missing, asking first): git, python3 +
# pyyaml, gcc, make, ninja, mingw-w64 (Windows build), SDL2.
set -euo pipefail
ROM=${1:?usage: bash player_build.sh <your Phantom Hourglass .nds (USA, Europe or Japan)> [--linux]}
TARGET=${2:-}
HERE=$(cd "$(dirname "$0")" && pwd)
TP="$HERE/third_party"
DECOMP_REPO=https://github.com/zeldaret/ph
DECOMP_COMMIT=f0799bd6038be6858499ec68f0d03cdbbfa53d0b   # the decomp the translator was tested with
SDL_VER=2.32.10
mkdir -p "$TP"

say() { printf '\n== %s\n' "$*"; }

say "1/5 checking your ROM"
CODE=$(head -c 16 "$ROM" | tail -c 4)
if [ "$CODE" = AZEK ]; then
    echo "The Korean release isn't supported yet (it boots, but the port's controls and screens don't know its memory yet)."
    exit 1
fi
if [ "$CODE" = AZEP ] || [ "$CODE" = AZEJ ] || [ "$CODE" = AZEK ]; then
    # checked after it is read: Europe against the decomp's own checksums of each code module, Japan and Korea against
    # tools/release_check.py's
    case $CODE in AZEP) REL=eur; SUF=-eur ;; AZEJ) REL=jp; SUF=-jp ;; AZEK) REL=kr; SUF=-kr ;; esac
else
    REL=usa; SUF=
    SUM=$(sha1sum "$ROM" | cut -d' ' -f1)
    if [ "$SUM" != 4c8f52dd719918bbcd46e73a8bae8628139c1b85 ]; then
        echo "This isn't a Phantom Hourglass ROM this port is made for (SHA-1 $SUM)."
        echo "Dump your own cartridge (USA, Europe or Japan) and try again."
        exit 1
    fi
fi

say "2/5 tools"
NEED=()
for t in git python3 gcc make ninja; do command -v $t >/dev/null || NEED+=($t); done
[ "$TARGET" = --linux ] || command -v x86_64-w64-mingw32-gcc >/dev/null || NEED+=(mingw-w64)
[ "$TARGET" != --linux ] || [ -e /usr/include/SDL2/SDL.h ] || NEED+=(libsdl2-dev)
python3 -c 'import yaml' 2>/dev/null || NEED+=(python3-yaml)
if [ ${#NEED[@]} -gt 0 ]; then
    PKGS=$(printf '%s\n' "${NEED[@]}" | sed 's/^ninja$/ninja-build/' | tr '\n' ' ')
    echo "Missing: $PKGS"
    read -r -p "Install them now with 'sudo apt-get install $PKGS'? [y/N] " a
    [ "$a" = y ] || exit 1
    sudo apt-get update && sudo apt-get install -y $PKGS
fi

say "3/5 the zeldaret/ph decomp (symbols and layout of the game code)"
if [ ! -d "$TP/ph/.git" ]; then git clone "$DECOMP_REPO" "$TP/ph"; fi
git -C "$TP/ph" fetch -q origin && git -C "$TP/ph" checkout -q "$DECOMP_COMMIT"

say "4/5 extracting your ROM (stays on this computer)"
cp "$ROM" "$TP/ph/extract/baserom_ph_$REL.nds"
RD=$(cd "$(dirname "$ROM")" && pwd)
rm -f "$TP/ph/arm7_bios.bin"
for b in "$RD/bios7.bin" "$RD/../bios7.bin" "$RD/BIOS/bios7.bin" "$RD/../BIOS/bios7.bin"; do
    if [ -f "$b" ] && [ "$(wc -c < "$b")" -eq 16384 ]; then cp "$b" "$TP/ph/arm7_bios.bin"; break; fi   # (decrypts a raw dump)
done
if [ "$REL" = jp ] || [ "$REL" = kr ]; then
    # no decomp config for these: dsd (fetched by the decomp's configure) reads the ROM and makes one from it; the
    # port's hook lists (recomp/hle_ph_jp.txt, hle_ph_kr.txt) were made against exactly that config
    if ! ( cd "$TP/ph" && python3 tools/configure.py usa >/dev/null && rm -rf "extract/$REL" "config/$REL" &&
           ./dsd rom extract --rom "extract/baserom_ph_$REL.nds" --output-path "extract/$REL" \
               $( [ -f arm7_bios.bin ] && echo --arm7-bios arm7_bios.bin ) >/dev/null &&
           ./dsd init -r "extract/$REL/config.yaml" -o "config/$REL" -b "build/$REL" >/dev/null 2>&1 ); then
        echo "Couldn't read the ROM. If it says it is encrypted, put your bios7.bin next to the ROM and run this again."
        exit 1
    fi
    if ! python3 "$HERE/tools/release_check.py" "$TP/ph" $REL; then
        echo "This isn't the Phantom Hourglass ROM this port is made for: its code differs from the release the port knows."
        exit 1
    fi
elif ! ( cd "$TP/ph" && python3 tools/configure.py $REL >/dev/null && ninja extract/$REL/config.yaml ); then
    echo "Couldn't read the ROM. If it says it is encrypted, put your bios7.bin next to the ROM and run this again."
    exit 1
fi
if [ "$REL" = eur ]; then
    # every code module must be the one the decomp describes (dsd's own check, run on what was just read)
    ( cd "$TP/ph" && rm -rf build/eur/build && mkdir -p build/eur/build &&
      for f in arm9 itcm dtcm; do ln -s "$PWD/extract/eur/arm9/$f.bin" "build/eur/build/$f.bin"; done &&
      for f in extract/eur/arm9_overlays/ov*.bin; do ln -s "$PWD/$f" "build/eur/build/arm9_$(basename "$f")"; done ) 
    if ! ( cd "$TP/ph" && ./dsd check modules -c config/eur/arm9/config.yaml -f >/dev/null 2>&1 ); then
        rm -rf "$TP/ph/build/eur/build"
        echo "This isn't the Phantom Hourglass (Europe) ROM this port is made for: its code differs from the European release."
        exit 1
    fi
    rm -rf "$TP/ph/build/eur/build"
fi
export PH_REL=$REL

say "5/5 translating and compiling (a few minutes)"
if [ "$TARGET" = --linux ]; then
    bash "$HERE/build.sh" "$TP/ph"   # (through bash: a download or a clone made on Windows has no executable bit)
    OUT="$HERE/dist/ph-native-linux"; mkdir -p "$OUT"
    cp "$HERE/build/native$SUF/ph-native$SUF" "$OUT/"
else
    # Windows: SDL2 from its release
    if [ ! -d "$TP/win/sdl/SDL2-$SDL_VER" ]; then
        mkdir -p "$TP/win/sdl" && ( cd "$TP/win/sdl" && curl -sSL -o sdl.tgz "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL2-devel-$SDL_VER-mingw.tar.gz" && tar xzf sdl.tgz )
    fi
    bash "$HERE/build_win.sh" "$TP/ph" "$TP/win/sdl/SDL2-$SDL_VER/x86_64-w64-mingw32"
    OUT="$HERE/dist/ph-native-win"; mkdir -p "$OUT"
    cp "$HERE/build/win$SUF/ph-native$SUF.exe" "$HERE/build/win$SUF/SDL2.dll" "$OUT/"
    rm -f "$OUT/unicorn.dll"   # (no longer needed since 0.9.7)
fi
cp "$HERE/docs/CONTROLS.txt" "$OUT/" 2>/dev/null || true
rm -f "$TP/ph/extract/baserom_ph_$REL.nds" "$TP/ph/arm7_bios.bin"
say "done: $OUT"
echo "This build contains code translated from your copy of the game: it's for you only. Don't share it."
