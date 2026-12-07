#!/usr/bin/env bash
# Build the melonDS reference runner used to check the port frame-by-frame.
#   tools/ref/build.sh <melonDS checkout>
# Build melonDS's core first:
#   cmake -B build -G Ninja -DBUILD_QT_SDL=OFF -DENABLE_OGLRENDERER=OFF -DENABLE_GDBSTUB=OFF -DCMAKE_BUILD_TYPE=Release && ninja -C build
# melonDS is GPLv3; this runner links it and is a development tool only (it is not
# part of the port).
set -euo pipefail
M=${1:?melonDS checkout}
HERE=$(cd "$(dirname "$0")" && pwd)
g++ -O2 -std=c++20 -DARCHITECTURE_x86_64=1 -DJIT_ENABLED -I"$M/src" -I"$M/build/src" -I"$M/src/teakra/include" \
    "$HERE/ref.cpp" -o "$HERE/ref" "$M/build/src/libcore.a" "$M/build/src/teakra/src/libteakra.a" -lpthread
echo "built $HERE/ref"
