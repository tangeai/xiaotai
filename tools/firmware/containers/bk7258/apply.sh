#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
# Extract only the ordered patch names. Never execute the legacy build.
mapfile -t patches < <(sed -n '/^sdk_patches=(/ ,/^)/s|^ *"$support_dir/tools/patches/\(bk-avdk-[-a-z0-9]*\.patch\)"$|\1|p' build.sh)
[[ "${#patches[@]}" == 27 ]]
diff -u <(printf '%s\n' "${patches[@]}" | sort) <(cd patches && ls -1 *.patch | sort)
for patch in "${patches[@]}"; do
    git -C "$SDK_DIR" apply --ignore-whitespace "$PWD/patches/$patch"
done
