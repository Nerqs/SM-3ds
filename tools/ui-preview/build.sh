#!/bin/bash
# Renders the bottom-screen UI to PNGs on the host, with sample game data.
# Usage: SM_ROM=/path/to/rom.sfc tools/ui-preview/build.sh [outdir]
#   The ROM is needed: the map tab and the room list read it.
#   After the English shots, the player-facing tabs again in every UI language (ui_lang.c);
#   exits non-zero if a translation's format conversions differ from the English ones.
#   DEBUG_TOOLS=0 renders what a plain build shows (default 1, like build_3ds.sh); OLD3DS=1 the Old 3DS build.
# Needs gcc and python3 + Pillow.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:-/tmp/sm-ui-preview}
[ -n "$SM_ROM" ] || { echo "set SM_ROM to the Super Metroid ROM" >&2; exit 1; }
mkdir -p "$OUT"
printf '#pragma once\n#define DEBUG_TOOLS %s\n#define OLD3DS_BUILD %s\n#define UPDATE_REPO ""\n' "${DEBUG_TOOLS:-1}" "${OLD3DS:-0}" > "$OUT/build_config.h"
S=$ROOT/sm
SRCS=$(ls $S/src/*.c $S/src/snes/*.c | grep -v "/main.c\|opengl.c\|glsl_shader.c")
gcc -O1 -fno-strict-aliasing -I"$OUT" -I"$ROOT/tools/ui-preview/fake" -I"$ROOT/source" -I"$S" \
    -I"$ROOT/third_party/sdl_keys" -DSYSTEM_VOLUME_MIXER_AVAILABLE=0 -DFULL_NATIVE \
    -w $SRCS \
    "$ROOT/source/bottom_ui.c" "$ROOT/source/ui_draw.c" "$ROOT/source/ui_font.c" "$ROOT/source/ui_lang.c" "$ROOT/source/lang_file.c" -DLANG_DIR="\"$ROOT/romfs/lang\"" "$ROOT/source/states_store.c" "$ROOT/tools/ui-preview/fake/retro_ach_stub.c" "$ROOT/tools/ui-preview/fake/updater_stub.c" "$ROOT/tools/ui-preview/fake/ftp_stub.c" "$ROOT/source/cheats.c" "$ROOT/source/sm_map.c" "$ROOT/source/sm_warp.c" "$ROOT/source/debug_tools.c" "$ROOT/source/scene_rec.c" "$ROOT/source/stereo_depth.c" "$ROOT/source/modern_controls.c" "$ROOT/source/intro_skip.c" "$ROOT/source/auto_bomb.c" "$ROOT/source/auto_run.c" "$ROOT/source/game_settings.c" "$ROOT/source/game_text.c" "$ROOT/source/game_text_screens.c" \
    "$ROOT/tools/ui-preview/preview.c" -o "$OUT/preview" -lm
python3 -c "
import os, struct
from PIL import Image
p = '$ROOT/screenshots/gameplay_wide.png'
if os.path.exists(p):
    im = Image.open(p).convert('RGB').resize((200, 120), Image.BILINEAR)
    with open('$OUT/state_shot.bin', 'wb') as f:
        for y in range(120):
            for x in range(200):
                r, g, b = im.getpixel((x, y))
                f.write(struct.pack('<H', ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)))
"
(cd "$OUT" && rm -f shot*.ppm shot*.png config.ini && ./preview "$SM_ROM" && python3 - <<'PY'
from PIL import Image
import glob
for f in sorted(glob.glob('shot*.ppm')):
    Image.open(f).resize((640, 480), Image.NEAREST).save(f.replace('.ppm', '.png'))
    print(f.replace('.ppm', '.png'))
PY
)
