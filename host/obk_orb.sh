#!/bin/sh
# Verify the C orb field port (obk_field_mesh) against the upstream TypeScript.
#
# Requires node >= 22 (native TypeScript type stripping), a C compiler and
# python3. Nothing here touches the device or the firmware build.
set -e
cd "$(dirname "$0")"
mkdir -p build/obk_orb
cc -O2 -std=gnu11 -Wall -Wextra -Iobk_orb_stubs -I../main -o build/obk_orb_dump \
    obk_orb_dump.c ../main/obk_orb_model.c ../main/obk_orb_raster.c obk_orb_stubs/lvgl_fake.c \
    ../main/obk_palette.c -lm
node obk_orb_ref.mjs > build/obk_orb/ref.tsv
./build/obk_orb_dump > build/obk_orb/port.tsv
python3 - <<'PY'
import sys

def load(path):
    rows = {}
    for line in open(path):
        f = line.rstrip("\n").split("\t")
        rows[tuple(f[:4])] = [float(v) for v in f[4:7]]
    return rows

ref = load("build/obk_orb/ref.tsv")
port = load("build/obk_orb/port.tsv")
if ref.keys() != port.keys():
    print(f"field_parity FAILED (row mismatch: ref {len(ref)}, port {len(port)})")
    sys.exit(1)
worst, at = 0.0, None
for k, rgb in ref.items():
    d = max(abs(a - b) for a, b in zip(rgb, port[k]))
    if d > worst:
        worst, at = d, k
if worst > 1.0:
    print(f"field_parity FAILED (max {worst:.4f}/255 at {','.join(at)})")
    sys.exit(1)
print(f"field_parity ok (max |dRGB| = {worst:.4f}/255)")
PY

./build/obk_orb_dump --states build/obk_orb
python3 - <<'PY'
from shot2png import png

W = 466
for s in ("idle", "listening", "thinking", "streaming", "done", "error"):
    png(f"build/obk_orb/{s}.png", W, W, open(f"build/obk_orb/{s}.rgb", "rb").read())
PY
node obk_orb_ref_html.mjs > obk_orb_ref.html
echo "wrote build/obk_orb/<state>.png ×6 and obk_orb_ref.html — open it and compare by eye"
