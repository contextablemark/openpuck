#!/bin/sh
# Check the home field's device renderer (main/obk_home_raster.c) against the
# float port of OpenBot's shader (host/obk_home_ref.c), and pin its pixels:
#   parity    every case in obk_home_tool.c, device against reference, at the
#             default dot scale (140) with the glow and with the rings only,
#             and at 100 (the web's), 200 (the ring 0 sprites reach their
#             cells' edges: the per-pixel cell test) and 250: gradient pixels
#             under one RGB565 step, dot pixels within two
#   overlay   ink drawn over ring 0 after the field (as ui.c's rim word and
#             Wi-Fi bars are) and then wiped never comes back: with the rings
#             alone the next frame is the field alone, with the glow within a
#             stripe cycle
#   spectrum  the spectrum ring (listening) against its float reference at
#             several band and voice levels, gains and flicker phases, over
#             the glow and the rings only, and at ring gain 175; and the
#             incremental frames with it fading in, following a voice and
#             fading out: nothing left behind, every changed pixel invalidated
#   seq       60 incremental frames, 8 stripes (the default), 4, 1, and rings
#             only, and at scale 200: every changed pixel invalidated, no dot left behind
#             (the canvas is the gradient as each band was drawn, plus this
#             frame's dots), at most 26 areas, and with one stripe the last
#             frame equal to a fresh one
#   face      main/face_obk_home.c driven through ui_face_t: the energy per
#             session state, the rings' fast rise and the web's 5/s ease, the
#             intro on activation and on a session start, the frozen hold and
#             each ring's direction and speed; the spectrum ring's fades; and
#             the caption through the real font and a model of the playback
#             ring: shown at playback not arrival, the user's words never,
#             cleared at once by a flush, by listening or by a frozen session,
#             faded when the speech ends, nothing left behind, only its own
#             box invalidated, the centre handed back to the status word,
#             nothing of an interrupted (muted) turn, and its width inside
#             ring 0 at R 179 and 120
#   idle      the idle clock (main/obk_home_idle.c, face_obk_home.c's
#             obk_home_idle_frame): its rings, dimmed and with their centre
#             drifted, against the reference (idleparity) and incrementally
#             (--idle seq); and through the face, built at the defaults and as
#             the board runs it (rings only, gain 175): the fade from the
#             session's rings, the rings and the time each against a float
#             reference, a minute changing (only the time's box and the dots
#             invalidated, nothing left of the old time), 24-hour and the
#             next alarm, drift, colour, the low-battery mark (only while low
#             and not charging, against a float reference, redrawn only when
#             it changes), waking into a session with the intro, and starting
#             over the stopwatch or a ring; and at a 200 ms idle frame, the
#             rings and the fade in real time
#   caption   the speaking caption's logic (main/obk_caption.c): chunks by
#             measured width, pacing by bytes, alignment to playback, the last
#             sentence, barge-in, UTF-8
#   golden    the case frames (glow and rings-only variants, default dot
#             scale, the spectrum and idle cases too; the same as the board
#             draws them, rings only at gain 175; the idle clock with its time
#             and the low-battery mark as the board draws it; and the board's
#             caption, a line up and one fading) against the SHA-256s in
#             testdata/obk_home/states.sha256
#
# With OBK_HOME_VIDEO set to the web's reference recording (1464x1158, 30 fps:
# "Orb Animation.mov"), it also extracts the frames it needs into
# OBK_HOME_FRAMES (default build/obk_home/video) and writes the contact sheet,
# build/obk_home/sheet.png: video against reference through the intro and the
# loop, the rings close up, and the puck, device against reference.
#
# Requires a C compiler and python3 (and ffmpeg for the sheet). Nothing here
# touches the device or the firmware build.
#
# REGENERATING THE GOLDEN HASHES, after an intended change to what the field
# draws: check everything else passes and look at the PNGs, then
#   OBK_HOME_GOLDEN=update sh host/obk_home.sh
# and commit testdata/obk_home/states.sha256 with the change. They were made on
# macOS arm64 with Apple clang and -ffp-contract=off; elsewhere a mismatch may
# be libm, not a regression: compare the PNGs first.
set -e
cd "$(dirname "$0")"
OUT=build/obk_home
mkdir -p "$OUT"
cc -O2 -std=gnu11 -Wall -Wextra -Werror -ffp-contract=off -DOBK_HOST_TEST \
    -Iobk_stubs -I../main -I. -o build/obk_home_tool \
    obk_home_tool.c obk_home_ref.c ../main/obk_home_raster.c obk_stubs/lvgl_fake.c -lm
