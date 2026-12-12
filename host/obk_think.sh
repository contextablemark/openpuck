#!/bin/sh
# Exercise main/obk_think.c (the think fallback) against the real cJSON, under ASan.
#
#   ./obk_think.sh     run the checks
set -e
cd "$(dirname "$0")"

mkdir -p build
CJSON=${IDF_PATH:-$HOME/esp/esp-idf}/components/json/cJSON
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
cc -O1 -g -std=gnu11 $SAN -w -I$CJSON -c -o build/obk_think_cjson.o $CJSON/cJSON.c
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror $SAN -I../main -I$CJSON \
   -o build/obk_think_test obk_think_test.c ../main/obk_think.c build/obk_think_cjson.o
./build/obk_think_test
