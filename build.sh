#!/usr/bin/env bash
# Build ph-native: recompile the game's ARM9 code to C, then compile it with
# the runtime. Linux or WSL. Needs: python3 (+pyyaml), gcc, make, SDL2 (libsdl2-dev).
#
#   ./build.sh <path-to-zeldaret-ph-checkout>
# (a second argument, the Unicorn headers' folder up to 0.9.6, is accepted and ignored)
# PH_REL=eur|jp|kr builds another release instead (ph-native-eur / -jp / -kr, from the checkout's extract/<rel>/;
# player_build.sh sets it from the ROM): its own translated code (gen_eur/ ...), build folder and program.
#
# The decomp checkout must already be configured and built once for USA
# (python tools/configure.py usa && ninja), which extracts the ROM into
# extract/usa/. The ROM itself never enters this repository.
set -euo pipefail
DECOMP=${1:?usage: ./build.sh <zeldaret-ph checkout>}
HERE=$(cd "$(dirname "$0")" && pwd)

REL=${PH_REL:-usa}
case $REL in   # (Japan and Korea read the config dsd made from the dump: player_build.sh)
    eur) SUF=-eur; DEF=-DPH_EUR ;; jp) SUF=-jp; DEF=-DPH_JP ;; kr) SUF=-kr; DEF=-DPH_KR ;; *) SUF=; DEF= ;;
esac
GENDIR=$HERE/gen${SUF/-/_}
python3 "$HERE/recomp/recomp.py" "$DECOMP" --version "$REL" --out "$GENDIR"
VER=$(tr -d ' \r\n' < "$HERE/VERSION")
B="$HERE/build/native$SUF"; EXE=ph-native$SUF

mkdir -p "$B"
cat > "$B/Makefile" <<EOF
GEN := $GENDIR
RT := $HERE/runtime/src
GSRCS := \$(wildcard \$(GEN)/*.c)
RSRCS := \$(wildcard \$(RT)/*.c)
GOBJS := \$(patsubst \$(GEN)/%.c,gen_%.o,\$(GSRCS))
ROBJS := \$(patsubst \$(RT)/%.c,rt_%.o,\$(RSRCS))
INC := -I$HERE/runtime/include
GFLAGS := -O1 -fno-stack-protector -w -fno-strict-aliasing \$(INC)
RFLAGS := -fno-stack-protector -fno-reorder-functions -fno-reorder-blocks-and-partition -DPH_DLG_FILE='"$HERE/runtime/data/dialogue.txt"' -O2 -g -Wall -Wno-unused-function -fno-strict-aliasing -DPH_SDL $DEF -DPH_VERSION='"$VER"' \$(INC)
include $HERE/runtime/link_order.mk
$EXE: \$(LINKOBJS) pin.o
	gcc -no-pie -Wl,-Ttext-segment=0x40000000 -o \$@ \$^ -lm -lpthread -lSDL2
gen_%.o: \$(GEN)/%.c
	gcc \$(GFLAGS) -c \$< -o \$@
rt_%.o: \$(RT)/%.c \$(wildcard $HERE/runtime/include/*.h) \$(wildcard \$(RT)/*.inc)
	gcc \$(RFLAGS) -c \$< -o \$@
rt_dialogue.o: $HERE/runtime/data/dialogue.txt
pin.o: pin.c
	gcc -c \$< -o \$@
pin.c:
	printf '' > \$@
EOF
# the version is compiled into update.c only through a flag, which make does not track: always rebuild it
rm -f "$B/rt_update.o"
make -C "$B" -j"$(nproc)" -s "$EXE"
python3 "$HERE/tools/pin_layout.py" "$B" "$EXE" nm   # (pin.o last: the save states' memory stays put)
echo "built $B/$EXE"