T=./build/obk_home_tool
# The face reads its Kconfig values; these are the defaults (obk_stubs's
# sdkconfig.h is empty). It is built three times: at the defaults, and
# as the board runs it (rings only, ring gain 175), which also writes the
# idle clock's golden frames; and so again at R 120, the rings drawn smaller,
# for the caption's width and the low-battery mark's place, and with the idle
# clock drawing every 200 ms, for its rings' and fade's speed.
FACE_CFG="-DCONFIG_OPENBOT_HOME_FIELD=1 -DCONFIG_OPENBOT_HOME_DOT_SCALE_PCT=140 \
    -DCONFIG_OPENBOT_HOME_GLOW_GAIN_PCT=100 -DCONFIG_OPENBOT_HOME_ATTACK_HZ=20 \
    -DCONFIG_OPENBOT_HOME_INTRO_ON_SESSION=1 -DCONFIG_OPENBOT_HOME_PHASE_TIMING=1 \
    -DCONFIG_OPENBOT_HOME_LISTEN_SPECTRUM=1 -DCONFIG_OPENBOT_HOME_SPEAK_CAPTION=1 -DCONFIG_OPENBOT_HOME_CAPTION_WHITE_PCT=20 \
    -DCONFIG_OPENBOT_HOME_IDLE_CLOCK=1 -DCONFIG_OPENBOT_HOME_IDLE_GAIN_PCT=70 \
    -DCONFIG_OPENBOT_HOME_STOPWATCH=1"
FACE_SRC="obk_home_face_test.c obk_home_ref.c ../main/face_obk_home.c ../main/obk_home_raster.c ../main/obk_caption.c \
    ../main/obk_home_caption.c ../main/obk_home_idle.c ../main/font_panel_28.c ../main/font_panel_18.c \
    ../main/font_clock_52.c ../main/font_clock_15.c ../main/panel_geom.c ../main/stopwatch.c obk_stubs/lvgl_fake.c"
cc -O2 -std=gnu11 -Wall -Wextra -Werror -ffp-contract=off -DOBK_HOST_TEST $FACE_CFG \
    -DCONFIG_OPENBOT_HOME_GLOW=1 -DCONFIG_OPENBOT_HOME_GLOW_STRIPES=8 -DCONFIG_OPENBOT_HOME_RING_GAIN_PCT=100 \
    -DCONFIG_OPENBOT_HOME_R_PX=179 -DCONFIG_OPENBOT_HOME_IDLE_FRAME_MS=100 \
    -DPANEL_SIZE=466 -DLV_LVGL_H_INCLUDE_SIMPLE -Iobk_stubs -I../main -I. -o build/obk_home_face_test \
    $FACE_SRC -lm
for v in r179:179:100 r120:120:100 i200:179:200; do
    name=${v%%:*} r=${v#*:} ms=${r#*:} r=${r%%:*}
    cc -O2 -std=gnu11 -Wall -Wextra -Werror -ffp-contract=off -DOBK_HOST_TEST $FACE_CFG \
        -DCONFIG_OPENBOT_HOME_GLOW=0 -DCONFIG_OPENBOT_HOME_RING_GAIN_PCT=175 -DCONFIG_OPENBOT_HOME_R_PX=$r \
        -DCONFIG_OPENBOT_HOME_IDLE_FRAME_MS=$ms \
        -DPANEL_SIZE=466 -DLV_LVGL_H_INCLUDE_SIMPLE -Iobk_stubs -I../main -I. -o build/obk_home_face_board_$name \
        $FACE_SRC -lm
done
# And the caption's logic on its own, with a stub font.
cc -O2 -std=gnu11 -Wall -Wextra -Werror -I../main -o build/obk_caption_test obk_caption_test.c ../main/obk_caption.c

fail=0
$T parity || fail=1
$T --rings parity || fail=1
$T --scale 100 parity || fail=1
$T --scale 200 parity || fail=1
$T --scale 200 --rings parity || fail=1
$T --scale 250 parity || fail=1
$T seq || fail=1
$T --stripes 4 seq || fail=1
$T --stripes 1 seq || fail=1
$T --rings seq || fail=1
$T --scale 200 seq || fail=1
$T --scale 200 --rings seq || fail=1
$T overlay || fail=1
$T rotcarry || fail=1
$T --stripes 4 overlay || fail=1
$T --rings overlay || fail=1
$T --rings --gain 175 overlay || fail=1
$T specparity || fail=1
$T --rings specparity || fail=1
$T --rings --gain 175 specparity || fail=1
$T --spec seq || fail=1
$T --rings --spec seq || fail=1
$T --rings --gain 175 --spec seq || fail=1
$T --stripes 1 --spec seq || fail=1
$T --scale 200 --rings --spec seq || fail=1
$T idleparity || fail=1
$T --rings idleparity || fail=1
$T --rings --gain 175 idleparity || fail=1
$T --scale 200 --rings idleparity || fail=1
$T --idle seq || fail=1
$T --rings --gain 175 --idle seq || fail=1
$T --stripes 1 --idle seq || fail=1
$T --scale 200 --rings --idle seq || fail=1
./build/obk_home_face_test || fail=1
./build/obk_home_face_board_r179 || fail=1
./build/obk_home_face_board_r120 || fail=1
./build/obk_home_face_board_i200 || fail=1
./build/obk_caption_test || fail=1

VARIANTS="glow rings board idle face"
for v in $VARIANTS; do
    rm -rf "$OUT/$v"
    mkdir -p "$OUT/$v"
    case $v in
    rings) $T --rings states "$OUT/$v" || fail=1 ;;
    board) $T --rings --gain 175 states "$OUT/$v" || fail=1 ;;
    face) ./build/obk_home_face_board_r179 --golden-caption "$OUT/$v" || fail=1 ;;
    idle) ./build/obk_home_face_board_r179 --golden "$OUT/$v" || fail=1 ;;
    *) $T states "$OUT/$v" || fail=1 ;;
    esac
