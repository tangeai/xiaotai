#!/usr/bin/env bash

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    echo "This script must be sourced: . tools/activate_esp_idf.sh" >&2
    exit 2
fi

unset IDF_PYTHON_ENV_PATH
case "${XIAOTAI_PRODUCT_VERSION:-2.0.0}" in
    1.*)
        export IDF_TOOLS_PATH="$HOME/.espressif"
        . "$HOME/esp/esp-idf/export.sh" || return $?
        ;;
    *)
        export IDF_TOOLS_PATH="$HOME/.espressif-v6.1.1"
        . "$HOME/esp/esp-idf-v6.1.1/export.sh" || return $?
        ;;
esac
hash -r
