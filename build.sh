#!/usr/bin/env bash
# Build ph-native: recompile the game's ARM9 code to C, then compile it with
# the runtime. Linux or WSL. Needs: python3 (+pyyaml), gcc, make, SDL2 (libsdl2-dev)
# and the Unicorn library (pip install unicorn; headers from the Unicorn 2.1.4 source).
#
#   ./build.sh <path-to-zeldaret-ph-checkout> [unicorn-include-dir]
#
# The decomp checkout must already be configured and built once for USA
# (python tools/configure.py usa && ninja), which extracts the ROM into
# extract/usa/. The ROM itself never enters this repository.
set -euo pipefail
DECOMP=${1:?usage: ./build.sh <zeldaret-ph checkout> [unicorn include dir]}
UCINC=${2:-third_party/unicorn/include}
HERE=$(cd "$(dirname "$0")" && pwd)
UCLIB=$(python3 -c "import unicorn,os; print(os.path.join(os.path.dirname(unicorn.__file__),'lib'))")

python3 "$HERE/recomp/recomp.py" "$DECOMP" --out "$HERE/gen"
VER=$(tr -d ' \r\n' < "$HERE/VERSION")

mkdir -p "$HERE/build/native"
cat > "$HERE/build/native/Makefile" <<EOF
GEN := $HERE/gen
RT := $HERE/runtime/src
GSRCS := \$(wildcard \$(GEN)/*.c)
RSRCS := \$(wildcard \$(RT)/*.c)
GOBJS := \$(patsubst \$(GEN)/%.c,gen_%.o,\$(GSRCS))
ROBJS := \$(patsubst \$(RT)/%.c,rt_%.o,\$(RSRCS))
INC := -I$HERE/runtime/include -I$UCINC
GFLAGS := -O1 -fno-stack-protector -w -fno-strict-aliasing \$(INC)
RFLAGS := -fno-stack-protector -fno-reorder-functions -fno-reorder-blocks-and-partition -DPH_DLG_FILE='"$HERE/runtime/data/dialogue.txt"' -O2 -g -Wall -Wno-unused-function -fno-strict-aliasing -DPH_SDL -DPH_VERSION='"$VER"' \$(INC)
include $HERE/runtime/link_order.mk
ph-native: \$(LINKOBJS)
	gcc -no-pie -Wl,-Ttext-segment=0x40000000 -o \$@ \$^ -L$UCLIB -l:libunicorn.so.2 -Wl,-rpath,$UCLIB -lm -lpthread -lSDL2
gen_%.o: \$(GEN)/%.c
	gcc \$(GFLAGS) -c \$< -o \$@
rt_%.o: \$(RT)/%.c \$(wildcard $HERE/runtime/include/*.h) \$(wildcard \$(RT)/*.inc)
	gcc \$(RFLAGS) -c \$< -o \$@
rt_dialogue.o: $HERE/runtime/data/dialogue.txt
EOF
make -C "$HERE/build/native" -j"$(nproc)" -s
echo "built $HERE/build/native/ph-native"
