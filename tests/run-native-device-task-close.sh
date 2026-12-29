#!/usr/bin/bash
# Actual Wayland rename and pending close using only a synthetic linked peer.
set -euo pipefail
cd "$(dirname "$0")/.."
if (( $# != 6 ));then echo "Usage: $0 empty-owned-dir exact-myfm exact-myfm-core exact-mywm weston-prefix private-etc-prefix" >&2;exit 2;fi
work=$(realpath "$1");gui=$(realpath "$2");core=$(realpath "$3");wm=$(realpath "$4");weston=$(realpath "$5");etc=$(realpath "$6")
for bin in "$gui" "$core" "$wm" "$weston/bin/weston";do test -x "$bin";done
for f in passwd group nsswitch.conf machine-id;do test -f "$etc/$f";done
[[ -d "$work" && $(stat -c %a "$work") == 700 && $(stat -c %u "$work") == "$(id -u)" && -z $(ls -A "$work") ]]
bwrap --unshare-all --cap-drop ALL --die-with-parent --new-session --clearenv --ro-bind /usr /usr \
 --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --dir /etc \
 --ro-bind /etc/fonts /etc/fonts --ro-bind "$etc/passwd" /etc/passwd --ro-bind "$etc/group" /etc/group \
 --ro-bind "$etc/nsswitch.conf" /etc/nsswitch.conf --ro-bind "$etc/machine-id" /etc/machine-id \
 --proc /proc --dev /dev --tmpfs /dev/shm --tmpfs /run --tmpfs /tmp --dir /source --dir /inputs \
 --ro-bind "$PWD/tests" /source/tests --ro-bind "$gui" /inputs/myfm --ro-bind "$(dirname "$gui")/libmyfm_gui.so" /inputs/libmyfm_gui.so --ro-bind "$core" /inputs/core \
 --ro-bind "$wm" /inputs/mywm --ro-bind "$weston" /weston \
 --ro-bind "$PWD/tests/fixtures/device_task_close_peer.py" /usr/bin/centeral-folders --ro-bind /usr/bin/false /usr/bin/myfm-devices \
 --bind "$work" /fixture --chdir /fixture --setenv PATH /usr/bin --setenv HOME /fixture --setenv LC_ALL C.UTF-8 \
 /usr/bin/python3 -B /source/tests/native_device_task_close.py --root /fixture --gui /inputs/myfm --core /inputs/core \
 --wm /inputs/mywm --weston /weston --parent-pid "$(readlink /proc/self/ns/pid)" \
 --parent-mnt "$(readlink /proc/self/ns/mnt)" --parent-net "$(readlink /proc/self/ns/net)"
