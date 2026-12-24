#!/usr/bin/env bash
set -euo pipefail

tools_dir="$(cd "$(dirname "$0")" && pwd)"
source "$tools_dir/repository.sh"
repo_dir=$(xiaotai_find_repository_root "$tools_dir")
output="$(mktemp)"
trap 'rm -f "$output"' EXIT

cc -std=c11 -Wall -Wextra -Werror \
    -I "$tools_dir/fakes" \
    -I "$repo_dir/platforms/beken/runtime/include" \
    "$repo_dir/platforms/beken/runtime/src/xiaotai_audio_agc.c" \
    "$tools_dir/test_audio_agc.c" \
    -o "$output"
"$output"
