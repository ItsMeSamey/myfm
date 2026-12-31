#!/usr/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [ "$#" -ne 4 ]; then
  echo "Usage: $0 exact-myfm exact-myfm-core exact-mywm weston-prefix" >&2; exit 2
fi
gui=$(realpath "$1"); core=$(realpath "$2"); wm=$(realpath "$3"); weston=$(realpath "$4")
for bin in "$gui" "$core" "$wm" "$weston/bin/weston"; do test -x "$bin"; done
repo=$(dirname "$(git rev-parse --path-format=absolute --git-common-dir)")
mkdir -p "$repo/.tmp"
work=$(mktemp -d "$repo/.tmp/external-wayland.XXXXXX")
# One tiny independent Qt peer, no application/dependency rebuild.
g++ -std=c++20 -O1 -fPIC -no-pie tests/native_external_wayland_peer.cpp -o "$work/peer" $(pkg-config --cflags --libs Qt6Widgets)
export MYFM_TEST_PARENT_MNT_NS=$(readlink /proc/self/ns/mnt)
export MYFM_TEST_PARENT_PID_NS=$(readlink /proc/self/ns/pid)
if [[ ${MYFM_TEST_EXTERNAL_CASES:-} == out-cancel-menu-repeat-product-release-private-bus ]]; then
  # This explicit offline case uses an isolated bus with no portal or host
  # services. The ordinary portal tests below still require their real mount.
  printf 'fixture:x:%s:%s:Fixture:/fixture:/bin/false\n' "$(id -u)" "$(id -g)" >"$work/passwd"
  printf 'fixture:x:%s:\n' "$(id -g)" >"$work/group"
  mkdir -m700 "$work/results"
  echo "Private release results: $work/results"
  exec bwrap --unshare-all --clearenv --cap-drop ALL --die-with-parent --new-session \
    --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib --symlink "$(realpath /lib64)" /lib64 \
    --dir /etc --ro-bind /etc/fonts /etc/fonts --ro-bind /etc/nsswitch.conf /etc/nsswitch.conf \
    --ro-bind /etc/machine-id /etc/machine-id --ro-bind "$work/passwd" /etc/passwd --ro-bind "$work/group" /etc/group \
    --proc /proc --dev /dev --tmpfs /dev/shm --tmpfs /run --tmpfs /tmp --dir /inputs \
    --ro-bind "$PWD/tests" /source/tests --ro-bind "$gui" /inputs/myfm \
    --ro-bind "$(dirname "$gui")/libmyfm_gui.so" /inputs/libmyfm_gui.so --ro-bind "$core" /inputs/core \
    --ro-bind "$wm" /inputs/mywm --ro-bind "$weston" /weston --ro-bind "$work/peer" /inputs/peer \
    --bind "$work/results" /fixture --chdir /fixture --setenv PATH /usr/bin --setenv HOME /fixture --setenv LC_ALL C.UTF-8 \
    --setenv MYFM_TEST_PARENT_PID_NS "$MYFM_TEST_PARENT_PID_NS" --setenv MYFM_TEST_PARENT_MNT_NS "$MYFM_TEST_PARENT_MNT_NS" \
    --setenv MYFM_TEST_EXTERNAL_CASES "$MYFM_TEST_EXTERNAL_CASES" --setenv MYFM_TEST_CONTROLLED_PORTAL 1 \
    --setenv MYFM_TEST_NO_PORTAL 1 --setenv DBUS_SYSTEM_BUS_ADDRESS unix:path=/run/no-system \
    /usr/bin/dbus-run-session -- /usr/bin/python3 -B /source/tests/native_external_wayland_drag.py \
    /fixture /inputs/myfm /inputs/core /inputs/mywm /inputs/peer /weston
fi
python3 tests/private_host_document_portal.py "$work" -- \
  python3 tests/native_external_wayland_drag.py "$work" "$gui" "$core" "$wm" "$work/peer" "$weston"
echo "External Wayland fixture artifacts: $work"
