#!/usr/bin/bash
set -euo pipefail
umask 077
export LC_ALL=C.UTF-8
E=/out/evidence; P=/out/package; W=/work
gate(){
 local need=$1 diskneed=$2 m limit current rest disk
 m=$(awk '/^MemAvailable:/{print $2}' /proc/meminfo)
 limit=$(cat /sys/fs/cgroup/memory.max);current=$(cat /sys/fs/cgroup/memory.current)
 [[ "$m" =~ ^[0-9]+$ && "$current" =~ ^[0-9]+$ ]]
 if [[ "$limit" != max ]]; then
  [[ "$limit" =~ ^[0-9]+$ && "$limit" -gt "$current" ]]
  rest=$(((limit-current)/1024));((rest>=m))||m=$rest
 fi
 disk=$(df -Pk "$W"|awk 'END{print $4}')
 printf 'available_kib=%s need=%s disk_kib=%s need=%s\n' "$m" "$need" "$disk" "$diskneed" >>"$E/resource.log"
 [[ "$m" -ge "$need" && "$disk" -ge "$diskneed" ]]
}
if [[ ${1:-} == bootstrap ]]; then
 [[ $(id -u) == 0 && "$BUILD_UID" =~ ^[0-9]+$ && "$BUILD_GID" =~ ^[0-9]+$ && "$BUILD_UID" -ge 1000 && "$BUILD_UID" -le 60000 && "$BUILD_GID" -ge 1000 && "$BUILD_GID" -le 60000 ]]
 # Root creates only signed-package bootstrap logs. Keep them readable by
 # the exact runner/build UID even when bootstrap exits before the builder.
 readable_root_logs(){
  find "$E" -maxdepth 1 -type f -uid 0 -exec chown "$BUILD_UID:$BUILD_GID" {} +
 }
 trap 'rc=$?;trap - EXIT;readable_root_logs || rc=1;exit "$rc"' EXIT
 (cd /input;sha256sum --strict -c input.sha256)
 mkdir -m700 "$W" "$W/source" "$W/home" "$W/runtime"
 mkdir -m700 /dev/shm/myfm-ci-tmp
 [[ $(stat -f -c %T /dev/shm/myfm-ci-tmp) == tmpfs ]]
 gate 4718592 8388608
 # Only the official immutable ALA snapshot, standard Arch package signatures.
 # No host pacman database, keys, user package sources, or privileged mounts.
 cat >"$W/pacman.conf" <<'CONF'
