#!/bin/bash
# Reproducible, isolated libjpeg-turbo dependency for the MJPEG receive worker.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=3.2.1
SHA256=c27ad72a68da151177929aa969ae773a2da5ac2af9ce946079314fdac8cece7f
URL=https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/$VERSION/libjpeg-turbo-$VERSION.tar.gz
MODE=${1:-arm}
if [ "$#" -gt 1 ] || [ "$MODE" != arm ]; then
    echo 'usage: build-video-jpeg.sh [arm]' >&2
    exit 2
fi
MEDIA_DEPS=${DEPS_ROOT:-$ROOT/.deps/media}
WORK=$MEDIA_DEPS/video-jpeg
ARCHIVE=${VIDEO_JPEG_ARCHIVE:-$WORK/libjpeg-turbo-$VERSION.tar.gz}
SOURCE=$WORK/source/libjpeg-turbo-$VERSION
BUILD=$WORK/build-$MODE-$VERSION
mkdir -p "$WORK" "$(dirname "$ARCHIVE")" "$WORK/source" "$MEDIA_DEPS/build"
# The media builders share a source cache, install prefix and notices.
exec 9>"$MEDIA_DEPS/build/media-deps.lock"
flock 9
if [ ! -f "$ARCHIVE" ]; then
    curl --fail --location --retry 3 --connect-timeout 20 --max-time 300 "$URL" -o "$ARCHIVE.part"
    printf '%s  %s\n' "$SHA256" "$ARCHIVE.part" | sha256sum -c -
    mv "$ARCHIVE.part" "$ARCHIVE"
fi
printf '%s  %s\n' "$SHA256" "$ARCHIVE" | sha256sum -c -
# Always unpack the verified source. Incremental object rebuilds remain in BUILD.
tar -xzf "$ARCHIVE" -C "$WORK/source"
ARGS=(-DCMAKE_BUILD_TYPE=Release -DENABLE_SHARED=ON -DENABLE_STATIC=OFF
      -DWITH_TURBOJPEG=OFF -DWITH_TOOLS=OFF -DWITH_TESTS=OFF -DCMAKE_SKIP_INSTALL_RPATH=ON)
PREFIX=${DEPS:-$MEDIA_DEPS/install}
sdk=${SDK_ROOT:-$ROOT/../luckfox-pico}
CROSS=${CROSS_COMPILE:-$sdk/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-}
CC=${CROSS}gcc
SYSROOT=$sdk/sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot
CFLAGS="-O2 -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard"
CFLAGS="$CFLAGS -ffile-prefix-map=$sdk=sdk -ffile-prefix-map=$MEDIA_DEPS=media"
ARGS+=(-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=armv7-a
       "-DCMAKE_C_COMPILER=$CC" "-DCMAKE_SYSROOT=$SYSROOT" "-DCMAKE_C_FLAGS=$CFLAGS"
       -DWITH_SIMD=ON -DREQUIRE_SIMD=ON)
cmake -S "$SOURCE" -B "$BUILD" "${ARGS[@]}" "-DCMAKE_INSTALL_PREFIX=$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$BUILD" --parallel "${JOBS:-4}"
cmake --install "$BUILD"
LICENSES=$MEDIA_DEPS/licenses
mkdir -p "$LICENSES"
cp "$SOURCE/LICENSE.md" "$LICENSES/libjpeg-turbo-$VERSION-LICENSE.md"
cp "$SOURCE/README.ijg" "$LICENSES/libjpeg-turbo-$VERSION-README.ijg"
printf '%s\n' 'This software is based in part on the work of the Independent JPEG Group.' \
    > "$LICENSES/libjpeg-turbo-$VERSION-NOTICE.txt"
python3 - "$LICENSES/libjpeg-turbo-$VERSION-source-$MODE.json" "$URL" "$SHA256" "$CC" "$MODE" <<'PY'
import json, pathlib, subprocess, sys
out,url,sha,cc,mode=sys.argv[1:]
document={"component":"libjpeg-turbo","version":"3.2.1","source_url":url,
          "source_sha256":sha,"mode":mode,
          "compiler":subprocess.check_output([cc,"--version"],text=True).splitlines()[0],
          "api":"libjpeg","shared":True,"turbojpeg_api":False,
          "simd":"ARM NEON required",
          "source_verification":"GitHub official release asset SHA256"}
pathlib.Path(out).write_text(json.dumps(document,indent=2)+"\n")
PY
printf 'libjpeg-turbo %s (%s) installed: %s\n' "$VERSION" "$MODE" "$PREFIX"
