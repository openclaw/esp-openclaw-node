#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Linux integration test. The real client is restricted to a loopback fixture
# by test_loopback(); no live gateway, radio, serial device, or tokens.
set -euo pipefail
if [[ ${1:-} == --help ]]; then
    echo "usage: bash tests/loopback.sh WORK_DIRECTORY"
    exit 0
fi
if [[ $# != 1 || ! $1 =~ [^[:space:]] ]]; then
    echo "Expected the --work directory from tools/build.py" >&2
    exit 2
fi
umask 077
ex=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$ex/../.." && pwd)
work=$(cd -- "$1" && pwd)
build="$work/build"
n="$root/components/esp-openclaw-node"
p="$root/components/esp-openclaw-node-provisioning"
s="$root/examples/esp32-node/main"
fixture="$ex/tests/loopback"
out=$(mktemp -d "$build/loopback.XXXXXXXX")
cd "$out"
# Use the same pinned mbed TLS release as the board, not a simulated TLS API.
tls="$work/sdk/components/mbedtls/mbedtls_v3/mbedtls"
host="$build/host-tls"
tls_len=$(awk '$2 == "CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN" {print $3}' "$build/config/sdkconfig.h" | sort -u)
[[ $tls_len =~ ^[0-9]+$ ]]
tls_flag="-DMBEDTLS_SSL_OUT_CONTENT_LEN=$tls_len"
cmake -S "$tls" -B "$host" -G Ninja -DCMAKE_MAKE_PROGRAM="$work/venv/bin/ninja" -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF \
    -DCMAKE_C_FLAGS="$tls_flag" -DGEN_FILES=OFF -DCMAKE_BUILD_TYPE=MinSizeRel -DMBEDTLS_FATAL_WARNINGS=OFF
cmake --build "$host" --target mbedtls -j 2
mkdir -p inc/{driver,freertos,lwip} obj
# The mock.h pre-include supplies only the SDK APIs referenced by these sources.
for h in esp_{err,log,event,transport_ws,system,timer,ota_ops,heap_caps,wifi,crt_bundle,console} \
         freertos/{FreeRTOS,task,semphr,queue,event_groups} driver/{uart,gpio,adc} \
         nvs nvs_flash sodium tcpip_adapter lwip/{inet,sockets}; do
    touch inc/"$h".h
done
grep -E '^#define CONFIG_(ESP_OPENCLAW_NODE_|IDF_TARGET)' "$build/config/sdkconfig.h" >inc/sdkconfig.h
opts=(-g -O1 -no-pie -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread)
cflags=("$tls_flag" -std=gnu11 -Wall -Werror=implicit-function-declaration -Werror=incompatible-pointer-types
    -I "$tls/include" -I "$ex/main/compat" -I "$ex/main" -I inc -include "$fixture/mock.h"
    -I "$n/include" -I "$n/private_include" -I "$p/include" -I "$s"
    -I "$work/lib/cJSON" -I "$work/lib/wslay/lib/includes" -DHAVE_ARPA_INET_H=1
    -DWSLAY_VERSION='"1.1.1"' -DCJSON_NESTING_LIMIT=16)
files=("$n"/src/*.c "$p"/esp_openclaw_node_{common_device_node_cmd,example_json,example_repl_cmd,example_saved_session_reconnect}.c
    "$s"/esp_openclaw_node_example_{cmd,gpio_node_cmd}.c "$ex"/main/{adc,app_main,params,trust,wifi,ws_client,endpoint,project,link}.c
    "$work/lib/cJSON/cJSON.c" "$build"/esp-idf/wslay/frame/{wslay_frame,wslay_net}.c
    "$work/sdk/components/console/split_argv.c" "$fixture/mock.c")
objects=()
for f in "${files[@]}"; do
    o=obj/$(basename "$f").o
    objects+=("$o")
    defs=()
    case "$f" in
        */wifi.c) defs=(-include "$fixture/station.h");;
        */adc.c|*/esp_openclaw_node_example_gpio_node_cmd.c)
            defs=(-Desp_openclaw_node_example_parse_json_params=oc_parse_io_params);;
        */esp_openclaw_node_example_repl_cmd.c)
            defs=(-Desp_console_cmd_register=oc_console_register);;
    esac
    cc "${opts[@]}" "${cflags[@]}" "${defs[@]}" -c "$f" -o "$o"
done
libs=("$host"/library/lib{mbedtls,mbedx509,mbedcrypto}.a)
for name in sodium bsd; do
    soname=$(python3 -c 'import ctypes.util,sys; print(ctypes.util.find_library(sys.argv[1]) or "")' "$name")
    [[ -n "$soname" ]] || { echo "Missing host library: $name" >&2; exit 1; }
    libs+=("-l:$soname")
done
cc "${opts[@]}" "${objects[@]}" "${libs[@]}" -lm -o host-test
export OC_TEST_CLIENT="$out/host-test"
python3 -u "$fixture/exchange.py"
