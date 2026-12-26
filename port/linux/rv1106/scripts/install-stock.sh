#!/bin/sh
# SPDX-License-Identifier: MIT
# First installation only, on a freshly flashed Ultra W 250607. Never start
# network services, call a contact or overwrite a previous Xiaotai installation.
set -eu
umask 077
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

fail() { echo "$*" >&2; exit 1; }
absent() { [ ! -e "$1" ] && [ ! -L "$1" ]; }
[ "$(id -u)" = 0 ] || fail 'Root ADB required'
# Both model strings ship with the Ultra W. Also check SoC and eMMC.
tr -d '\000' < /proc/device-tree/model | grep -qxE 'Luckfox Pico Ultra( W)?' &&
tr '\000' '\n' < /proc/device-tree/compatible | grep -qxE 'rockchip,rv1106(g3)?' &&
grep -qx MMC /sys/block/mmcblk0/device/type || fail 'Unexpected board or boot medium'
grep -q ' /userdata ext4 ' /proc/mounts && grep -q ' /oem ext4 ' /proc/mounts ||
    fail 'Wait for the eMMC partitions to mount'
cd "$(dirname "$0")"
work=$(pwd -P)
case "$work" in /userdata/xt-usb.*) ;; *) fail 'Expected a private USB staging directory' ;; esac
[ "$(find "$work" -maxdepth 0 -type d -user 0 -perm 0700 -print)" = "$work" ] ||
    fail 'Unsafe staging directory'
sha256sum -c SHA256SUMS.txt >/dev/null || fail 'Transfer damaged'
init=/etc/init.d
hooks=/usr/share/udhcpc/default.script.d
ini=/oem/usr/share/rkipc-mis5001-500w.ini
lunch=/oem/usr/bin/RkLunch.sh
wifi=/etc/wpa_supplicant.conf
services="S50telnet S50sshd S91smb"
for path in /userdata/tirtc /userdata/luckfox-tirtc "$init/S95luckfox-tirtc" "$hooks/50-luckfox-network"; do
    absent "$path" || fail 'Xiaotai data already present. Use the upgrade procedure.'
done
sha256sum -c stock.sha256 >/dev/null || fail 'Expected unmodified 250607 Ultra W files'
ca=/etc/ssl/certs/ca-certificates.crt
# The operating system owns its trust store. Fail before staging or writes.
[ -f "$ca" ] && [ -s "$ca" ] &&
    [ "$(find "$ca" -maxdepth 0 -type f -user 0 ! -perm -020 ! -perm -002 -print)" = "$ca" ] ||
    fail "Provision a root-owned system CA bundle at $ca before installation"
for dir in "$init" "$hooks"; do
    [ "$(find "$dir" -maxdepth 0 -type d -user 1005 -group 1005 -perm 0755 -print)" = "$dir" ] ||
        fail 'Unsupported system directory'
done
for name in $services; do
    absent "$init/disabled-$name" && [ ! -L "$init/$name" ] || fail 'Unexpected service file'
done
for file in "$ini" "$lunch" "$wifi"; do
    [ -f "$file" ] && [ ! -L "$file" ] || fail 'Unexpected factory configuration'
done

stage=$(mktemp -d "$work/stage.XXXXXX")
trap 'rm -rf "$stage"' EXIT
tar xf app.tar -C "$stage"
set -- "$stage"/*
[ "$#" = 1 ] && [ -d "$1" ] && [ ! -L "$1" ] || fail 'Unexpected archive layout'
app=$1
# Copy, do not link, so the ordinary installer can verify all hashes and
# preserve the private runtime search path across service restarts.
while read -r digest file; do
    case "$file" in
        /lib/lib*.so*|/usr/lib/lib*.so*|/oem/usr/lib/lib*.so*)
            dest="$app/lib/$(basename "$file")"
            if grep -Fqx "$digest  lib/$(basename "$file")" "$app/SHA256SUMS"; then
                cp -L "$file" "$dest"
                chmod 644 "$dest"
            fi ;;
    esac
done < stock.sha256
cp config_aivqe.json "$app/config/"
(cd "$app" && sha256sum -c SHA256SUMS >/dev/null) || fail 'Application checksum mismatch'

# These directories are owned by the SDK build UID on 250607. Leave the
# generic installer strict, and undo the factory changes on installation error.
cp -p "$ini" "$stage/ini"
cp -p "$lunch" "$stage/lunch"
cp -p "$wifi" "$stage/wifi"
sed -e '/^\[network\.ntp\]/,/^\[/s/^enable = 1$/enable = 0/' \
    -e 's/^enable_rtsp = 1$/enable_rtsp = 0/' "$ini" > "$stage/new.ini"
grep -qx 'enable_rtsp = 0' "$stage/new.ini"
grep -A1 '^\[network\.ntp\]' "$stage/new.ini" | grep -qx 'enable = 0'
installed=0
finish() {
    status=$?
    trap - EXIT INT TERM HUP
    if [ "$installed" != 1 ]; then
        set +e
        error=0
        for name in $services; do
            if [ -f "$init/disabled-$name" ]; then
                mv "$init/disabled-$name" "$init/$name" || error=1
            fi
        done
        cp -p "$stage/ini" "$ini" || error=1
        cp -p "$stage/lunch" "$lunch" || error=1
        cp -p "$stage/wifi" "$wifi" || error=1
            chown 1005:1005 "$init" "$hooks" || error=1
        sync
        [ "$error" = 0 ] || fail "Restore failed. Retained $stage"
    fi
    rm -rf "$stage"
    exit "$status"
}
trap finish EXIT
trap 'exit 130' INT TERM HUP
chown 0:0 "$init" "$hooks"
sh "$app/scripts/install-on-board.sh" --check-space "$app"
sh "$app/scripts/disable-factory-boot-sound.sh"
cp "$stage/new.ini" "$ini"
printf 'ctrl_interface=/var/run/wpa_supplicant\nap_scan=1\nupdate_config=1\n' > "$wifi"
chown 0:0 "$wifi"
chmod 600 "$wifi"
for name in $services; do mv "$init/$name" "$init/disabled-$name"; done
sh "$app/scripts/install-on-board.sh" "$app"
installed=1
sync
echo XIAOTAI_INSTALL_OK
