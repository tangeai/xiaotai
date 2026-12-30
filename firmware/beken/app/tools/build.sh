#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Shared BK7258 v2 build entry implementing tools/firmware/board_registry.py
# protocol:
#   tools/build.sh --board PATH --product PATH --variant NAME \
#                  --out DIR --generated-dir DIR [--dry-run]
set -euo pipefail

usage() {
    cat <<'EOF'
Usage:
  tools/build.sh --board PATH --product PATH --variant NAME --out DIR --generated-dir DIR [--dry-run]

Environment overrides:
  LVGL_SOURCE            Optional local LVGL 9.5.0 source directory or archive
  SDK_DIR                Pinned bk_avdk_smp checkout (release/v3.1.1.10 @ 398cab28b938e69ba2071a597daf00845dd080b6)
  XIAOTAI_TOOLCHAIN_DIR  Directory containing arm-none-eabi-gcc (gcc-arm-none-eabi-10.3-2021.10)
  XIAOTAI_PYTHON_BIN     Directory containing Python 3 with BK-AVDK build packages
  XIAOTAI_DISCOVERY_URL  Optional discovery URL override compiled into AP firmware
EOF
}

project_dir=$(cd "$(dirname "$0")/.." && pwd)
repo_dir=$(cd "$project_dir/../../.." && pwd)

board_path=""
product_path=""
variant=""
out_dir=""
generated_dir=""
dry_run=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --board)
            [ "$#" -ge 2 ] || { echo "error: --board requires a path" >&2; exit 2; }
            board_path="$2"; shift 2 ;;
        --product)
            [ "$#" -ge 2 ] || { echo "error: --product requires a path" >&2; exit 2; }
            product_path="$2"; shift 2 ;;
        --variant)
            [ "$#" -ge 2 ] || { echo "error: --variant requires a value" >&2; exit 2; }
            variant="$2"; shift 2 ;;
        --out)
            [ "$#" -ge 2 ] || { echo "error: --out requires a directory" >&2; exit 2; }
            out_dir="$2"; shift 2 ;;
        --generated-dir)
            [ "$#" -ge 2 ] || { echo "error: --generated-dir requires a directory" >&2; exit 2; }
            generated_dir="$2"; shift 2 ;;
        --dry-run)
            dry_run=1; shift ;;
        -h|--help)
            usage; exit 0 ;;
        *)
            echo "error: unknown argument: $1" >&2
            usage >&2
            exit 2 ;;
    esac
done

for req_name in board_path product_path variant out_dir generated_dir; do
    if [ -z "${!req_name}" ]; then
        echo "error: missing required argument (${req_name})" >&2
        usage >&2
        exit 2
    fi
done

if [ ! -f "$board_path" ]; then
    echo "error: board manifest not found: $board_path" >&2
    exit 2
fi
if [ ! -f "$product_path" ]; then
    echo "error: product manifest not found: $product_path" >&2
    exit 2
fi

abs_path() {
    python3 -c 'import os, sys; print(os.path.abspath(sys.argv[1]))' "$1"
}

canon_path() {
    python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$1"
}

board_path=$(abs_path "$board_path")
product_path=$(abs_path "$product_path")
out_dir=$(abs_path "$out_dir")
generated_dir=$(abs_path "$generated_dir")
if [ "$(canon_path "$out_dir")" = "$(canon_path "$generated_dir")" ]; then
    echo "error: --out and --generated-dir must be distinct directories: $out_dir" >&2
    exit 2
fi
discovery_url="${XIAOTAI_DISCOVERY_URL:-}"

expected_sdk_commit="398cab28b938e69ba2071a597daf00845dd080b6"
sdk_dir="${SDK_DIR:-$repo_dir/.tools/bk_avdk_smp-release-v3.1.1.10}"
toolchain_bin="${XIAOTAI_TOOLCHAIN_DIR:-$repo_dir/.tools/gcc-arm-none-eabi-10.3-2021.10/bin}"
python_bin="${XIAOTAI_PYTHON_BIN:-$repo_dir/.tools/bk-python/bin}"

# Validate --variant against board.json and render board-specific AP/CP Kconfig
# overrides without mutating tracked base configs.
cfg_name="xiaotai_$$.generated.config"
tmp_ap_cfg="$project_dir/ap/config/bk7258_ap/$cfg_name"
tmp_cp_cfg="$project_dir/cp/config/bk7258/$cfg_name"
cleanup() {
    rm -f "$tmp_ap_cfg" "$tmp_cp_cfg"
}
trap cleanup EXIT

