#!/bin/sh
# Exercise main/obk_user.c (the person's name) against the real cJSON and an
# in-memory NVS, under ASan/UBSan.
#
#   ./obk_user.sh     run the checks
set -e
cd "$(dirname "$0")"

mkdir -p build
CJSON="${IDF_PATH:-$HOME/esp/esp-idf}/components/json/cJSON"
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
cc -O1 -g -std=gnu11 $SAN -w -I"$CJSON" -c -o build/obk_user_cjson.o "$CJSON/cJSON.c"
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror $SAN -Iobk_user_stubs -I../main -I"$CJSON" \
   -o build/obk_user_test obk_user_test.c ../main/obk_user.c ../main/obk_user_prompt.c build/obk_user_cjson.o
./build/obk_user_test
