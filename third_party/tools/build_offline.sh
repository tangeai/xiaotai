#!/usr/bin/env bash
# Windows/Git Bash entry for a delivery containing xiaotai/, byle-sdk/ and toolchains/.
set -euo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
delivery="$(cd "$repo/.." && pwd)"
case "$delivery" in *[[:space:]]*) echo 'Use an ASCII path without spaces.' >&2; exit 2;; esac
export GIT_CEILING_DIRECTORIES="$(cygpath -m "$delivery")"
sdk="${BYLE_SDK_DIR:-$delivery/byle-sdk}"
pi32="${BYLE_PI32_DIR:-$delivery/toolchains/pi32}"
export BYLE_SDK_DIR="$(cygpath -m "$sdk")"
export BYLE_TOOL_DIR="$(cygpath -m "$pi32/bin")"
repo_win="$(cygpath -m "$repo")"
test -f "$BYLE_TOOL_DIR/clang.exe"
test -f "$BYLE_SDK_DIR/Makefile"
# cmd.exe does not interpret MSYS-escaped quotes as shell quotes. Create the
# junction through native Python argument handling; never replace another tree.
python - "$BYLE_SDK_DIR" "$repo_win" <<'PY'
from pathlib import Path
import os, subprocess, sys
link = Path(sys.argv[1]) / 'apps/bylesdk/xiaotai_app'
target = Path(sys.argv[2])
if not os.path.lexists(link):
    subprocess.run(['cmd.exe', '/d', '/c', 'mklink', '/J', str(link), str(target)], check=True)
if link.resolve() != target.resolve():
    raise SystemExit(f'SDK source link points elsewhere: {link}')
PY
# The patched Makefile resolves its wrappers through the verified SDK junction.
# Never let a normal build invoke the vendor download script.
export MAKEFLAGS="SHELL=cmd.exe RUN_POST_SCRIPT=echo"
# The KWS resource generator bundles Python and needs a native, writable TEMP.
mkdir -p "$repo/firmware/byle/br28/ace86s-xiaotai/build/tmp"
export TEMP="$(cygpath -m "$repo/firmware/byle/br28/ace86s-xiaotai/build/tmp")"
export TMP="$TEMP" TMPDIR="$TEMP"
export BYLE_LINK_ONLY=1
export XIAOTAI_OPUS_POOL_TUNE=1 XIAOTAI_KWS_RELEASE_TUNE=1
source "$repo/third_party/tools/byle_profile.sh"
# Never reuse precompiled SDK objects across two profiles or source trees.
profile_file="$sdk/.xiaotai-profile"
if [[ -e "$profile_file" && "$(cat "$profile_file")" != "$BYLE_PROFILE" ]]; then
    echo 'This SDK copy belongs to another profile. Use a fresh patched SDK.' >&2
    exit 2
fi
printf '%s\n' "$BYLE_PROFILE" > "$profile_file"
unset BR28_OFFLINE_PACK_ACK
cd "$repo/firmware/byle/br28/ace86s-xiaotai"
export XIAOTAI_OFFLINE_CONFIGURED=1
exec bash tools/build.sh "$@"
