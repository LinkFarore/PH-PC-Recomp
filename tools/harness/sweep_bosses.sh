#!/usr/bin/env bash
# Every boss fight, each loaded from the save made in that boss's dungeon.
cd "$(dirname "$0")/../.."
OUT=${1:-build/harness/bosses2}
run() { python3 tools/harness/run.py --saves "$1" --slots "$2" --scenarios arena --warp "$3" --out "$OUT/$1-$3"; }
run dungeon1 2 boss_flame
run dungeon2 1 boss_wind
run dungeon3 1 boss_pluck
run dungeon4 1 boss_ghost
run dungeon5 1 boss_power:0:3
run dungeon6 1 boss_water
run dungeon7 1 boss_wisdom
run finalboss 1 boss_last1
run finalboss 1 boss_last2
run finalboss 1 boss_last3
