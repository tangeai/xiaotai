#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build locally by default. Use --push only after confirming private package access.
set -euo pipefail
cd "$(dirname "$0")/../../.."
changes=$(git status --porcelain --untracked-files=all)
if [[ -n "$changes" ]]; then
    echo "Refusing to build an image from a dirty working tree. Use a clean checkout." >&2
    exit 1
fi
platform=${1:?expected bk7258 or rv1106}
options=()
case "$platform" in
    bk7258)
        options+=(--secret "id=gnu_arm,src=${GNU_ARM_ARCHIVE:?set GNU_ARM_ARCHIVE}"
                  --secret "id=bk_tirtc,src=${BK_TIRTC_LIB:?set BK_TIRTC_LIB}")
        variable=XIAOTAI_BK7258_BUILDER_IMAGE ;;
    rv1106) variable=XIAOTAI_RV1106_BUILDER_IMAGE ;;
    *) echo "Unknown platform" >&2; exit 2 ;;
esac
case "${2:---load}" in
    --load) mode=--load ;;
    --push) mode=--push ;;
    *) echo "Expected --load or --push" >&2; exit 2 ;;
esac
name="ghcr.io/tangeai/xiaotai-$platform-builder"
tag="$name:$(git rev-parse HEAD)"
metadata=$(mktemp)
trap 'rm -f "$metadata"' EXIT
docker buildx build --platform linux/amd64 -f "tools/firmware/containers/$platform/Dockerfile" \
    --tag "$tag" --metadata-file "$metadata" ${options[@]+"${options[@]}"} "$mode" .
if [[ "$mode" == --push ]]; then
    digest=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1], encoding="utf-8"))["containerimage.digest"])' "$metadata")
    IMAGE="$name@$digest" IMAGE_VAR="$variable" python3 tools/firmware/release_ci.py image
    docker buildx imagetools inspect "$name@$digest"
    printf '%s=%s@%s\n' "$variable" "$name" "$digest"
fi
