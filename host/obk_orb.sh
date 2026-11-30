#!/bin/sh
# Verify the C orb port against the upstream TypeScript and its own definitions,
# and render every orb state once per OPENBOT_ORB_TINT variant:
#   field_parity   the pre-blur mesh (obk_field_mesh) against obk_orb_ref.mjs
#   ov_lut         the dot overlay LUT and its knock-out blend against
#                  F = clamp((m - .5) 2C + .5), gap F, dot max(2F - 1, 0)
#   tint_identity  done (identity wrapper) is the same in every variant
#   tint_perpixel  each PERPIXEL frame against its untinted twin put through a
#                  float CSS saturate(S) -> clamp -> hue-rotate(H) -> clamp
#   golden         the 12 state dumps (6 states x 2 variants) against the
#                  SHA-256s in testdata/obk_orb/states.sha256
#
# Requires node >= 22 (native TypeScript type stripping), a C compiler and
# python3. Nothing here touches the device or the firmware build.
#
# REGENERATING THE GOLDEN HASHES. They pin the exact pixels, so any intended
# change to what the orb draws (or to its presets or palette) breaks them. After
# such a change, check that every other check passes and look at
# obk_orb_ref.html, then
#   OBK_ORB_GOLDEN=update sh host/obk_orb.sh
# rewrites testdata/obk_orb/states.sha256; commit it with the change. The
# hashes depend on the host compiler and libm (made on macOS arm64 with Apple
# clang; -ffp-contract=off keeps FMA contraction out of them), so on another
# platform a mismatch may be libm, not a regression: compare the PNGs first.
set -e
cd "$(dirname "$0")"
mkdir -p build/obk_orb

# One dump per tint variant: name, then the extra compiler flags.
VARIANTS="lowres perpixel"
flags() {
    case "$1" in
    lowres) echo "" ;;
    perpixel) echo "-DCONFIG_OPENBOT_ORB_TINT_PERPIXEL=1" ;;
    esac
}
for v in $VARIANTS; do
    cc -O2 -std=gnu11 -Wall -Wextra -Werror -ffp-contract=off -DOBK_HOST_TEST $(flags "$v") \
        -Iobk_orb_stubs -I../main \
        -o "build/obk_orb_dump_$v" \
        obk_orb_dump.c ../main/obk_orb_model.c ../main/obk_orb_raster.c obk_orb_stubs/lvgl_fake.c \
        ../main/obk_palette.c -lm
done

node obk_orb_ref.mjs > build/obk_orb/ref.tsv
for v in $VARIANTS; do
    "./build/obk_orb_dump_$v" > "build/obk_orb/port_$v.tsv"
    python3 - "$v" <<'PY'
import sys

def load(path):
    rows = {}
    for line in open(path):
        f = line.rstrip("\n").split("\t")
        rows[tuple(f[:4])] = [float(v) for v in f[4:7]]
    return rows

v = sys.argv[1]
ref = load("build/obk_orb/ref.tsv")
port = load(f"build/obk_orb/port_{v}.tsv")
if ref.keys() != port.keys():
    print(f"field_parity[{v}] FAILED (row mismatch: ref {len(ref)}, port {len(port)})")
    sys.exit(1)
worst, at = 0.0, None
for k, rgb in ref.items():
    d = max(abs(a - b) for a, b in zip(rgb, port[k]))
    if d > worst:
        worst, at = d, k
if worst > 1.0:
    print(f"field_parity[{v}] FAILED (max {worst:.4f}/255 at {','.join(at)})")
    sys.exit(1)
print(f"field_parity[{v}] ok (max |dRGB| = {worst:.4f}/255)")
PY
done

# The rest report every failure before the script fails. The LUT is built the
# same way in every variant; it is checked in each build anyway.
fail=0
for v in $VARIANTS; do
    printf '[%s] ' "$v"
    "./build/obk_orb_dump_$v" --check-ov || fail=1
done

for v in $VARIANTS; do
    rm -rf "build/obk_orb/$v"
    mkdir -p "build/obk_orb/$v/untinted"
    "./build/obk_orb_dump_$v" --states "build/obk_orb/$v"
done
python3 - "${OBK_ORB_GOLDEN:-check}" $VARIANTS <<'PY' || fail=1
import hashlib
import math
import sys

from shot2png import png

W = 466
STATES = ("idle", "listening", "thinking", "streaming", "done", "error")
GOLDEN = "testdata/obk_orb/states.sha256"
mode, variants = sys.argv[1], sys.argv[2:]
failed = False


def rgb(v, name):
    return open(f"build/obk_orb/{v}/{name}.rgb", "rb").read()


for v in variants:
    for s in STATES:
        png(f"build/obk_orb/{v}/{s}.png", W, W, rgb(v, s))

# done's wrapper is the identity, so every variant must draw it identically:
# PERPIXEL skips its pass and LOWRES's clamped identity matrices change nothing.
done = {v: rgb(v, "done") for v in variants}
if len(set(done.values())) != 1:
    print("tint_identity FAILED (done differs between " + ", ".join(variants) + ")")
    failed = True
