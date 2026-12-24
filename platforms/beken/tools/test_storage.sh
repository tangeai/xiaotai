#!/usr/bin/env bash
set -euo pipefail

tools_dir="$(cd "$(dirname "$0")" && pwd)"
common_repo_dir=$(cd "$tools_dir/../../.." && pwd)
out_file="${TMPDIR:-/tmp}/xiaotai-test-storage"
cc -std=c11 -Wall -Wextra -Werror \
  -I"$tools_dir/fakes" -I"$tools_dir/fakes/common" \
  -I"$common_repo_dir/platforms/beken/runtime/include" \
  "$tools_dir/test_storage.c" \
  -I"$common_repo_dir/platforms/common/include" \
  "$common_repo_dir/platforms/beken/runtime/src/xiaotai_storage.c" \
  -o "$out_file"
"$out_file"