[options]
Architecture = auto
SigLevel = Required DatabaseOptional
LocalFileSigLevel = Required
[core]
Server = https://archive.archlinux.org/repos/2026/12/26/core/os/x86_64
[extra]
Server = https://archive.archlinux.org/repos/2026/12/26/extra/os/x86_64
CONF
 pacman --config "$W/pacman.conf" -Syy --noconfirm >"$E/pkg-db.log" 2>&1
 printf '%s  %s\n' 0afbb43cfc04b4d676e626015756d2f7af6dc87c418e4f00c5d622859e9396c2 /var/lib/pacman/sync/core.db 0170d5b41c97b2e746f845a4abdd9bcc54bae8f4fd54913afed224898e58f447 /var/lib/pacman/sync/extra.db|sha256sum --strict -c - >"$E/pkg-db.sha256.log"
 mapfile -t names < <(sed -E 's/-[^-]+-[^-]+-[^-]+$//' /input/arch-package-closure.txt)
 [[ ${#names[@]} == 347 && $(printf '%s\n' "${names[@]}"|sort -u|wc -l) == 347 ]]
 pacman --config "$W/pacman.conf" -Su --needed --noconfirm "${names[@]}" >"$E/pkg-install.log" 2>&1
 python3 -I -B - <<'PY' >"$E/toolchain-closure.log"
import pathlib as P
expected=set(P.Path('/input/arch-package-closure.txt').read_text().splitlines())
actual=set()
for f in P.Path('/var/lib/pacman/local').glob('*/desc'):
 a=f.read_text().splitlines()
 get=lambda k:a[a.index('%'+k+'%')+1]
 actual.add(get('NAME')+'-'+get('VERSION')+'-'+get('ARCH'))
assert len(expected)==347
assert actual==expected, (sorted(expected-actual),sorted(actual-expected))
for row in sorted(actual):print(row)
PY
 python3 -I -B /input/verify-source.py "$W/source" >"$E/source-verify.log"
 cmp /input/myfm-arch-continuation.sh "$W/source/ci/myfm-arch-continuation.sh"
 cmp /input/verify-resume-evidence.py "$W/source/ci/verify-resume-evidence.py"
 printf '%s  %s\n' 12f7586c9ec0e0d3e0a509698402c836053cf71149f6ad61e104152695de8b7b "$E/toolchain-closure.log" |sha256sum --strict -c -

 # Ordinary container root setup ends here. Actual build/tests unprivileged.
 ! getent passwd "$BUILD_UID" >/dev/null
 if ! getent group "$BUILD_GID" >/dev/null;then groupadd -g "$BUILD_GID" myfm-builder;fi
 useradd -M -u "$BUILD_UID" -g "$BUILD_GID" -d "$W/home" -s /usr/bin/bash myfm-builder
 # /work itself must remain private and be traversable by the builder;
 # the builder also writes the exact public archive under this private root.
 chown "$BUILD_UID:$BUILD_GID" "$W"
 chown -R "$BUILD_UID:$BUILD_GID" "$W/source" "$W/home" "$W/runtime"
 chown "$BUILD_UID:$BUILD_GID" /dev/shm/myfm-ci-tmp "$E" "$P"
 readable_root_logs;trap - EXIT
 exec setpriv --reuid="$BUILD_UID" --regid="$BUILD_GID" --init-groups --no-new-privs \
  env -i PATH=/usr/bin:/bin HOME="$W/home" LC_ALL=C.UTF-8 TMPDIR=/dev/shm/myfm-ci-tmp \
  XDG_RUNTIME_DIR="$W/runtime" XDG_CONFIG_HOME="$W/home/config" XDG_CACHE_HOME="$W/home/cache" \
  XDG_DATA_HOME="$W/home/data" XDG_STATE_HOME="$W/home/state" \
  QT_QPA_PLATFORM=offscreen DBUS_SESSION_BUS_ADDRESS=unix:path="$W/runtime/no-bus" \
  DBUS_SYSTEM_BUS_ADDRESS=unix:path="$W/runtime/no-system" MYFM_TEST_TRASH_HOME_ONLY=1 \
  CARGO_HOME="$W/home/cargo" CARGO_BUILD_JOBS=1 MAKEFLAGS=-j1 \
  /usr/bin/bash "$W/source/ci/myfm-arch-continuation.sh" build
fi
[[ ${1:-} == build && $(id -u) -ne 0 && $(awk '/^CapEff:/{print $2}' /proc/self/status) == 0000000000000000 ]]
ulimit -c 0
cd "$W/source"
mkdir -p .tmp build
gate 4718592 3670016
{ rustc --version; cargo --version; gcc --version; qmake6 -query QT_VERSION; pkg-config --modversion Qt6Widgets; } >"$E/tools.log"
printf '%s  %s\n' c1e4e324fbc0755f85ee42fee68d7250cd4c8e3260472562027f1f2c144076ab "$E/tools.log"|sha256sum --strict -c -
makepkg --printsrcinfo >"$E/actual.SRCINFO";cmp .SRCINFO "$E/actual.SRCINFO"
# Never eval ui.lock. Verify redundant per-consumer audited selection.
mapfile -t keys < ci/ui-selection.pin
[[ ${#keys[@]} == 3 && ${keys[0]} =~ ^public_commit=([a-f0-9]{40})$ ]];shared=${BASH_REMATCH[1]}
[[ ${keys[1]} =~ ^archive_sha256=([a-f0-9]{64})$ ]];sha=${BASH_REMATCH[1]}
[[ ${keys[2]} =~ ^module_digest=([a-f0-9]{64})$ ]];digest=${BASH_REMATCH[1]}
[[ "$(python3 -I -B scripts/stage_ui.py --print-lock)" == "$shared $sha" ]]
archive="$W/smallthingz-ui-$shared.tar.gz"
curl --disable --proto '=https' --fail --silent --show-error --connect-timeout 10 --max-time 90 --max-filesize 33554432 --output "$archive" "https://codeload.github.com/SmallThingz/ui/tar.gz/$shared"
printf '%s  %s\n' "$sha" "$archive"|sha256sum --strict -c - >"$E/ui-archive.log"
export SMALLTHINGZ_UI="$(python3 -I -B scripts/stage_ui.py --archive "$archive" --cache "$W/source/build/smallthingz")"
[[ "$(basename "$SMALLTHINGZ_UI")" == "myfm-$digest" ]]
printf '%s\n' "$digest" >"$E/ui-module.digest"
# The stager closure changed: run the actual revised stage tests.
# No production Cargo build or core harness invocation in this continuation.
python3 -B tests/stage_ui.py >"$E/stage-ui.log" 2>&1
for marker in MYFM_STAGE_ONLY_MODULE_WARM_UNRELATED_COMMIT_REUSE_PASS MYFM_STAGE_SHARED_INPUT_DIGEST_PASS MYFM_STAGE_CHANGED_MODULE_AND_CORRUPT_CACHE_FENCE_PASS MYFM_STAGE_HASH_AND_BOTH_STRICT_NO_SHELL_LOCK_PARSERS_PASS MYFM_STAGE_GLOBAL_ARCHIVE_PATH_AND_TYPE_VALIDATION_PASS; do
 grep -Fxc "$marker" "$E/stage-ui.log"|grep -Fx 1
done
cargo fetch --locked >"$E/cargo-fetch.log" 2>&1
gate 4718592 3670016
mkdir -p target/release
install -m755 /input/retained-myfm-core target/release/myfm-core
install -m644 /input/retained-libmyfm_ui.a target/release/libmyfm_ui.a
verify_reused_core(){
 printf '%s  %s\n' 5722d26ff64cad0bade4c559546e9994c4dd7d0071938f033519e945ec235349 target/release/myfm-core f55e6d106c501e0e18b3653a22f33cfcd3fa3afaafcb3988017ab8b697bdf43e target/release/libmyfm_ui.a |sha256sum --strict -c -
}
verify_reused_core >"$E/core-static-reuse.log"
readelf -h -d target/release/myfm-core >"$E/core-admission.dynamic"
ldd -r target/release/myfm-core >"$E/core-admission.ldd" 2>&1
! grep -Ei 'not found|undefined symbol' "$E/core-admission.ldd"
printf '%s\n' 'REUSED exact prior run51992719467 attempt1 verified 13 controlled, 6 delete, 3 pidfd and self_copy/operation_tasks/controlled_regular_copy statuses0; no harness rerun' >"$E/previous-core-tests-reuse.log"
run(){ local tag=$1;shift;local rc=0;timeout --signal=TERM --kill-after=10s 180s "$@" >"$E/$tag.log" 2>&1 || rc=$?;printf '%s\n' "$rc" >"$E/$tag.status";return "$rc"; }
for t in controlled_directory unknown_copy_progress;do
 run "$t" python3 -B "tests/$t.py" "$W/source/target/release/myfm-core"
done
grep -Fxc 'CONTROLLED_DIRECTORY_PASS pause/resume, cancel, EOF, worker death, alias and replacement' "$E/controlled_directory.log"|grep -Fx 1
grep -Fxc 'CONTROLLED_UNKNOWN_DIRECTORY_PROGRESS_PASS actual >8192, current-copy pause/resume/cancel, owned process I/O, exact publication and cleanup' "$E/controlled_directory.log"|grep -Fx 1
run partial_transfer_invalidation python3 -B tests/partial_transfer_invalidation.py
# Exact changed usage-core already separately native tested; include its three
# focused selectors in this runner's one extra small harness, no network.
cargo test --release --locked --offline -p myfm-usage --lib --no-run --message-format=json >"$E/usage-test.jsonl" 2>"$E/usage-test-build.log"
u=$(python3 -I -B - "$E/usage-test.jsonl" <<'PY'
import json,sys,pathlib
a=[j for l in open(sys.argv[1]) if (j:=json.loads(l)).get('reason')=='compiler-artifact' and j.get('profile',{}).get('test') and j.get('target',{}).get('name')=='myfm_usage' and j.get('executable')]
assert len(a)==1
p=pathlib.Path(a[0]['executable']).resolve()
assert p.is_relative_to(pathlib.Path('target/release').resolve()) and p.is_file()
print(p)
PY
)
for t in refresh_reuses_sorted_slots_and_handles_external_entries checked_pause_before_resolution_waits_for_verified_begin explicit_stop_rejects_late_parent_listing_without_losing_child;do
 run "$t" "$u" "$t" --test-threads=1
 grep -Eq '^test result: ok\. 1 passed; 0 failed; 0 ignored;' "$E/$t.log"
done
verify_reused_core >>"$E/core-static-reuse.log"
gate 5242880 3145728
(cd build;qmake6 ../myfm.pro >"$E/qmake.log" 2>&1;make -j1 >"$E/qt-build.log" 2>&1)
install -m644 build/myfm "$E/retained-myfm";cmp build/myfm "$E/retained-myfm"
verify_reused_core >>"$E/core-static-reuse.log"
(cd "$E";sha256sum retained-myfm >gui.sha256)
frontend="$SMALLTHINGZ_UI/native/applications/myfm"
c++ -std=c++20 -fPIC "$frontend/tests/task_panel.cpp" -o "$W/runtime/task_panel" $(pkg-config --cflags --libs Qt6Widgets Qt6DBus) >"$E/task-panel-build.log" 2>&1
run task-panel "$W/runtime/task_panel"
grep -Fq 'BATCH_OUTPUT_DRAIN PASS' "$E/task-panel.log"
c++ -std=c++20 "$frontend/tests/grid_interaction.cpp" -o "$W/runtime/grid-interaction" >"$E/grid-build.log" 2>&1
run grid-interaction "$W/runtime/grid-interaction"
c++ -std=c++20 -fPIC "$frontend/tests/drag_lease_retirement.cpp" -o "$W/runtime/drag-lease-retirement" $(pkg-config --cflags --libs Qt6Widgets Qt6Concurrent Qt6Network) >"$E/lease-build.log" 2>&1
run archive-retirement python3 -B tests/drag_lease_retirement.py target/release/myfm-core "$W/runtime/drag-lease-retirement"
run archive-retirement-deadline python3 -B "$frontend/tests/drag_retirement_deadline.py" target/release/myfm-core "$W/runtime/drag-lease-retirement"
c++ -std=c++20 -fPIC "$frontend/tests/mtp_pin_preparation.cpp" -o "$W/runtime/mtp-pin-preparation" $(pkg-config --cflags --libs Qt6Core) >"$E/mtp-pin-build.log" 2>&1
run mtp-pin-preparation "$W/runtime/mtp-pin-preparation"
grep -Fxc 'MTP_PIN_PREPARATION_PASS release Escape new-gesture route late receipt exact cleanup valid full batch' "$E/mtp-pin-preparation.log"|grep -Fx 1
for t in ui_grid_gesture ui_history_selection ui_mtp_navigation ui_tab_identity ui_chrome_scale ui_vow_chrome ui_menu_geometry ui_sidebar_narrow ui_system_palette ui_surface_palette;do
 run "$t" python3 -B "tests/$t.py"
done
# Real offscreen draft controls with fake backend; no chmod/real data.
run properties-drafts build/myfm --properties-drafts-test
grep -Fq 'PROPERTIES_DRAFTS PASS' "$E/properties-drafts.log"
# Explicitly no native compositor/physical MTP/portal/FUSE mount tests.
printf '%s\n' 'UNQUALIFIED: native cross-client Wayland/XDND, real portal, physical MTP, FUSE mount, installed target ABI and live desktop' >"$E/unqualified.txt"
for f in build/myfm target/release/myfm-core;do
 n=$(basename "$f")
 readelf -d "$f" >"$E/$n.dynamic"
 ldd -r "$f" >"$E/$n.ldd" 2>&1
 ! grep -Ei 'not found|undefined symbol' "$E/$n.ldd"
done
verify_reused_core >>"$E/core-static-reuse.log"
PKGDEST="$P" makepkg --repackage --nodeps --nocheck --noconfirm --nosign >"$E/package.log" 2>&1
shopt -s nullglob
packages=("$P"/*.pkg.tar.zst)
[[ ${#packages[@]} == 1 && "${packages[0]}" == "$P/itsmesamey.myfm-0.1.0-56-x86_64.pkg.tar.zst" && -f "${packages[0]}" && ! -L "${packages[0]}" ]]
bsdtar -xOf "${packages[0]}" .BUILDINFO >"$E/package.BUILDINFO"
sed -n 's/^installed = //p' "$E/package.BUILDINFO"|sort >"$E/actual-package-closure.txt"
cmp <(sort /input/arch-package-closure.txt) "$E/actual-package-closure.txt"
(cd "$P";sha256sum -- *.pkg.tar.zst >SHA256SUMS;sha256sum --strict -c SHA256SUMS)
verify_reused_core >>"$E/core-static-reuse.log"
printf '%s\n' SUPPORTED_OFFSCREEN_PASS >"$E/qualification.status"