else:
    print("tint_identity ok (done is identical in " + ", ".join(variants) + ")")


# PERPIXEL's wrapper, per pixel, against the W3C filter matrices in float, each
# step clamped as CSS clamps it. The untinted twin is RGB565, so each channel is
# taken at the middle of its bin; that and the raster's fixed point stay within
# one RGB565 step. The dumps widen v to v * 255 / max, which narrows back exactly.
def to565(b):
    return [((b[i] * 31 + 127) // 255, (b[i + 1] * 63 + 127) // 255, (b[i + 2] * 31 + 127) // 255)
            for i in range(0, len(b), 3)]


def saturate(s):
    return ((0.213 + 0.787 * s, 0.715 - 0.715 * s, 0.072 - 0.072 * s),
            (0.213 - 0.213 * s, 0.715 + 0.285 * s, 0.072 - 0.072 * s),
            (0.213 - 0.213 * s, 0.715 - 0.715 * s, 0.072 + 0.928 * s))


def hue_rotate(deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return ((0.213 + 0.787 * c - 0.213 * s, 0.715 - 0.715 * c - 0.715 * s, 0.072 - 0.072 * c + 0.928 * s),
            (0.213 - 0.213 * c + 0.143 * s, 0.715 + 0.285 * c + 0.140 * s, 0.072 - 0.072 * c - 0.283 * s),
            (0.213 - 0.213 * c - 0.787 * s, 0.715 - 0.715 * c + 0.715 * s, 0.072 + 0.928 * c + 0.072 * s))


def apply(m, x):
    return [min(max(m[j][0] * x[0] + m[j][1] * x[1] + m[j][2] * x[2], 0.0), 255.0) for j in range(3)]


if "perpixel" in variants:
    frames = [line.rstrip("\n").split("\t") for line in open("build/obk_orb/perpixel/frames.tsv")]
    if len(frames) != 7:
        print(f"tint_perpixel FAILED (frames.tsv lists {len(frames)} frames, want 7)")
        failed = True
    for name, S, H in frames:
        S, H = float(S), float(H)
        ms, mh = saturate(S), hue_rotate(H)
        want = {}
        nt = to565(rgb("perpixel", "untinted/" + name))
        pp = to565(rgb("perpixel", name))
        worst, at, bad = 0, None, 0
        for i, (a, b) in enumerate(zip(nt, pp)):
            e = want.get(a)
            if e is None:
                x = apply(mh, apply(ms, [a[0] * 8 + 3.5, a[1] * 4 + 1.5, a[2] * 8 + 3.5]))
                e = (min(int(x[0] // 8), 31), min(int(x[1] // 4), 63), min(int(x[2] // 8), 31))
                want[a] = e
            d = max(abs(p - q) for p, q in zip(e, b))
            if d > 1:
                bad += 1
            if d > worst:
                worst, at = d, (i % W, i // W, e, b)
        if worst > 1:
            print(f"tint_perpixel[{name}] FAILED (S {S:.3f}, H {H:.2f} deg: {bad} px off by more than "
                  f"one RGB565 step, worst {worst} at x={at[0]} y={at[1]}: want {at[2]}, got {at[3]})")
            failed = True
        else:
            print(f"tint_perpixel[{name}] ok (S {S:.3f}, H {H:.2f} deg, max {worst} RGB565 step)")

got = {f"{v}/{s}.rgb": hashlib.sha256(rgb(v, s)).hexdigest() for v in variants for s in STATES}
if mode == "update":
    with open(GOLDEN, "w") as out:
        out.write("# SHA-256 of host/obk_orb.sh's state dumps, build/obk_orb/<variant>/<state>.rgb.\n"
                  "# On an intended change: OBK_ORB_GOLDEN=update sh host/obk_orb.sh (see its header).\n")
        for k, h in got.items():
            out.write(f"{h}  {k}\n")
    print(f"golden updated ({len(got)} hashes in {GOLDEN})")
else:
    want = {}
    for line in open(GOLDEN):
        if line.strip() and not line.startswith("#"):
            h, k = line.split()
            want[k] = h
    diff = sorted(k for k in set(got) | set(want) if got.get(k) != want.get(k))
    if diff:
        print(f"golden FAILED ({len(diff)} of {len(want)} dumps differ: {', '.join(diff)}; "
              "if intended, see REGENERATING THE GOLDEN HASHES in host/obk_orb.sh)")
        failed = True
    else:
        print(f"golden ok ({len(got)} dumps match {GOLDEN})")
sys.exit(1 if failed else 0)
PY
if [ "$fail" -ne 0 ]; then
    echo "obk_orb FAILED"
    exit 1
fi
node obk_orb_ref_html.mjs $VARIANTS > obk_orb_ref.html
echo "wrote build/obk_orb/<variant>/<state>.png and obk_orb_ref.html — open it and compare by eye"
