#!/usr/bin/bash
set -euo pipefail
if (( $# < 5 ));then echo 'Usage: root gui core wm weston [cases]' >&2;exit 2;fi
work=$(realpath "$1");gui=$(realpath "$2");core=$(realpath "$3");wm=$(realpath "$4");weston=$(realpath "$5");shift 5
p=$(dirname "$(readlink -f "$0")");tests="$p"
[[ -d "$work" && $(stat -c %a "$work") == 700 && $(stat -c %u "$work") == "$(id -u)" && -z $(ls -A "$work") ]]
for bin in "$gui" "$core" "$wm" "$weston/bin/weston";do test -x "$bin";done
extra=()
if [[ -n ${MYFM_TEST_RAW_MTP_PEER:-} || -n ${MYFM_TEST_FAKE_MTP_LIBRARY:-} ]];then
 peer=$(realpath "$MYFM_TEST_RAW_MTP_PEER");library=$(realpath "$MYFM_TEST_FAKE_MTP_LIBRARY")
 test -x "$peer";test -f "$library"
 extra=(--ro-bind "$peer" /inputs/raw-uri-peer --ro-bind "$library" /inputs/fake-libmtp.so
        --setenv MYFM_TEST_RAW_MTP_PEER /inputs/raw-uri-peer --setenv MYFM_TEST_FAKE_MTP_LIBRARY /inputs/fake-libmtp.so)
fi
bwrap --unshare-all --cap-drop ALL --die-with-parent --new-session --clearenv --ro-bind /usr /usr \
 --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --dir /etc \
 --ro-bind /etc/fonts /etc/fonts --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group \
 --ro-bind /etc/nsswitch.conf /etc/nsswitch.conf --ro-bind /etc/machine-id /etc/machine-id \
 --proc /proc --dev /dev --tmpfs /dev/shm --tmpfs /cross --tmpfs /run --tmpfs /tmp --dir /source \
 --ro-bind "$tests" /source/tests --dir /inputs --ro-bind "$gui" /inputs/myfm --ro-bind "$core" /inputs/core \
 --ro-bind "$wm" /inputs/mywm --ro-bind "$weston" /weston "${extra[@]}" --bind "$work" /fixture --chdir /fixture \
 --setenv PATH /usr/bin --setenv HOME /fixture --setenv LC_ALL C.UTF-8 \
 /usr/bin/python3 -B /source/tests/native_myfm_dnd.py --inside /fixture --gui /inputs/myfm --core /inputs/core --wm /inputs/mywm --weston /weston \
 --parent-pid-ns "$(readlink /proc/self/ns/pid)" --parent-mnt-ns "$(readlink /proc/self/ns/mnt)" --same-process-only --cases "$@"
