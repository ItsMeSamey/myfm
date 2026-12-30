#!/usr/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $# == 1 ]] || { echo 'Usage: exact-myfm';exit 2; }
binary=$(realpath "$1");script=$(realpath tests/native_device_host.py)
[[ -x "$binary" && -f "$(dirname "$binary")/libmyfm_gui.so" ]]
# Owned small runtime only. Source and build artifacts stay in the dedicated
# project directory; the fixture is detached from the host services/devices.
work=$(mktemp -d "$(pwd)/target/native-device-host.XXXXXX")
chmod 700 "$work"
for helper in findmnt lsblk udisksctl systemctl; do cp "$script" "$work/$helper";chmod 700 "$work/$helper";done
# Only this private ABI fixture is substituted during host qualification.
# Production executable itself must link the package's shared SONAME.
readelf -d "$binary" | grep -F '[libmysync.so.1]'
# Match the union of actual versioned imports of the worker and its GUI
# module. Thumbnail loads the same GUI module via RTLD_NOW; uncalled GUI
# methods are explicit fatal stubs in this private host fixture only.
cat > "$work/mysync-fixture.map" <<'MAP'
MYSYNC_1 {
 global:
  mysync_v1_abi_version;
  mysync_v1_client_open;
  mysync_v1_client_free;
  mysync_v1_folder_host_open;
  mysync_v1_folder_host_next;
  mysync_v1_folder_host_reply;
  mysync_v1_folder_host_free;
  mysync_v1_folder_frame_header;
  mysync_v1_folder_frame_raw;
  mysync_v1_folder_frame_free;
  mysync_v1_cancel_new;
  mysync_v1_cancel_request;
  mysync_v1_cancel_free;
  mysync_v1_folder_request;
  mysync_v1_folder_browse_open_v2;
  mysync_v1_folder_browse_wake;
  mysync_v1_folder_browse_catalog_next;
  mysync_v1_folder_browse_refresh;
  mysync_v1_folder_browse_select;
  mysync_v1_folder_browse_request;
  mysync_v1_folder_browse_ack;
  mysync_v1_folder_browse_close;
  mysync_v1_folder_browse_free;
 local: *;
};
MAP
cc -std=c11 -O2 -fPIC -shared -Wl,-soname,libmysync.so.1 -Wl,--version-script,"$work/mysync-fixture.map" tests/fixtures/native_device_host_api.c -o "$work/libmysync.so.1"
# Exact imported ABI symbols are provided at their version; no host fallback.
imports=$(readelf --dyn-syms --wide "$binary" "$(dirname "$binary")/libmyfm_gui.so"|awk '$7=="UND" && $8 ~ /^mysync_v1_.*@MYSYNC_1$/{sub(/@MYSYNC_1$/,"",$8);print $8}'|sort -u)
exports=$(readelf --dyn-syms --wide "$work/libmysync.so.1"|awk '$7!="UND" && $8 ~ /^mysync_v1_.*@@MYSYNC_1$/{sub(/@@MYSYNC_1$/,"",$8);print $8}'|sort -u)
[[ -n "$imports" && "$imports" == "$exports" && "$(wc -l <<<"$exports")" == 23 ]]
echo EXACT_SYNTHETIC_HOST_ABI_MYSYNC_1_23_CORE_GUI_EXPORTS
optional=()
for exe in ffmpeg pdftoppm busctl;do [[ ! -x /usr/bin/$exe ]] || optional+=(--ro-bind /usr/bin/$exe /usr/bin/$exe);done
export MYFM_TEST_PARENT_MNT_NS=$(readlink /proc/self/ns/mnt)
export MYFM_TEST_PARENT_PID_NS=$(readlink /proc/self/ns/pid)
export PYTHONDONTWRITEBYTECODE=1
bwrap --ro-bind /usr /usr --tmpfs /usr/bin --ro-bind /usr/bin/python3 /usr/bin/python3 "${optional[@]}" --ro-bind /etc /etc --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --symlink usr/bin /sbin --dev /dev --tmpfs /dev/shm --tmpfs /tmp --dir /tmp/myfm-native-host --bind "$work" /tmp/myfm-native-host --tmpfs /run/user --tmpfs /sys --proc /proc --unshare-pid --unshare-ipc --unshare-net --die-with-parent \
    --ro-bind "$binary" /inputs/myfm --ro-bind "$(dirname "$binary")/libmyfm_gui.so" /inputs/libmyfm_gui.so --ro-bind "$script" /inputs/native_device_host.py \
    --ro-bind "$work/libmysync.so.1" /inputs/libmysync.so.1 --setenv LD_LIBRARY_PATH /inputs --ro-bind "$work/findmnt" /usr/bin/findmnt --ro-bind "$work/lsblk" /usr/bin/lsblk --ro-bind "$work/udisksctl" /usr/bin/udisksctl --ro-bind "$work/systemctl" /usr/bin/systemctl \
    python3 /inputs/native_device_host.py /inputs/myfm
echo "Native linked host fixture: $work"
