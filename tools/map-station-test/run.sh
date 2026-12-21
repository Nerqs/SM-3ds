#!/bin/bash
# Host check of the map stations without the pause menu, tools/map-station-test/map_station_test.c.
# Usage: tools/map-station-test/run.sh /path/to/rom.sfc
set -e
ROM=$(realpath "$1")
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=${WORK:-/tmp/sm-map-station-test}
mkdir -p "$WORK/saves"
S=$ROOT/sm
SRCS=$(ls $S/src/*.c $S/src/snes/*.c | grep -v "/main.c\|opengl.c\|glsl_shader.c")
gcc -O2 -fno-strict-aliasing -I"$S" -I"$ROOT/source" -I"$ROOT/third_party/sdl_keys" \
    -DSYSTEM_VOLUME_MIXER_AVAILABLE=0 -DFULL_NATIVE -DSM_WARP_DEBUG -w $SRCS "$ROOT/source/sm_map.c" "$ROOT/source/sm_warp.c" \
    "$ROOT/tools/map-station-test/map_station_test.c" -o "$WORK/map_station_test" -lm
cd "$WORK" && ./map_station_test "$ROM" 2>&1 | grep -v "^Warning\|Unable\|v1=\|\*\*\* \|arrival:"
