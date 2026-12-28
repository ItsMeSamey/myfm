#!/usr/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
if (( $# != 5 && $# != 6 )); then echo "Usage: $0 empty-owned-artifact-dir exact-myfm exact-myfm-core exact-mywm weston-prefix" >&2; exit 2; fi
work=$(realpath "$1"); gui=$(realpath "$2"); core=$(realpath "$3"); wm=$(realpath "$4"); weston=$(realpath "$5"); shift 5
mode=${1:-good}; [[ $mode == good || $mode == unknown || $mode == zero ]]
for bin in "$gui" "$core" "$wm" "$weston/bin/weston"; do test -x "$bin"; done
[[ -d "$work" && $(stat -c %a "$work") == 700 && $(stat -c %u "$work") == "$(id -u)" && -z $(ls -A "$work") ]]
# Existing Desktop harness drives the real nested compositor. Restrict the
# mount view to system libraries and these explicit inputs, not user files.
bwrap --unshare-all --cap-drop ALL --die-with-parent --new-session --clearenv --ro-bind /usr /usr \
 --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --dir /etc \
 --ro-bind /etc/fonts /etc/fonts --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group \
 --ro-bind /etc/nsswitch.conf /etc/nsswitch.conf --ro-bind /etc/machine-id /etc/machine-id \
 --proc /proc --dev /dev --tmpfs /dev/shm --tmpfs /run --tmpfs /tmp --dir /source \
 --ro-bind "$PWD/tests" /source/tests --dir /inputs --ro-bind "$gui" /inputs/myfm \
 --ro-bind "$core" /inputs/core --ro-bind "$wm" /inputs/mywm --ro-bind "$weston" /weston \
 --bind "$work" /fixture --chdir /fixture --setenv PATH /usr/bin --setenv HOME /fixture --setenv LC_ALL C.UTF-8 \
 /usr/bin/python3 -B /source/tests/native_mtp_preview.py --root /fixture --gui /inputs/myfm --core /inputs/core \
 --wm /inputs/mywm --weston /weston --mode "$mode" --parent-pid "$(readlink /proc/self/ns/pid)" \
 --parent-mnt "$(readlink /proc/self/ns/mnt)" --parent-net "$(readlink /proc/self/ns/net)"