build_sig=$(python3 "$project_dir/tools/render_kconfig.py" \
    --board "$board_path" \
    --product "$product_path" \
    --validate-variant "$variant" \
    --discovery-url "$discovery_url" \
    --base-ap "$project_dir/ap/config/bk7258_ap/config" \
    --base-cp "$project_dir/cp/config/bk7258/config" \
    --out-ap "$tmp_ap_cfg" \
    --out-cp "$tmp_cp_cfg" \
    --print-sig)

if ! grep -Fxq "CONFIG_BSSID_CONNECT=y" "$tmp_cp_cfg"; then
    echo "error: rendered CP Kconfig is missing CONFIG_BSSID_CONNECT=y" >&2
    exit 1
fi

# Always regenerate --generated-dir when missing or when board/product/variant
# changed so switching boards on a reused directory never leaves stale headers.
gen_sig_file="$generated_dir/.xiaotai_build_sig"
prev_gen_sig=""
[ -f "$gen_sig_file" ] && prev_gen_sig=$(cat "$gen_sig_file")
if [ "$prev_gen_sig" != "$build_sig" ] ||
   [ ! -f "$generated_dir/xiaotai_3_0.cmake" ] ||
   [ ! -f "$generated_dir/xiaotai_product_config.h" ] ||
   ! grep -q '^#define XIAOTAI_PRODUCT_DISCOVERY_URL ' "$generated_dir/xiaotai_product_config.h" ||
   [ ! -f "$generated_dir/xiaotai_board_gen.c" ] ||
   [ ! -f "$generated_dir/xiaotai_sdk_managed.h" ]; then
    rm -f \
        "$generated_dir/xiaotai_3_0.cmake" \
        "$generated_dir/xiaotai_product_config.h" \
        "$generated_dir/xiaotai_board_gen.c" \
        "$generated_dir/xiaotai_sdk_managed.h" \
        "$gen_sig_file"
    python3 "$repo_dir/tools/generate_3_0_config.py" \
        --board "$board_path" \
        --product "$product_path" \
        --out "$generated_dir"
    printf '%s\n' "$build_sig" > "$gen_sig_file"
fi

if [ "$dry_run" -eq 1 ]; then
    stale_out="no"
    if [ -d "$out_dir" ]; then
        out_sig_file="$out_dir/.xiaotai_build_sig"
        prev_out_sig=""
        [ -f "$out_sig_file" ] && prev_out_sig=$(cat "$out_sig_file")
        if [ "$prev_out_sig" != "$build_sig" ] && [ -n "$(ls -A "$out_dir" 2>/dev/null)" ]; then
            stale_out="yes"
        fi
    fi
    echo "DRY_RUN board=$board_path product=$product_path variant=$variant"
    echo "DRY_RUN generated_dir=$generated_dir out_dir=$out_dir stale_out=$stale_out"
    echo "DRY_RUN cp_bssid_connect=y"
    exit 0
fi

# Verify pinned SDK commit and toolchain presence before invoking Armino make.
actual_sdk_commit=$(git -C "$sdk_dir" rev-parse HEAD 2>/dev/null || true)
if [ "$actual_sdk_commit" != "$expected_sdk_commit" ]; then
    echo "error: unverified BK-AVDK SDK at $sdk_dir (got '$actual_sdk_commit', expected '$expected_sdk_commit')" >&2
    exit 1
fi
if [ ! -x "$toolchain_bin/arm-none-eabi-gcc" ]; then
    echo "error: arm-none-eabi-gcc not found in $toolchain_bin" >&2
    exit 1
fi

# Wi-Fi init owns both lwIP interfaces. STA stop must not unregister one
# that STA start will never add back. Accept an already patched checkout.
sta_patch="$project_dir/tools/patches/bk-avdk-sta-netif.patch"
if ! git -C "$sdk_dir" apply --reverse --check "$sta_patch" 2>/dev/null; then
    git -C "$sdk_dir" apply "$sta_patch"
fi

# DMA can pause with complete frames after coalesced notifications.
# The FIFO fix builds on the drain patch already in existing SDK trees.
dma_patch="$project_dir/tools/patches/bk-avdk-mic-dma-drain.patch"
fifo_patch="$project_dir/tools/patches/bk-avdk-mic-fifo-rearm.patch"
if ! git -C "$sdk_dir" apply --reverse --check --ignore-whitespace "$fifo_patch" 2>/dev/null; then
    if ! git -C "$sdk_dir" apply --reverse --check --ignore-whitespace "$dma_patch" 2>/dev/null; then
        git -C "$sdk_dir" apply --ignore-whitespace "$dma_patch"
    fi
    git -C "$sdk_dir" apply --ignore-whitespace "$fifo_patch"
fi

if [ -d "$python_bin" ]; then
    export PATH="$python_bin:$toolchain_bin:$PATH"
else
    export PATH="$toolchain_bin:$PATH"
fi

