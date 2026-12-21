#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run from a clean checkout with IDF activated. Only mutate a temporary copy.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git checkout-index --all --prefix="$tmp/"
project="$tmp/port/esp-idf/tests/mqtt_target"
cat >>"$project/main/CMakeLists.txt" <<'CMAKE'
target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=outbox_get_size")
CMAKE
cat >>"$project/main/probe.c" <<'C'
uint64_t __real_outbox_get_size(outbox_handle_t);
uint64_t __wrap_outbox_get_size(outbox_handle_t box) { return __real_outbox_get_size(box); }
C
status=0
IDF_TARGET=esp32s3 idf.py -C "$project" -B "$tmp/out" build >"$tmp/build.log" 2>&1 || status=$?
if [[ $status == 0 || -f "$tmp/out/mqtt_target.bin" ]] ||
   ! grep -F 'unverified MQTT link for outbox_get_size' "$tmp/build.log"; then
    tail -40 "$tmp/build.log"
    exit 1
fi
echo "incorrect link rejected (idf.py=$status), no application BIN"
