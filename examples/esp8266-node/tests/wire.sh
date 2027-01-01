#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
if [[ ${1:-} == --help ]]; then
    echo "usage: OC8266_DEPS=... BUILD_DIR=... bash tests/wire.sh"
    exit 0
fi
cd "$(dirname "$0")/.."
: "${OC8266_DEPS:?set OC8266_DEPS to the directory containing wslay and cJSON}"
: "${BUILD_DIR:?set BUILD_DIR to the ESP8266 build directory}"
frame="$BUILD_DIR/esp-idf/wslay/frame"
"${CC:-cc}" -std=c11 -g -O1 -Wall -Wextra -Werror -no-pie -fno-omit-frame-pointer \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I main -I ../../components/esp-openclaw-node/include -I "$OC8266_DEPS/cJSON" \
    -I "$OC8266_DEPS/wslay/lib/includes" -DHAVE_ARPA_INET_H=1 -DWSLAY_VERSION='"1.1.1"' \
    -DCJSON_NESTING_LIMIT=16 tests/test_wire.c main/{project,endpoint,link}.c \
    "$OC8266_DEPS/cJSON/cJSON.c" "$frame"/{wslay_frame,wslay_net}.c -lm -o "$BUILD_DIR/wire-test"
"$BUILD_DIR/wire-test"
