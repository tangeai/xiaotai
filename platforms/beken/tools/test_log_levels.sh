#!/usr/bin/env bash
set -euo pipefail

tools_dir=$(cd "$(dirname "$0")" && pwd)
common_repo_dir=$(cd "$tools_dir/../../.." && pwd)
development_binary="${TMPDIR:-/tmp}/xiaotai-log-level-development-test"
release_binary="${TMPDIR:-/tmp}/xiaotai-log-level-release-test"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$tools_dir/test_stubs" \
    -I"$common_repo_dir/platforms/beken/runtime/include" \
    "$tools_dir/test_log_levels.c" \
    "$common_repo_dir/platforms/beken/runtime/src/xiaotai_log.c" \
    -o "$development_binary"
"$development_binary"

cc -std=c11 -Wall -Wextra -Werror -DCONFIG_LOG_LEVEL=3 \
    -I"$tools_dir/test_stubs" \
    -I"$common_repo_dir/platforms/beken/runtime/include" \
    "$tools_dir/test_log_levels.c" \
    "$common_repo_dir/platforms/beken/runtime/src/xiaotai_log.c" \
    -o "$release_binary"
"$release_binary"
