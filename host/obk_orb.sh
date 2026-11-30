#!/bin/sh
# Verify the C orb field port (obk_field_mesh) against the upstream TypeScript,
# and render every orb state once per OPENBOT_ORB_TINT variant.
#
# Requires node >= 22 (native TypeScript type stripping), a C compiler and
# python3. Nothing here touches the device or the firmware build.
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
    cc -O2 -std=gnu11 -Wall -Wextra -Werror $(flags "$v") -Iobk_orb_stubs -I../main \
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

for v in $VARIANTS; do
    mkdir -p "build/obk_orb/$v"
    "./build/obk_orb_dump_$v" --states "build/obk_orb/$v"
done
python3 - $VARIANTS <<'PY'
import sys

from shot2png import png

W = 466
STATES = ("idle", "listening", "thinking", "streaming", "done", "error")
variants = sys.argv[1:]
for v in variants:
    for s in STATES:
        png(f"build/obk_orb/{v}/{s}.png", W, W, open(f"build/obk_orb/{v}/{s}.rgb", "rb").read())

# done's wrapper is the identity, so every variant must draw it identically:
# PERPIXEL skips its pass and LOWRES's clamped identity matrices change nothing.
done = {v: open(f"build/obk_orb/{v}/done.rgb", "rb").read() for v in variants}
if len(set(done.values())) != 1:
    print("tint_identity FAILED (done differs between " + ", ".join(variants) + ")")
    sys.exit(1)
print("tint_identity ok (done is identical in " + ", ".join(variants) + ")")
PY
node obk_orb_ref_html.mjs $VARIANTS > obk_orb_ref.html
echo "wrote build/obk_orb/<variant>/<state>.png and obk_orb_ref.html — open it and compare by eye"
