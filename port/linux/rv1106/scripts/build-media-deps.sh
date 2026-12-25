#!/usr/bin/env bash
# Cross-compile Opus and Mosquitto against the prepared Luckfox Buildroot sysroot.
set -euo pipefail
APP_ROOT=${APP_ROOT:-$(cd "$(dirname "$0")/.." && pwd)}
SDK_ROOT=${SDK_ROOT:-$APP_ROOT/../luckfox-pico}
DEPS_ROOT=${DEPS_ROOT:-$APP_ROOT/.deps/media}
PREFIX=${DEPS:-$DEPS_ROOT/install}
SYSROOT=$SDK_ROOT/sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot
TOOLBIN=$SDK_ROOT/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin
CROSS=arm-rockchip830-linux-uclibcgnueabihf
export PATH="$TOOLBIN:$PATH"
export CC="$CROSS-gcc" CXX="$CROSS-g++" AR="$CROSS-ar" RANLIB="$CROSS-ranlib"
export CFLAGS="--sysroot=$SYSROOT -O2 -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -fPIC"
export CFLAGS="$CFLAGS -ffile-prefix-map=$SDK_ROOT=sdk -ffile-prefix-map=$DEPS_ROOT=media"
export CXXFLAGS="$CFLAGS"
export LDFLAGS="--sysroot=$SYSROOT"
export PKG_CONFIG_SYSROOT_DIR="$SYSROOT"
export PKG_CONFIG_LIBDIR="$SYSROOT/usr/lib/pkgconfig:$SYSROOT/usr/share/pkgconfig"
unset PKG_CONFIG_PATH
mkdir -p "$DEPS_ROOT"/{downloads,src,build,licenses,logs} "$PREFIX"
# The verified sources, configure outputs and installation prefix share this cache.
exec 9>"$DEPS_ROOT/build/media-deps.lock"
flock 9
test -f "$SYSROOT/usr/include/openssl/ssl.h"
test -x "$TOOLBIN/$CC"
fetch() {
    local file=$1 hash=$2 project=$3 upstream=$4
    local target=$DEPS_ROOT/downloads/$file
    if ! printf '%s  %s\n' "$hash" "$target" | sha256sum -c - >/dev/null 2>&1; then
        wget --tries=2 --timeout=30 \
            "https://mirrors.nju.edu.cn/buildroot/$project/$file" -O "$target.part" || \
        wget --tries=2 --timeout=30 "$upstream/$file" -O "$target.part"
        printf '%s  %s\n' "$hash" "$target.part" | sha256sum -c -
        mv "$target.part" "$target"
    fi
    printf '%s  %s\n' "$hash" "$target" | sha256sum -c -
}
# Versions and upstream archive hashes match this SDK's Buildroot package recipes.
fetch opus-1.3.1.tar.gz 65b58e1e25b2a114157014736a3d9dfeaad8d41be1c8179866f144a2fb44ff9d opus https://downloads.xiph.org/releases/opus
fetch mosquitto-2.0.18.tar.gz d665fe7d0032881b1371a47f34169ee4edab67903b2cd2b4c083822823f4448a mosquitto https://mosquitto.org/files/source
# Re-extract verified inputs, including after interruption in a previous run.
tar -xzf "$DEPS_ROOT/downloads/opus-1.3.1.tar.gz" -C "$DEPS_ROOT/src"
tar -xzf "$DEPS_ROOT/downloads/mosquitto-2.0.18.tar.gz" -C "$DEPS_ROOT/src"
# The generated makefiles do not invalidate old objects after a flag change.
flag_id=$(printf '%s\n' "$CC" "$CFLAGS" "$LDFLAGS" | sha256sum | cut -c1-16)
opus_build="$DEPS_ROOT/build/opus-$flag_id"
mkdir -p "$opus_build"
(
    cd "$opus_build"
    "$DEPS_ROOT/src/opus-1.3.1/configure" --host="$CROSS" --prefix="$PREFIX" \
        --enable-fixed-point --enable-shared --enable-static --disable-extra-programs --disable-doc
    make -j"${JOBS:-5}"
    make install
) 2>&1 | tee "$DEPS_ROOT/logs/opus-build.log"
cat > "$DEPS_ROOT/build/arm-toolchain.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_C_COMPILER $TOOLBIN/$CROSS-gcc)
set(CMAKE_CXX_COMPILER $TOOLBIN/$CROSS-g++)
set(CMAKE_SYSROOT $SYSROOT)
set(CMAKE_FIND_ROOT_PATH $SYSROOT $PREFIX)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF
cmake -S "$DEPS_ROOT/src/mosquitto-2.0.18" -B "$DEPS_ROOT/build/mosquitto" \
    -DCMAKE_TOOLCHAIN_FILE="$DEPS_ROOT/build/arm-toolchain.cmake" -DCMAKE_C_FLAGS="$CFLAGS" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
    -DWITH_BROKER=OFF -DWITH_CLIENTS=OFF -DWITH_APPS=OFF -DDOCUMENTATION=OFF \
    -DWITH_CJSON=OFF -DWITH_TLS=ON -DWITH_TLS_PSK=ON -DWITH_THREADING=ON \
    -DWITH_SRV=OFF -DWITH_STATIC_LIBRARIES=ON -DWITH_PLUGINS=OFF \
    -DWITH_WEBSOCKETS=OFF -DWITH_LIB_CPP=OFF 2>&1 | tee "$DEPS_ROOT/logs/mosquitto-configure.log"
cmake --build "$DEPS_ROOT/build/mosquitto" -j "${JOBS:-5}" 2>&1 | tee "$DEPS_ROOT/logs/mosquitto-build.log"
cmake --install "$DEPS_ROOT/build/mosquitto"
cp "$DEPS_ROOT/src/opus-1.3.1/COPYING" "$DEPS_ROOT/licenses/opus-COPYING"
for license in LICENSE.txt epl-v20 edl-v10; do
    cp "$DEPS_ROOT/src/mosquitto-2.0.18/$license" "$DEPS_ROOT/licenses/mosquitto-$license"
done
"$CROSS-readelf" -h "$PREFIX/lib/libopus.so.0" "$PREFIX/lib/libmosquitto.so.1" | \
    tee "$DEPS_ROOT/logs/elf-headers.txt"
find "$PREFIX/lib" -maxdepth 1 -type f \( -name '*.so*' -o -name '*.a' \) -exec sha256sum {} + \
    > "$DEPS_ROOT/logs/artifact-sha256.txt"
printf 'MEDIA_DEPS_READY=%s\n' "$PREFIX"
