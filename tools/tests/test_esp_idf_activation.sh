#!/usr/bin/env bash
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
fixture=$(mktemp -d)
trap 'rm -rf "$fixture"' EXIT
(
    export HOME="$fixture"
    mkdir -p "$HOME/esp/esp-idf-v6.1.1" "$HOME/.espressif-v6.1.1"
    export IDF_PYTHON_ENV_PATH="$fixture/stale-5.5-python"
    cat > "$HOME/esp/esp-idf-v6.1.1/export.sh" <<'EXPORT'
test -z "${IDF_PYTHON_ENV_PATH:-}" || return 1
export IDF_PATH="$(dirname "${BASH_SOURCE[0]}")"
EXPORT
    . "$root/tools/activate_esp_idf.sh"
    test "$IDF_PATH" = "$HOME/esp/esp-idf-v6.1.1"
    test "$IDF_TOOLS_PATH" = "$HOME/.espressif-v6.1.1"
    mkdir -p "$HOME/esp/esp-idf"
    cp "$HOME/esp/esp-idf-v6.1.1/export.sh" "$HOME/esp/esp-idf/export.sh"
    XIAOTAI_PRODUCT_VERSION=1.2.0 source "$root/tools/activate_esp_idf.sh"
    test "$IDF_PATH" = "$HOME/esp/esp-idf"
    test "$IDF_TOOLS_PATH" = "$HOME/.espressif"

)
