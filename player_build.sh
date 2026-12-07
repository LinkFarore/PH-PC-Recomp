#!/usr/bin/env bash
# Build the PC port of Phantom Hourglass from YOUR OWN game, on YOUR OWN computer.
#
# Nothing made from the game is downloaded or shipped: this script translates the
# game code from your ROM file into C and compiles it here. Run it in Ubuntu on
# Windows (WSL) or on Linux:
#
#   ./player_build.sh "/mnt/c/Users/you/Games/Phantom Hourglass (USA).nds" [--linux]
#
# Result: dist/ph-native-win/ (Windows: ph-native.exe + DLLs + CONTROLS.txt), or with
# --linux dist/ph-native-linux/. Put your bios7.bin / bios9.bin next to it or in the
# folder above (the game asks for them on first start otherwise).
#
# What it uses (installed with apt / pip if missing, asking first): git, python3 +
# pyyaml + unicorn 2.1.4, gcc, make, ninja, mingw-w64 (Windows build), SDL2.
set -euo pipefail
ROM=${1:?usage: ./player_build.sh <your Phantom Hourglass (USA) .nds> [--linux]}
TARGET=${2:-}
HERE=$(cd "$(dirname "$0")" && pwd)
TP="$HERE/third_party"
DECOMP_REPO=https://github.com/zeldaret/ph
DECOMP_COMMIT=f0799bd6038be6858499ec68f0d03cdbbfa53d0b   # the decomp the translator was tested with
UNICORN_TAG=2.1.4
SDL_VER=2.32.10
mkdir -p "$TP"

say() { printf '\n== %s\n' "$*"; }

say "1/6 checking your ROM"
SUM=$(sha1sum "$ROM" | cut -d' ' -f1)
if [ "$SUM" != 4c8f52dd719918bbcd46e73a8bae8628139c1b85 ]; then
    echo "This isn't the Phantom Hourglass (USA) ROM this port is made for (SHA-1 $SUM)."
    echo "Dump your own cartridge of the USA release and try again."
    exit 1
fi

say "2/6 tools"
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
python3 -c 'import unicorn' 2>/dev/null || python3 -m pip install --user "unicorn==$UNICORN_TAG" || python3 -m pip install --break-system-packages --user "unicorn==$UNICORN_TAG"

say "3/6 the zeldaret/ph decomp (symbols and layout of the game code)"
if [ ! -d "$TP/ph/.git" ]; then git clone "$DECOMP_REPO" "$TP/ph"; fi
git -C "$TP/ph" fetch -q origin && git -C "$TP/ph" checkout -q "$DECOMP_COMMIT"

say "4/6 extracting your ROM (stays on this computer)"
cp "$ROM" "$TP/ph/extract/baserom_ph_usa.nds"
( cd "$TP/ph" && python3 tools/configure.py usa >/dev/null && ninja extract/usa/config.yaml )

say "5/6 the Unicorn headers (the ARM7 is still emulated)"
if [ ! -d "$TP/unicorn/include" ]; then
    git clone -q --depth 1 --branch "$UNICORN_TAG" https://github.com/unicorn-engine/unicorn "$TP/unicorn"
fi

say "6/6 translating and compiling (a few minutes)"
if [ "$TARGET" = --linux ]; then
    "$HERE/build.sh" "$TP/ph" "$TP/unicorn/include"
    OUT="$HERE/dist/ph-native-linux"; mkdir -p "$OUT"
    cp "$HERE/build/native/ph-native" "$OUT/"
else
    # Windows: unicorn.dll from the official wheel, SDL2 from its release
    if [ ! -f "$TP/win/uc/unicorn/lib/unicorn.dll" ]; then
        mkdir -p "$TP/win/uc" && ( cd "$TP/win/uc" && python3 -m pip download -q "unicorn==$UNICORN_TAG" --platform win_amd64 --only-binary=:all: --no-deps -d . && python3 -m zipfile -e unicorn-*.whl . )
    fi
    if [ ! -d "$TP/win/sdl/SDL2-$SDL_VER" ]; then
        mkdir -p "$TP/win/sdl" && ( cd "$TP/win/sdl" && curl -sSL -o sdl.tgz "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL2-devel-$SDL_VER-mingw.tar.gz" && tar xzf sdl.tgz )
    fi
    "$HERE/build_win.sh" "$TP/ph" "$TP/unicorn/include" "$TP/win/uc/unicorn/lib" "$TP/win/sdl/SDL2-$SDL_VER/x86_64-w64-mingw32"
    OUT="$HERE/dist/ph-native-win"; mkdir -p "$OUT"
    cp "$HERE/build/win/ph-native.exe" "$HERE/build/win/unicorn.dll" "$HERE/build/win/SDL2.dll" "$OUT/"
fi
cp "$HERE/docs/CONTROLS.txt" "$OUT/" 2>/dev/null || true
rm -f "$TP/ph/extract/baserom_ph_usa.nds"
say "done: $OUT"
echo "This build contains code translated from your copy of the game: it's for you only. Don't share it."
