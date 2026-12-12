#!/bin/sh
# Exercise main/obk_client.c on a laptop, against a fake esp_http_client.
#
#   ./obk_client.sh     run the checks
#
# The real module is compiled; only the HTTP stack beneath it is faked, which is
# what makes "the server never answers" and "a 100 KB body" things that can be
# tested at all.
set -e
cd "$(dirname "$0")"

mkdir -p build
CJSON=${IDF_PATH:-$HOME/esp/esp-idf}/components/json/cJSON
cc -O2 -std=gnu11 -Wall -Wextra -Iobk_client_stubs -I../main -I$CJSON \
   -o build/obk_client_test obk_client_test.c ../main/obk_client.c \
   obk_client_stubs/fake_http.c $CJSON/cJSON.c
./build/obk_client_test