done
python3 - "${OBK_HOME_GOLDEN:-check}" "$OUT" $VARIANTS <<'PY' || fail=1
import glob
import hashlib
import os
import sys

from shot2png import png

mode, out, variants = sys.argv[1], sys.argv[2], sys.argv[3:]
GOLDEN = "testdata/obk_home/states.sha256"
got = {}
for v in variants:
    for path in sorted(glob.glob(f"{out}/{v}/*.rgb")):
        data = open(path, "rb").read()
        png(path[:-4] + ".png", 466, 466, data)
        got[f"{v}/{os.path.basename(path)}"] = hashlib.sha256(data).hexdigest()
if mode == "update":
    os.makedirs(os.path.dirname(GOLDEN), exist_ok=True)
    with open(GOLDEN, "w") as f:
        f.write("# SHA-256 of host/obk_home.sh's case frames, build/obk_home/<variant>/<case>.rgb.\n"
                "# On an intended change: OBK_HOME_GOLDEN=update sh host/obk_home.sh (see its header).\n")
        for k, h in got.items():
            f.write(f"{h}  {k}\n")
    print(f"golden updated ({len(got)} hashes in {GOLDEN})")
    sys.exit(0)
want = {}
for line in open(GOLDEN):
    if line.strip() and not line.startswith("#"):
        h, k = line.split()
        want[k] = h
diff = sorted(k for k in set(got) | set(want) if got.get(k) != want.get(k))
if diff:
    print(f"golden FAILED ({len(diff)} of {len(want)} frames differ: {', '.join(diff)}; "
          "if intended, see REGENERATING THE GOLDEN HASHES in host/obk_home.sh)")
    sys.exit(1)
print(f"golden ok ({len(got)} frames match {GOLDEN})")
PY

if [ "$fail" -ne 0 ]; then
    echo "obk_home FAILED"
    exit 1
fi

if [ -n "$OBK_HOME_VIDEO" ]; then
    FR=${OBK_HOME_FRAMES:-$OUT/video}
    mkdir -p "$FR"
    for f in 3 10 18 26 38 120 270 570 780 990; do
        n=$(printf '%04d' "$f")
        [ -s "$FR/f$n.rgb" ] || ffmpeg -v error -y -i "$OBK_HOME_VIDEO" -vf "select=eq(n\,$f)" \
            -frames:v 1 -f rawvideo -pix_fmt rgb24 "$FR/f$n.rgb"
    done
    $T puck "$OUT"
    size=$($T sheet "$FR" "$OUT")
    python3 - "$OUT" $size <<'PY'
import sys

from shot2png import png

out, w, h = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
png(f"{out}/sheet.png", w, h, open(f"{out}/sheet.rgb", "rb").read())
for side in ("dev", "ref"):
    for name in ("rest", "ready", "voice", "intro03", "intro06"):
        png(f"{out}/{side}_{name}.png", 466, 466, open(f"{out}/{side}_{name}.rgb", "rb").read())
PY
    echo "wrote $OUT/sheet.png"
fi
echo "obk_home ok"
