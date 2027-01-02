#!/usr/bin/bash
# Exact product-native direct ABI regression; no real account/device.
set -euo pipefail
(( $# == 2 )) || { echo "Usage: $0 empty-owned-output-dir exact-client-library" >&2;exit 2; }
source=$(realpath "$(dirname "$0")/..");out=$(realpath "$1");library=$(realpath "$2")
[[ -d "$out" && $(stat -c %a "$out") == 700 && $(stat -c %u "$out") == "$(id -u)" && -z $(ls -A "$out") ]]
[[ -f "$library" && ! -L "$library" ]]
readelf -d "$library" | grep -F '[libmysync.so.1]' >/dev/null
frontend="${SMALLTHINGZ_UI:?Stage the exact pinned frontend}/native/applications/myfm"
[[ -f "$frontend/core_worker.hpp" ]]
# The only fixture implementation is test-scoped, never installed. Native
# consumer and all probes still directly link the exact libmysync.so.1 ABI.
c++ -std=c++20 -O1 -fPIC -shared -Wl,-soname,libmysync.so.1 "$source/tests/fixtures/linked_listing_native_api.cpp" $(pkg-config --cflags --libs Qt6Core) -o "$out/libmysync.so.1"
ln -s libmysync.so.1 "$out/libmysync.so"
# Test-only adapter calls the exact Rust planner used by the product GUI.
rustc --edition 2024 --crate-type cdylib -C opt-level=1 -C strip=debuginfo "$source/tests/fixtures/copy_name_ffi.rs" -o "$out/libcopy-name-proof.so"
c++ -std=c++20 -O1 -fPIC -I"$source/ui" $(pkg-config --cflags Qt6Core) -c "$source/ui/linked_devices.cpp" -o "$out/linked-devices.o"
for name in linked_listing_read linked_listing_scheduler linked_native_reviewed linked_native_broad linked_provider_absent linked_copy_names;do
  libdir="$out";lib="$out/libmysync.so.1"
  if [[ "$name" == linked_provider_absent ]];then libdir="$(dirname "$library")";lib="$library";fi
  inputs=("$out/linked-devices.o"); extra=()
  if [[ "$name" == linked_copy_names ]];then read -r -a gio <<< "$(pkg-config --cflags --libs gio-2.0)"; extra=("-L$out" "-lcopy-name-proof" "${gio[@]}");fi
  if [[ "$name" == linked_native_reviewed ]];then inputs=();fi
  c++ -std=c++20 -O1 -fPIC -I"$source/ui" -I"$frontend" "$source/tests/$name.cpp" "${inputs[@]}" -L"$libdir" -lmysync "${extra[@]}" $(pkg-config --cflags --libs Qt6Core Qt6Concurrent) -o "$out/$name"
  readelf -d "$out/$name" | grep -F '[libmysync.so.1]'
  run="$out/$name-runtime";mkdir -m700 "$run" "$run/runtime"
  bwrap --unshare-all --cap-drop ALL --die-with-parent --new-session --clearenv --ro-bind /usr /usr --tmpfs /usr/bin --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --proc /proc --dev /dev --tmpfs /run --tmpfs /tmp --dir /inputs --ro-bind "$out/$name" /inputs/fixture --ro-bind "$lib" /inputs/libmysync.so.1 --ro-bind "$out/libcopy-name-proof.so" /inputs/libcopy-name-proof.so --bind "$run" /fixture --chdir /fixture --setenv HOME /fixture --setenv XDG_RUNTIME_DIR /fixture/runtime --setenv PATH /usr/bin --setenv LD_LIBRARY_PATH /inputs --setenv LC_ALL C.UTF-8 /inputs/fixture
done
