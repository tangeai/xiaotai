#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 1 || ! $1 =~ ^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$ ]]; then
    echo "Usage: bash scripts/build-release.sh VERSION" >&2
    exit 2
fi
release=$1
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd "$repo"
export SDK_ROOT="${SDK_ROOT:-$repo/../luckfox-pico}"
export TIRTC="${TIRTC:-$repo/../tirtc-rv1103}"
export JOBS="${JOBS:-4}"

if [[ -e "dist/$release.tar" || -e "dist/$release.tar.gz" || -e "dist/$release" ]]; then
    echo "Release $release already exists. Choose a new version." >&2
    exit 2
fi

setup=(--sdk-dir "$SDK_ROOT" --tirtc-dir "$TIRTC")
if [[ -n ${LVGL_SOURCE:-} ]]; then
    setup+=(--lvgl-source "$LVGL_SOURCE")
fi
python3 tools/setup_sdk.py "${setup[@]}"
bash scripts/build-media-deps.sh
bash scripts/build-video-jpeg.sh arm
make -j"$JOBS" UI=1 KWS=0 BUILD="build-$release" APP_VERSION="$release"
python3 scripts/package.py --build-dir "build-$release" --release "$release"