export XIAOTAI_TOOLCHAIN_DIR="$toolchain_bin"
export XIAOTAI_GENERATED_DIR="$generated_dir"
export CONFIG_SUBTITUTE_FILE="$cfg_name"
if [ -n "$discovery_url" ]; then
    export XIAOTAI_DISCOVERY_URL="$discovery_url"
fi

# Invalidate stale build tree and firmware outputs if --out was previously used
# for a different board, product, variant, or configuration.
mkdir -p "$out_dir"
clean_state=$(python3 "$project_dir/tools/render_kconfig.py" \
    --board "$board_path" \
    --product "$product_path" \
    --validate-variant "$variant" \
    --discovery-url "$discovery_url" \
    --out-ap "$tmp_ap_cfg" \
    --out-cp "$tmp_cp_cfg" \
    --clean-stale-out "$out_dir")
if [ "$clean_state" = "cleaned" ]; then
    echo "info: board/config changed; cleaned stale build state in $out_dir"
fi

work_build_dir="$out_dir/.build"
mkdir -p "$work_build_dir"

# Only the full UI needs LVGL. Keep the verified source cache outside the
# SDK build tree so a clean rebuild can also run offline.
if grep -Fxq 'set(XIAOTAI_UI_STACK "lvgl")' "$generated_dir/xiaotai_3_0.cmake"; then
    export XT_LVGL_DIR="$out_dir/.deps/lvgl-9.5.0"
    python3 -B -c '
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from linux_inputs import prepare_lvgl
prepare_lvgl(Path(sys.argv[2]), Path(sys.argv[3]).expanduser().resolve() if sys.argv[3] else None)
' "$repo_dir/tools" "$XT_LVGL_DIR" "${LVGL_SOURCE:-}"
fi

make -C "$sdk_dir" bk7258 \
    PROJECT=app \
    PROJECT_DIR="$project_dir" \
    BUILD_DIR="$work_build_dir" \
    CONFIG_SUBTITUTE_FILE="$cfg_name"

pkg_dir="$work_build_dir/bk7258/app/package"
ap_dir="$work_build_dir/bk7258/app/bk7258_ap"
cp_dir="$work_build_dir/bk7258/app/bk7258"

# Armino places outputs under BUILD_DIR/bk7258/<project> or BUILD_DIR/package depending on layout.
if [ ! -d "$ap_dir" ] && [ -d "$work_build_dir/bk7258_ap" ]; then
    ap_dir="$work_build_dir/bk7258_ap"
    cp_dir="$work_build_dir/bk7258"
    pkg_dir="$work_build_dir/package"
fi

for artifact in \
    "$pkg_dir/all-app.bin" \
    "$ap_dir/app.elf" \
    "$cp_dir/app.elf"; do
    if [ ! -f "$artifact" ]; then
        echo "error: expected build artifact missing: $artifact" >&2
        exit 1
    fi
done

cp -f "$pkg_dir/all-app.bin" "$out_dir/all-app.bin"
if [ -f "$pkg_dir/app_pack.rbl" ]; then
    cp -f "$pkg_dir/app_pack.rbl" "$out_dir/app_pack.rbl"
fi
cp -f "$ap_dir/app.elf" "$out_dir/ap.elf"
cp -f "$cp_dir/app.elf" "$out_dir/cp.elf"
[ -f "$ap_dir/app.bin" ] && cp -f "$ap_dir/app.bin" "$out_dir/ap.bin"
[ -f "$cp_dir/app.bin" ] && cp -f "$cp_dir/app.bin" "$out_dir/cp.bin"
[ -f "$ap_dir/app.map" ] && cp -f "$ap_dir/app.map" "$out_dir/ap.map"
[ -f "$cp_dir/app.map" ] && cp -f "$cp_dir/app.map" "$out_dir/cp.map"
[ -f "$ap_dir/sdkconfig" ] && cp -f "$ap_dir/sdkconfig" "$out_dir/ap.sdkconfig"
[ -f "$cp_dir/sdkconfig" ] && cp -f "$cp_dir/sdkconfig" "$out_dir/cp.sdkconfig"

undef_count=$("$toolchain_bin/arm-none-eabi-nm" -u "$out_dir/ap.elf" | wc -l | tr -d ' ')
if [ "$undef_count" != "0" ]; then
    echo "error: AP ELF contains $undef_count undefined symbols" >&2
    "$toolchain_bin/arm-none-eabi-nm" -u "$out_dir/ap.elf" >&2
    exit 1
fi

printf '%s\n' "$build_sig" > "$out_dir/.xiaotai_build_sig"

echo "BUILD_OK out=$out_dir"
ls -la "$out_dir/all-app.bin" "$out_dir/ap.elf" "$out_dir/cp.elf"
