#!/usr/bin/bash
set -euo pipefail
(( $# == 6 )) || { echo "Usage: $0 empty-owned-dir exact-myfm exact-myfm-core exact-mywm weston-prefix private-etc-prefix" >&2;exit 2; }
here=$(realpath "$(dirname "$0")"); source=$(dirname "$here"); work=$(realpath "$1"); gui=$(realpath "$2"); core=$(realpath "$3"); wm=$(realpath "$4"); weston=$(realpath "$5"); etc=$(realpath "$6")
for bin in "$gui" "$core" "$wm" "$weston/bin/weston";do test -x "$bin";done
[[ -d "$work" && $(stat -c %a "$work") == 700 && $(stat -c %u "$work") == "$(id -u)" && -z $(ls -A "$work") ]]
bwrap --unshare-all --cap-drop ALL --die-with-parent --new-session --clearenv --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --dir /etc --ro-bind /etc/fonts /etc/fonts \
 --ro-bind "$etc/passwd" /etc/passwd --ro-bind "$etc/group" /etc/group --ro-bind "$etc/nsswitch.conf" /etc/nsswitch.conf --ro-bind "$etc/machine-id" /etc/machine-id \
 --proc /proc --dev /dev --tmpfs /dev/shm --tmpfs /run --tmpfs /tmp --dir /source --dir /inputs \
 --ro-bind "$source/tests" /source/tests --ro-bind "$here/native_remote_thumbnail_preference.py" /source/driver.py --ro-bind "$here/fixtures/remote_thumbnail_preference_peer.py" /usr/bin/centeral-folders --ro-bind /usr/bin/false /usr/bin/myfm-devices \
 --ro-bind "$gui" /inputs/myfm --ro-bind "$(dirname "$gui")/libmyfm_gui.so" /inputs/libmyfm_gui.so --ro-bind "$core" /inputs/core --ro-bind "$wm" /inputs/mywm --ro-bind "$weston" /weston --bind "$work" /fixture --chdir /fixture --setenv PATH /usr/bin --setenv HOME /fixture --setenv LC_ALL C.UTF-8 \
 /usr/bin/python3 -B /source/driver.py --parent-pid "$(readlink /proc/self/ns/pid)" --parent-mnt "$(readlink /proc/self/ns/mnt)" --parent-net "$(readlink /proc/self/ns/net)"
