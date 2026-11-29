#!/usr/bin/env bash
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
fixture=$(mktemp -d)
trap 'rm -rf "$fixture"' EXIT
mkdir -p "$fixture/tools" "$fixture/.tools/esp-idf-v6.1.1"
cp "$root/tools/activate_esp_idf.sh" "$fixture/tools/"
printf '%s\n' 'export IDF_PATH="$(dirname "${BASH_SOURCE[0]}")"' > "$fixture/.tools/esp-idf-v6.1.1/export.sh"
. "$fixture/tools/activate_esp_idf.sh"
test "$IDF_PATH" = "$fixture/.tools/esp-idf-v6.1.1"
test "$IDF_TOOLS_PATH" = "$fixture/.tools/espressif-v6.1.1"
