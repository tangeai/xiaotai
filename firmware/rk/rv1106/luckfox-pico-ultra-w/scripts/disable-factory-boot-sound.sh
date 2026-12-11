#!/bin/sh
# Disable only the factory speaker command in the reference RV1106 boot script.
set -eu

case "$#:${1:-}" in
    0:) restore=0 ;;
    1:--restore) restore=1 ;;
    *) echo "Usage: $0 [--restore]" >&2; exit 2 ;;
esac

dir=/oem/usr/bin
script=$dir/RkLunch.sh
command='rk_mpi_ao_test -i /oem/usr/share/speaker_test.wav --sound_card_name=hw:0,0 --device_ch=2 --device_rate=8000 --input_rate=8000 --input_ch=2 --set_volume 50'
marker=': # xiaotai-disabled: '
[ "$(id -u)" = 0 ] || { echo 'Run on the board as root' >&2; exit 1; }
[ -f "$script" ] && [ ! -L "$script" ] || { echo "Unsupported boot script: $script" >&2; exit 1; }
exec 9<"$dir"
flock -n 9 || { echo 'Another boot configuration change is in progress' >&2; exit 1; }

tmp=$(mktemp "$dir/.xiaotai-boot.XXXXXX")
trap 'rm -f "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
cp -p "$script" "$tmp"
# Match the complete guarded block. A different vendor script needs review.
awk -v cmd="$command" -v marker="$marker" -v restore="$restore" '
{
    body=$0
    sub(/^[ \t]*/, "", body)
    indent=substr($0, 1, length($0)-length(body))
    if (previous=="if [ -f \"/oem/usr/share/speaker_test.wav\" ]; then" &&
        (body==cmd || body==marker cmd)) {
        matches++
        print indent (restore ? "" : marker) cmd
        closing=1
    } else {
        if (closing && body!="fi") invalid=1
        closing=0
        print
    }
    previous=body
}
END { if (matches!=1 || invalid || closing) exit 1 }
' "$script" >"$tmp" || { echo 'Factory speaker block did not match the reference SDK' >&2; exit 1; }
sh -n "$tmp"
if ! cmp -s "$tmp" "$script"; then
    mv -f "$tmp" "$script"
    sync
fi
if [ "$restore" = 1 ]; then echo 'Factory boot sound enabled'; else echo 'Factory boot sound disabled'; fi
