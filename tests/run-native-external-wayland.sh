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
bwrap --ro-bind / / --bind "$work" "$work" --dev /dev --tmpfs /dev/shm --tmpfs /tmp --tmpfs /run/user --proc /proc --unshare-pid --unshare-ipc --unshare-net --die-with-parent \
  python3 tests/native_external_wayland_drag.py "$work" "$gui" "$core" "$wm" "$work/peer" "$weston"
echo "External Wayland fixture artifacts: $work"
