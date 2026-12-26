#!/bin/sh
# Build only the private, static KWS runtime. Does not modify the board or SDK.
set -eu
repo=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
mode=${1:-arm}
if [ "$#" -gt 1 ] || [ "$mode" != arm ]; then
    echo 'usage: build-kws-runtime.sh [arm]' >&2
    exit 2
fi
work=${KWS_WORK_ROOT:-$repo/build/kws-build}
dest=${KWS_RUNTIME:-$repo/build/kws-runtime}
jobs=${JOBS:-4}
mkdir -p "$work" "$dest/include" "$dest/lib" "$dest/licenses"
fetch() {
    name=$1 url=$2 revision=$3
    shift 3
    path="$work/$name"
    if [ ! -d "$path/.git" ]; then
        mkdir -p "$path"
        git -C "$path" init -q
    fi
    # An interrupted initial fetch leaves .git present with no checked-out
    # revision. Retry that fetch while still refusing a different existing HEAD.
    if ! git -C "$path" rev-parse --verify -q HEAD >/dev/null; then
        git -C "$path" remote get-url origin >/dev/null 2>&1 ||
            git -C "$path" remote add origin "$url"
        if [ "$#" -gt 0 ]; then
            git -C "$path" sparse-checkout init --no-cone
            git -C "$path" sparse-checkout set --no-cone "$@"
        fi
        git -C "$path" fetch --depth=1 --filter=blob:none origin "$revision"
        git -C "$path" checkout --detach FETCH_HEAD
    fi
    [ "$(git -C "$path" rev-parse HEAD)" = "$revision" ] || {
        echo "Unexpected dependency revision: $path" >&2; exit 1;
    }
    git -C "$path" diff --exit-code --quiet
    git -C "$path" diff --cached --exit-code --quiet
}
fetch tflm-git https://github.com/tensorflow/tflite-micro.git 964e43d7ee3e82fe6abb6075b7f50506eafce79b \
    /LICENSE /tensorflow/lite/ /signal/ /third_party/ \
    '!/tensorflow/lite/micro/examples/' '!/tensorflow/lite/micro/models/' \
    '!/tensorflow/lite/micro/integration_tests/' '!/tensorflow/lite/micro/testdata/'
fetch flatbuffers-git https://github.com/google/flatbuffers.git 187240970746d00bbd26b0f5873ed54d2477f9f3 /include/ /LICENSE
fetch kissfft-git https://github.com/mborgerding/kissfft.git 7bce4153c6bc8aba2db0e889e576f9d00505cbe1
fetch printf-git https://github.com/eyalroz/printf.git f8ed5a9bd9fa8384430973465e94aa14c925872d /src/ /LICENSE
downloads="$work/tflm-git/tensorflow/lite/micro/tools/make/downloads"
mkdir -p "$downloads"
for pair in flatbuffers:flatbuffers-git kissfft:kissfft-git eyalroz_printf:printf-git; do
    name=${pair%%:*}; folder=${pair#*:}
    if [ -e "$downloads/$name" ]; then
        [ "$(readlink -f "$downloads/$name")" = "$(readlink -f "$work/$folder")" ] || {
            echo "Unexpected dependency path: $downloads/$name" >&2; exit 1;
        }
    else
        ln -s "$work/$folder" "$downloads/$name"
    fi
done
cd "$work/tflm-git"
sdk=${SDK_ROOT:?set SDK_ROOT to the platform SDK}
cross=${CROSS:-$sdk/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-}
sysroot=${SYSROOT:-$sdk/sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot}
common="--sysroot=$sysroot -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -DTFLM_REMOVE_VIRTUAL_DELETE -DTF_LITE_DISABLE_X86_NEON -DFLATBUFFERS_LOCALE_INDEPENDENT=0 -DFLATBUFFERS_PREFER_PRINTF=1 -DKERNELS_OPTIMIZED_FOR_SPEED -DNDEBUG"
# TFLM appends these flags after CXXFLAGS. Setting -O3 only in common
# would be overridden by its default -Os/-O2. A separate generation tree
# prevents make from reusing older O2 objects (flags are not dependencies).
core_opt=-O3; kernel_opt=-O3; third_party_kernel_opt=-O3
compiler="${cross}g++"
make -f tensorflow/lite/micro/tools/make/Makefile -j"$jobs" SKIP_DOWNLOADS=1 \
    BUILD_TYPE=release_with_logs BASE_GENDIR=gen_o3 TARGET_ARCH=armv7 TARGET_TOOLCHAIN_PREFIX="$cross" \
    CORE_OPTIMIZATION_LEVEL="$core_opt" KERNEL_OPTIMIZATION_LEVEL="$kernel_opt" \
    THIRD_PARTY_KERNEL_OPTIMIZATION_LEVEL="$third_party_kernel_opt" \
    CXXFLAGS="-std=c++17 -fno-rtti -fno-exceptions -fno-threadsafe-statics $common" \
    CCFLAGS="-std=c17 $common" microlite
library=gen_o3/linux_armv7_release_with_logs_gcc/lib/libtensorflow-microlite.a
cp "$library" "$dest/lib/libtensorflow-microlite.a"
# Copy public and transitive headers only; no generated objects or example models.
find tensorflow signal -type f \( -name '*.h' -o -name '*.inc' \) -exec cp --parents '{}' "$dest/include" \;
cp -R "$work/flatbuffers-git/include/flatbuffers" "$dest/include/"
cp LICENSE "$dest/licenses/tflite-micro-APACHE-2.0.txt"
cp "$work/flatbuffers-git/LICENSE" "$dest/licenses/flatbuffers-APACHE-2.0.txt"
cp "$work/kissfft-git/COPYING" "$dest/licenses/kissfft-COPYING.txt"
cp "$work/kissfft-git/LICENSES/BSD-3-Clause" "$dest/licenses/kissfft-BSD-3-Clause.txt"
cp "$work/printf-git/LICENSE" "$dest/licenses/printf-MIT.txt"
cp "$repo/core/media/sense/third_party/voicute-kws/kws-runtime-sources.txt" "$dest/licenses/"
{
    printf 'target=%s\n' "$mode"
    printf 'model_selection=verified-at-application-build\n'
    for name in tflm-git flatbuffers-git kissfft-git printf-git; do
        printf '%s=' "$name"; git -C "$work/$name" rev-parse HEAD
    done
    printf 'core_optimization=%s\nkernel_optimization=%s\nthird_party_kernel_optimization=%s\n' \
        "$core_opt" "$kernel_opt" "$third_party_kernel_opt"
    printf 'fast_math=disabled\ncxx_standard=c++17\n'
    printf 'compiler=%s\ncompiler_version=%s\n' "${compiler##*/}" "$("$compiler" -dumpfullversion -dumpversion)"
    printf 'cpu=cortex-a7\nfpu=neon-vfpv4\nfloat_abi=hard\n'
    printf 'library_sha256=%s\n' "$(sha256sum "$dest/lib/libtensorflow-microlite.a" | cut -d ' ' -f 1)"
} > "$dest/build-manifest.txt"
printf 'KWS runtime installed: %s (%s)\n' "$dest" "$mode"
