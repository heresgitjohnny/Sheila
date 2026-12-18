#!/bin/sh
# Tests that run on a computer, without the board. Needs gcc, cmake, ninja, IDF_PATH, and LVGL 9.4 in
# LVGL_PATH. `pip install pycognito` for the sign-in comparison.
set -e
cd "$(dirname "$0")"
out=${OUT:-/tmp/sheila-host-tests}
mkdir -p "$out"
mbedtls=$IDF_PATH/components/mbedtls/mbedtls
cjson=$IDF_PATH/components/json/cJSON
gcc -O2 -w -fsanitize=address,undefined -I../main -I$mbedtls/include test_logic.c \
    ../main/face.c ../main/srp.c ../main/talk.c ../main/text.c $mbedtls/library/*.c -o "$out/logic"
"$out/logic"
python3 test_srp.py "$out/logic"
gcc -g -O1 -Wall -Wno-unused-function -Wno-format-truncation -fsanitize=address,undefined -include shim/shim.h -Ishim -I../main \
    -I$cjson -I$mbedtls/include simulate.c ../main/app.c ../main/talk.c ../main/text.c $cjson/cJSON.c -lpthread -lm -o "$out/app"
ASAN_OPTIONS=detect_leaks=0 "$out/app"
cmake -S . -B "$out/screens" -G Ninja -DLVGL_PATH="$LVGL_PATH" >/dev/null
ninja -C "$out/screens" >/dev/null 2>&1
(cd "$out" && ASAN_OPTIONS=detect_leaks=0 ./screens/screens "$OLDPWD/logo.png")
