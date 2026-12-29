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
cc -std=c11 -O2 -fPIC -shared -Wl,-soname,libmysync.so.1 tests/fixtures/native_device_host_api.c -o "$work/libmysync.so.1"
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
