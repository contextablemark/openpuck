#!/bin/sh
# Verify the C palette port against the upstream TypeScript.
#
# Requires node >= 22 (native TypeScript type stripping) and a C compiler.
# Nothing here touches the device or the firmware build.
set -e
cd "$(dirname "$0")"
mkdir -p build
node obk_palette_ref.mjs > build/obk_palette.tsv
cc -O2 -std=gnu11 -Wall -Wextra -I../main -o build/obk_palette_test obk_palette_test.c ../main/obk_palette.c
./build/obk_palette_test build/obk_palette.tsv
