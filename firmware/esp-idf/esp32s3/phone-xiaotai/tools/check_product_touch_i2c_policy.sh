#!/usr/bin/env bash
# custom-esp32s3-phone:无触摸板卡。产品层必须消费本板显示适配,
# 且不得残留旧版 I2C 驱动族(与 driver_ng 同镜像链接会在 app_main 前中止)。
set -euo pipefail

project_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$project_dir/tools/repository.sh"
repo_dir="$(xiaotai_find_repository_root "$project_dir")"
source_path="${1:-$repo_dir/platforms/esp-idf/components/starter_product/src/starter_product.c}"
board_source="$repo_dir/boards/custom/esp32s3-phone/board_display.c"

if [[ ! -f "$source_path" ]]; then
    echo "FAIL: product UI source not found: $source_path" >&2
    exit 2
fi

if ! rg -Fq 'szpi_board_display_init(&handles)' "$source_path"; then
    echo "FAIL: product UI must consume the selected board display" >&2
    exit 1
fi

if grep -Eq '\(uint32_t\)[[:space:]]*TOUCH_I2C_PORT|driver/i2c\.h' "$source_path" "$board_source"; then
    echo "FAIL: product must not retain legacy I2C ownership" >&2
    exit 1
fi

echo "PASS: board display consumed; no legacy I2C family in product/board sources"
