#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build from the index. Change only mqtt.c in the disposable test project.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
tmp=$(mktemp -d /tmp/mqtt-abi.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
git checkout-index --all --prefix="$tmp/"
project="$tmp/port/esp-idf/tests/mqtt_target"
# Reproduce the size-optimized S3 layout where the old link check passed.
echo CONFIG_COMPILER_OPTIMIZATION_SIZE=y >> "$project/sdkconfig.defaults"
for mode in enum header; do
    if [[ $mode == enum ]]; then
        option=-fshort-enums
        expected='unsupported MQTT compiler flag: -fshort-enums'
    else
        cp "$project/managed_components/espressif__mqtt/lib/include/mqtt_client_priv.h" "$tmp/port/esp-idf/"
        option=-fno-short-enums
        expected='unverified MQTT include: mqtt_client_priv.h'
    fi
    git show :port/CMakeLists.txt | sed "/mqtt_verify(.*)/a\\
        set_property(SOURCE \"\${dir}/esp-idf/mqtt.c\" APPEND PROPERTY COMPILE_OPTIONS $option)
" >"$tmp/port/CMakeLists.txt"
    status=0
    IDF_TARGET=esp32s3 idf.py -C "$project" -B "$tmp/out" build >"$tmp/build.log" 2>&1 || status=$?
    if [[ $status == 0 || -f "$tmp/out/mqtt_target.bin" ]] ||
       ! grep -F "$expected" "$tmp/build.log"; then
        tail -20 "$tmp/build.log"
        exit 1
    fi
    echo "$mode rejected (idf.py=$status), no application BIN"
done
