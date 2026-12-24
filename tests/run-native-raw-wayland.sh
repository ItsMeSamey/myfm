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
work=$(mktemp -d "$repo/.tmp/raw-wayland.XXXXXX")
# Use standard checked-in/cached protocol XML, no downloads or dependencies.
protocol=/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
if [[ ! -f "$protocol" ]];then
 shopt -s nullglob; matches=("${CARGO_HOME:-$HOME/.cargo}"/registry/src/*/wayland-protocols-0.32.13/protocols/stable/xdg-shell/xdg-shell.xml)
 [[ ${#matches[@]} == 1 ]];protocol=${matches[0]}
fi
wayland-scanner client-header "$protocol" "$work/xdg-shell.h"
wayland-scanner private-code "$protocol" "$work/xdg-shell.c"
cc -O2 -I"$work" tests/native_uri_wayland_peer.c "$work/xdg-shell.c" $(pkg-config --cflags --libs wayland-client) -o "$work/peer"
export MYFM_TEST_PARENT_MNT_NS=$(readlink /proc/self/ns/mnt)
export MYFM_TEST_PARENT_PID_NS=$(readlink /proc/self/ns/pid)
export MYFM_TEST_RAW_URI_PEER=1
bwrap --ro-bind / / --bind "$work" "$work" --dev /dev --tmpfs /dev/shm --tmpfs /tmp --tmpfs /run/user --proc /proc --unshare-pid --unshare-ipc --unshare-net --die-with-parent \
  python3 tests/native_external_wayland_drag.py "$work" "$gui" "$core" "$wm" "$work/peer" "$weston"
echo "Raw URI fixture artifacts: $work"
