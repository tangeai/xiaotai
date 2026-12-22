set -eu
ulimit -c 0
cd "$(dirname "$0")/../.."
export BYLE_PROFILE=release XIAOTAI_WX_E=1 XIAOTAI_WX_F=1 XIAOTAI_WX_H=1
source third_party/tools/byle_profile.sh
[[ "$XIAOTAI_AUDIO_BLACKBOX/$XIAOTAI_START209/$XIAOTAI_MEM_DIAG/$XIAOTAI_NET_DIAG" == 0/0/0/0 ]]
[[ -z "${XIAOTAI_WX_E-}${XIAOTAI_WX_F-}${XIAOTAI_WX_H-}" ]]
[[ "$XIAOTAI_SDK_DEFINES" == *-DXIAOTAI_K_PACE=1* ]] || { echo "FAIL release lacks K UART pacing"; exit 1; }
[[ "$XIAOTAI_K_PACE" == 1 ]]
src=platforms/byle
dir=$(mktemp -d)
trap 'rm -f "$dir/transport.inc" "$dir/kprobe" "$dir/generic/circular_buf.h"; rmdir "$dir/generic" "$dir"' EXIT
mkdir "$dir/generic"
sed -n '/^void byle_transport_init(void)/,/^}/p; /^void byle_transport_end(void)/,/^}/p; /^void byle_transport_begin(void)/,/^}/p' "$src/src/byle_transport.inc" > "$dir/transport.inc"
echo 'typedef struct {unsigned char *begin,*read_ptr;unsigned total_len;} cbuffer_t;' > "$dir/generic/circular_buf.h"
gcc -O2 -std=c11 -Wall -Wextra -Werror -Wno-unused-function -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie -I"$dir" -I"$src/src" -I"$src/compat_include" tools/tests/fixtures/wx_krc.c "$src/runtime/src/xiaotai_g711.c" -o "$dir/kprobe"
"$dir/kprobe"
