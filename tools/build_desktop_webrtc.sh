#!/usr/bin/env bash
# Private, static macOS dependency prefix. No system install or Python runtime.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$root/.local/desktop-webrtc"
cd "$root/.local/desktop-webrtc"
prefix="$PWD/native"
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig"
fetch() {
    if ! echo "$2  $1" | shasum -a 256 -c - >/dev/null 2>&1; then
        curl -fsSL --retry 3 "$3" -o "$1"
        echo "$2  $1" | shasum -a 256 -c -
    fi
    tar -xzf "$1"
}
fetch ab.tar.gz 81311c17599b3712069ded20cca09a62ab0bf2a89dfa16993786c8782b7ed145 \
    https://codeload.github.com/abseil/abseil-cpp/tar.gz/refs/tags/20230125.1
fetch apm.tar.gz 95552fc17faa0202133707bbb3727e8c2cf64d4266fe31bfdb2298d769c1db75 \
    https://deb.debian.org/debian/pool/main/w/webrtc-audio-processing/webrtc-audio-processing_1.3.orig.tar.gz
# This target is native Apple silicon. Do not pass Intel AES flags to arm64.
sed -i '' 's/foreach(_arch IN ITEMS "x86_64" "arm64")/foreach(_arch IN ITEMS "arm64")/' \
    abseil-cpp-20230125.1/absl/copts/AbseilConfigureCopts.cmake
cmake -G Ninja -S abseil-cpp-20230125.1 -B ab-build -DCMAKE_INSTALL_PREFIX="$prefix" \
    -DCMAKE_CXX_STANDARD=17 -DABSL_PROPAGATE_CXX_STD=ON -DCMAKE_BUILD_TYPE=Release
cmake --build ab-build --target install -j 6
meson setup ap-build webrtc-audio-processing-1.3 --prefix="$prefix" --buildtype=release \
    --default-library=static -Dcpp_std=c++17 --wrap-mode=nofallback
ninja -C ap-build -j6 install
licenses="$prefix/share/licenses"
mkdir -p "$licenses"
src=webrtc-audio-processing-1.3
cp abseil-cpp-20230125.1/LICENSE "$licenses/Abseil.txt"
cp "$src/COPYING" "$licenses/WebRTC-APM.txt"
cp "$src/webrtc/LICENSE" "$licenses/WebRTC.txt"
cp "$src/webrtc/PATENTS" "$licenses/WebRTC-PATENTS.txt"
base64 -D -i "$src/webrtc/third_party/pffft/LICENSE" > "$licenses/pffft.txt"
base64 -D -i "$src/webrtc/third_party/rnnoise/COPYING" > "$licenses/rnnoise.txt"
