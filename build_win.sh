#!/usr/bin/env bash
# Cross-compile a Windows ph-native.exe with MinGW-w64 (run on Linux / WSL).
#   ./build_win.sh <zeldaret-ph checkout> <unicorn-include-dir> <dir with unicorn.dll> <SDL2 mingw dir>
# unicorn.dll: from the unicorn 2.1.4 win_amd64 wheel (pip download unicorn==2.1.4
#   --platform win_amd64 --only-binary=:all:), file unicorn/lib/unicorn.dll
# SDL2: SDL2-devel-2.32.x-mingw.tar.gz from github.com/libsdl-org/SDL releases,
#   its x86_64-w64-mingw32 directory
set -euo pipefail
DECOMP=$1; UCINC=$2; UCDLL=$3; SDL=$4
HERE=$(cd "$(dirname "$0")" && pwd)
python3 "$HERE/recomp/recomp.py" "$DECOMP" --out "$HERE/gen"
mkdir -p "$HERE/build/win"
# the icon (from the ROM's banner) and the version resource
VER=$(tr -d ' \r\n' < "$HERE/VERSION"); IFS=. read -r VA VB VC <<< "$VER"
ROM=${PH_ROM:-$HERE/build/rom.nds}
ICON=; if [ -f "$ROM" ] && python3 "$HERE/tools/make_icon.py" "$ROM" "$HERE/build/win/ph.ico" >/dev/null; then ICON=-DPH_ICON; fi
x86_64-w64-mingw32-windres $ICON -DPH_VA=$VA -DPH_VB=$VB -DPH_VC=${VC:-0} -DPH_VSTR='\"'$VER'\"' -I "$HERE/build/win" -I "$HERE/runtime/include" -I "$HERE/runtime/win" \
    "$HERE/runtime/win/ph.rc" -O coff -o "$HERE/build/win/ph_res.o"
cat > "$HERE/build/win/Makefile" <<MK
CC := x86_64-w64-mingw32-gcc
GEN := $HERE/gen
RT := $HERE/runtime/src
GOBJS := \$(patsubst \$(GEN)/%.c,gen_%.o,\$(wildcard \$(GEN)/*.c))
ROBJS := \$(patsubst \$(RT)/%.c,rt_%.o,\$(wildcard \$(RT)/*.c))
INC := -I$HERE/runtime/include -I$UCINC -I$SDL/include
include $HERE/runtime/link_order.mk
ph-native.exe: \$(LINKOBJS) ph_res.o
	\$(CC) -mwindows -o \$@ \$^ $UCDLL/unicorn.dll -L$SDL/lib -lSDL2 -lcomdlg32 -lwinhttp -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic -static-libgcc -Wl,--stack,16777216 -Wl,--disable-dynamicbase,--disable-high-entropy-va -s
gen_%.o: \$(GEN)/%.c
	\$(CC) -O1 -fno-stack-protector -w -fno-strict-aliasing \$(INC) -c \$< -o \$@
rt_%.o: \$(RT)/%.c \$(wildcard $HERE/runtime/include/*.h) \$(wildcard \$(RT)/*.inc)
	\$(CC) -fno-stack-protector -fno-reorder-functions -fno-reorder-blocks-and-partition -O2 -Wall -Wno-unused-function -fno-strict-aliasing -DPH_SDL -DPH_VERSION='"$VER"' -DPH_DLG_FILE='"$HERE/runtime/data/dialogue.txt"' \$(INC) -c \$< -o \$@
rt_dialogue.o: $HERE/runtime/data/dialogue.txt
MK
make -C "$HERE/build/win" -j"$(nproc)" -s
cp "$UCDLL/unicorn.dll" "$SDL/bin/SDL2.dll" "$HERE/build/win/"
echo "built $HERE/build/win/ph-native.exe (+ unicorn.dll, SDL2.dll)"
