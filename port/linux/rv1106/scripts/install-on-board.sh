#!/bin/sh
# Local root installation. No identity, network, or media test runs here.
set -eu
umask 077
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
[ "$(id -u)" = 0 ] || { echo 'Install requires root' >&2; exit 1; }
check_only=0
if [ "${1:-}" = "--check-space" ]; then check_only=1; shift; fi
[ "$#" = 1 ] || { echo 'Usage: install-on-board.sh [--check-space] /absolute/extracted-release' >&2; exit 2; }
case "$1" in /*) ;; *) exit 2 ;; esac

fail() { echo "$*" >&2; exit 1; }
safe_name() {
    case "$1" in ''|[!a-zA-Z0-9]*|*[!a-zA-Z0-9._-]*) return 1 ;; esac
    [ "${#1}" -le 64 ]
}
managed_target() {
    case "$1" in releases/*) safe_name "${1#releases/}" ;; *) return 1 ;; esac
}
root_owned() {
    # The shipping BusyBox has find but no stat applet. Check only this path.
    [ "$(find "$1" -maxdepth 0 -user 0 ! -perm -020 ! -perm -002 ! -type l -print)" = "$1" ]
}
safe_directory() { [ -d "$1" ] && root_owned "$1"; }
safe_file() { [ -f "$1" ] && root_owned "$1"; }

ca=/etc/ssl/certs/ca-certificates.crt
safe_file "$ca" && [ -s "$ca" ] || fail 'Provision a root-owned system CA bundle before installation'
source_dir=$(cd "$1" && pwd -P)
safe_directory "$source_dir" || fail 'Unsafe source directory'
safe_file "$source_dir/RELEASE" && safe_file "$source_dir/SHA256SUMS" || fail 'Unsafe release metadata'
release=$(cat "$source_dir/RELEASE")
safe_name "$release" || fail 'Invalid release name'
# Packages contain regular files and one local command alias, never external links.
find "$source_dir" -type l -print | while IFS= read -r path; do
    [ "$path" = "$source_dir/bin/tirtcctl" ] && [ "$(readlink "$path")" = luckfox-tirtc ] || exit 1
done || fail 'Unexpected package symlink'
[ -L "$source_dir/bin/tirtcctl" ] || fail 'Missing local control command alias'
find "$source_dir" ! -type f ! -type d ! -type l -print | while IFS= read -r path; do
    [ -z "$path" ] || exit 1
done || fail 'Unexpected special file in package'
find "$source_dir" ! -type l -print | while IFS= read -r path; do
    root_owned "$path" || exit 1
done || fail 'Package ownership or permissions are unsafe'
for path in bin/luckfox-tirtc bin/tirtc-supervisor scripts/S95luckfox-tirtc config/udhcpc/50-luckfox-network; do
    safe_file "$source_dir/$path" || fail "Unsafe package file: $path"
done
(cd "$source_dir" && sha256sum -c SHA256SUMS) || fail 'Source checksum validation failed'

base=/userdata/luckfox-tirtc
init=/etc/init.d/S95luckfox-tirtc
dhcp_hook=/usr/share/udhcpc/default.script.d/50-luckfox-network
safe_directory /usr/share/udhcpc/default.script.d || fail 'DHCP hook directory unavailable'
safe_directory /userdata && safe_directory /etc/init.d && safe_directory /run || fail 'Unsafe installation parent'
# Count the extracted tree and the backups that will coexist with it.
# This is a lower bound. File-system overhead and concurrent writes can
# still change the result, so failures during copy keep their rollback.
check_space() {
    filesystem=$1
    shift
    required=0
    for input in "$source_dir" "$@"; do
        usage=$(du -sk "$input") || fail 'Cannot measure installation size'
        blocks=${usage%%[[:space:]]*}
        case "$blocks" in ''|*[!0-9]*) fail 'Invalid installation size' ;; esac
        required=$((required + blocks))
    done
    report=$(df -Pk "$filesystem") || fail 'Cannot check free space'
    available=$(printf '%s\n' "$report" | awk 'NR == 2 && NF >= 6 { print $4 }')
    case "$available" in ''|*[!0-9]*) fail 'Invalid free space' ;; esac
    printf 'required_kib=%s available_kib=%s\n' "$required" "$available"
    [ "$available" -ge "$required" ] || fail 'Insufficient storage for a staged release. Current service left untouched.'
}
set --
for backup in "$init" "$dhcp_hook"; do
    if [ -e "$backup" ] || [ -L "$backup" ]; then
        safe_file "$backup" || fail 'Unsafe existing service or DHCP hook'
        set -- "$@" "$backup"
    fi
done
if [ "$check_only" = 1 ]; then
    location=/userdata
    if [ -e "$base" ] || [ -L "$base" ]; then
        safe_directory "$base" || fail 'Unsafe installation directory'
        location=$base
    fi
    check_space "$location" "$@"
    exit 0
fi
# The stock installer deliberately refuses an existing installation. Allow
# a retry after rollback, without touching existing or nonempty directories.
base_created=0 releases_created=0
remove_empty_dirs() {
    if [ "$releases_created" = 1 ] && [ ! -L "$base" ]; then
        rmdir "$base/releases" 2>/dev/null || :
    fi
    if [ "$base_created" = 1 ]; then rmdir "$base" 2>/dev/null || :; fi
}
trap remove_empty_dirs 0
if [ ! -e "$base" ] && [ ! -L "$base" ]; then mkdir "$base"; base_created=1; fi
safe_directory "$base" || fail 'Unsafe installation directory'
if [ ! -e "$base/releases" ] && [ ! -L "$base/releases" ]; then
    mkdir "$base/releases"
    releases_created=1
fi
safe_directory "$base/releases" || fail 'Unsafe release directory'
# Serialize the release-name check and PID-lock acquisition, including recovery
# of a dead installer. The directory inode already exists on every version.
exec 9<"$base"
flock -n 9 || fail 'Cannot acquire install lock; check for another running installer'
check_space "$base" "$@"
destination="$base/releases/$release"
[ ! -e "$destination" ] && [ ! -L "$destination" ] || fail 'Release already exists; refusing overwrite'
lock="$base/.install-lock"
if ! mkdir "$lock" 2>/dev/null; then
    safe_directory "$lock" && safe_file "$lock/pid" || fail 'Unsafe install lock; inspect manually'
    owner=$(cat "$lock/pid")
    case "$owner" in ''|*[!0-9]*) fail 'Invalid install lock; inspect manually' ;; esac
    if kill -0 "$owner" 2>/dev/null; then fail 'Another installer is running'; fi
    rm "$lock/pid"
    rmdir "$lock" || fail 'Unexpected stale lock contents; inspect manually'
    mkdir "$lock"
fi
printf '%s\n' "$$" > "$lock/pid"
exec 9<&-
stage="$base/.install-$release.$$"
validation="/run/luckfox-tirtc-install.$$"
init_new="$init.install-$$"
hook_new="$dhcp_hook.install-$$"
phase=prepare
old_target= old_previous= was_running=0 had_init=0
had_hook=0 hook_changed=0 hook_prepared=0
dest_created=0 switched=0 init_changed=0 previous_changed=0 stopped=0 committed=0
stage_created=0 validation_created=0 init_prepared=0

restore_link() {
    link=$1 target=$2
    if [ -n "$target" ]; then
        ln -s "$target" "$link.rollback-$$" && mv -Tf "$link.rollback-$$" "$link"
    else
        rm -f "$link"
    fi
}
finish() {
    code=$?
    trap - 0 INT TERM HUP
    set +e
    rollback_ok=1
    if [ "$committed" = 0 ]; then
        [ "$code" != 0 ] || code=1
        if [ "$base_created" = 1 ]; then
            # The USB installer captures stderr in the computer's install.log.
            printf 'phase=%s exit=%s release=%s\n' "$phase" "$code" "$release" >&2
        else
            printf 'phase=%s\nexit=%s\nrelease=%s\n' "$phase" "$code" "$release" > "$base/install-failed-$release.$$.txt"
        fi
        if [ "$switched" = 1 ] && [ "$was_running" = 1 ] && [ "$init_changed" = 1 ]; then
            "$init" stop || rollback_ok=0
        fi
        if [ "$switched" = 1 ]; then restore_link "$base/current" "$old_target" || rollback_ok=0; fi
        if [ "$previous_changed" = 1 ]; then restore_link "$base/previous" "$old_previous" || rollback_ok=0; fi
        if [ "$init_changed" = 1 ]; then
            if [ "$had_init" = 1 ]; then
                cp -p "$stage/old.init" "$init.restore-$$" && mv -f "$init.restore-$$" "$init" || rollback_ok=0
            else
                rm -f "$init" || rollback_ok=0
            fi
        fi
        if [ "$hook_changed" = 1 ]; then
            if [ "$had_hook" = 1 ]; then
                cp -p "$stage/old.dhcp-hook" "$dhcp_hook.restore-$$" && mv -f "$dhcp_hook.restore-$$" "$dhcp_hook" || rollback_ok=0
            else
                rm -f "$dhcp_hook" || rollback_ok=0
            fi
        fi
        if [ "$stopped" = 1 ] && [ "$was_running" = 1 ] && [ "$rollback_ok" = 1 ]; then
            "$init" start || rollback_ok=0
        fi
        if [ "$dest_created" = 1 ] && [ "$rollback_ok" = 1 ]; then rm -rf "$destination"; fi
        if [ "$rollback_ok" = 1 ]; then
            echo "Install failed during $phase; previous installation restored. The release can be retried." >&2
        else
            echo "Install failed during $phase; recovery needs inspection. Retained $stage and $destination." >&2
        fi
        sync
    fi
    if [ -L "$base/current.new" ] && [ "$(readlink "$base/current.new")" = "releases/$release" ]; then rm "$base/current.new"; fi
    if [ -L "$base/previous.new" ] && [ "$(readlink "$base/previous.new")" = "$old_target" ]; then rm "$base/previous.new"; fi
    [ "$init_prepared" = 0 ] || rm -f "$init_new"
    [ "$hook_prepared" = 0 ] || rm -f "$hook_new"
    [ "$validation_created" = 0 ] || rm -rf "$validation"
    if [ "$stage_created" = 1 ] && [ "$rollback_ok" = 1 ]; then rm -rf "$stage"; fi
    rm "$lock/pid"
    rmdir "$lock"
    if [ "$committed" = 0 ] && [ "$rollback_ok" = 1 ]; then remove_empty_dirs; fi
    exit "$code"
}
trap finish 0
trap 'exit 130' INT
trap 'exit 143' TERM HUP

for name in current previous; do
    path="$base/$name"
    if [ -L "$path" ]; then
        target=$(readlink "$path")
        managed_target "$target" && safe_directory "$base/$target" || fail "Unsafe $name target"
        if [ "$name" = current ]; then old_target=$target; else old_previous=$target; fi
    elif [ -e "$path" ]; then fail "$name is not a managed symlink"; fi
    if [ -L "$path.new" ]; then
        managed_target "$(readlink "$path.new")" || fail "Unmanaged stale $name.new; inspect manually"
        rm "$path.new"
    elif [ -e "$path.new" ]; then fail "Unmanaged stale $name.new; inspect manually"; fi
done
if [ -e "$init" ] || [ -L "$init" ]; then
    safe_file "$init" && [ -x "$init" ] || fail 'Unsafe existing init script'
    had_init=1
fi
if [ -e "$dhcp_hook" ] || [ -L "$dhcp_hook" ]; then
    safe_file "$dhcp_hook" || fail 'Unsafe DHCP integration hook'
    had_hook=1
fi
mkdir "$stage"; stage_created=1
mkdir "$validation"; validation_created=1
[ "$had_init" = 0 ] || cp -p "$init" "$stage/old.init"
[ "$had_hook" = 0 ] || cp -p "$dhcp_hook" "$stage/old.dhcp-hook"
mkdir "$stage/release"
cp -a "$source_dir/." "$stage/release/"
(cd "$stage/release" && sha256sum -c SHA256SUMS) || fail 'Copied release checksum validation failed'
chmod 755 "$stage/release/bin/luckfox-tirtc" "$stage/release/bin/tirtc-supervisor"
phase=validate
LD_LIBRARY_PATH="$stage/release/lib" "$stage/release/bin/luckfox-tirtc" --help >/dev/null
LD_LIBRARY_PATH="$stage/release/lib" LUCKFOX_VQE_CONFIG="$stage/release/config/config_aivqe.json" \
    "$stage/release/bin/luckfox-tirtc" --check-config \
    --state-dir "$validation/state" --run-dir "$validation/run" \
    --ca-file "$ca"
# Prepare the init file before interrupting a healthy old installation.
[ ! -e "$init_new" ] && [ ! -L "$init_new" ] || fail 'Init staging path already exists'
init_prepared=1
cp "$stage/release/scripts/S95luckfox-tirtc" "$init_new"
chmod 755 "$init_new"
[ ! -e "$hook_new" ] && [ ! -L "$hook_new" ] || fail 'DHCP staging path already exists'
hook_prepared=1
cp "$stage/release/config/udhcpc/50-luckfox-network" "$hook_new"
chmod 755 "$hook_new"
dest_created=1
mv -T "$stage/release" "$destination"
ln -s "releases/$release" "$base/current.new"
if [ -n "$old_target" ]; then ln -s "$old_target" "$base/previous.new"; fi
if [ "$had_init" = 1 ]; then
    if "$init" status >/dev/null 2>&1; then was_running=1; fi
    # The child can be in retry backoff, when tirtcctl status is unavailable.
    if [ -r /run/luckfox-tirtc/supervisor.lock ]; then
        owner=$(cat /run/luckfox-tirtc/supervisor.lock)
        case "$owner" in ''|*[!0-9]*) ;; *)
            exe=$(readlink "/proc/$owner/exe" 2>/dev/null || :)
            case "$exe" in "$base"/releases/*/bin/tirtc-supervisor)
                if kill -0 "$owner" 2>/dev/null; then was_running=1; fi ;;
            esac ;;
        esac
    fi
fi
phase=switch
if [ "$was_running" = 1 ]; then stopped=1; "$init" stop; fi
switched=1
mv -Tf "$base/current.new" "$base/current"
init_changed=1
mv -f "$init_new" "$init"
hook_changed=1
mv -f "$hook_new" "$dhcp_hook"
sync
phase=start
if [ "$was_running" = 1 ]; then
    phase=local-readiness
    "$init" start || fail 'New application failed local readiness; rolling back'
fi
if [ -n "$old_target" ]; then previous_changed=1; mv -Tf "$base/previous.new" "$base/previous"; fi
sync
committed=1
if [ "$was_running" = 1 ]; then
    echo "Installed $release; service running."
else
    echo "Installed $release. Start explicitly: $init start"
fi
