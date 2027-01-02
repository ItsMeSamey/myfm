# Maintainer: ItsMeSamey
pkgname=itsmesamey.myfm
conflicts=('myfm')
pkgver=0.1.0
pkgrel=126
pkgdesc='Lightweight Linux file manager with Rust filesystem backend and Qt interface'
arch=('x86_64')
url='https://github.com/ItsMeSamey/myfm'
license=('MIT')
# Optional private distribution build only. The local artifact declares
# the actual glibc DT_RELR loader floor; default/public recipe is unchanged.
_glibc_dep=glibc
if [[ "${MY_LOCAL_RELR:-0}" == 1 ]];then
 [[ "${MY_LOCAL_PACKAGE:-0}" == 1 ]] || return 1
 _glibc_dep='glibc>=2.36'
fi
depends=('libmysync>=1.0.0-3' 'libmysync.so=1-64' 'mysync-client-abi=1' 'mysync-client-folder=1' 'mysync-ore1-folder=1' 'mysync-client-folder-wake=1' 'mysync-ore1-folder-wake=1' 'qt6-base' 'qt6-svg' 'libmtp' 'libarchive' "$_glibc_dep" 'libgcc' 'libstdc++' 'coreutils' 'util-linux' 'glib2' 'xdg-utils' 'udisks2' 'systemd' 'xz' 'gzip' 'bzip2' 'zstd' 'hicolor-icon-theme')
unset _glibc_dep
makedepends=('python' 'rust' 'gcc' 'make' 'binutils' 'pkgconf')
checkdepends=('bubblewrap')
optdepends=('breeze-icons: KDE Breeze MIME and folder icons' 'ffmpeg: video thumbnails' 'poppler: PDF thumbnails' 'itsmesamey.myterm: default terminal integration' 'polkit: optional native administrator deletion authorization' 'fuse3: optional archive drag streaming')
options=('!debug' '!lto')
# Read exactly two validated data lines. Never source/evaluate ui.lock.
_ui_lock="${startdir:-$PWD}/ui.lock"
[[ -f "$_ui_lock" && ! -L "$_ui_lock" && $(stat -c %s "$_ui_lock") == 128 ]] || return 1
mapfile -t _ui_lock_lines < "$_ui_lock" || return 1
[[ ${#_ui_lock_lines[@]} == 2 && ${_ui_lock_lines[0]} =~ ^_ui_commit=([a-f0-9]{40})$ ]] || return 1
_ui_commit="${BASH_REMATCH[1]}"
[[ ${_ui_lock_lines[1]} =~ ^_ui_sha256=([a-f0-9]{64})$ ]] || return 1
_ui_sha256="${BASH_REMATCH[1]}"
printf '_ui_commit=%s\n_ui_sha256=%s\n' "$_ui_commit" "$_ui_sha256" | cmp -s - "$_ui_lock" || return 1
unset _ui_lock _ui_lock_lines
_ui_archive="smallthingz-ui-$_ui_commit.tar.gz"
source=("$_ui_archive::https://codeload.github.com/SmallThingz/ui/tar.gz/$_ui_commit")
sha256sums=("$_ui_sha256")
noextract=("$_ui_archive")
_stage_myfm_ui(){
 SMALLTHINGZ_UI=$(python3 scripts/stage_ui.py --archive "$srcdir/$_ui_archive" --cache "$srcdir/ui-cache") || return 1
 export SMALLTHINGZ_UI
}
build(){
 cd "$startdir" || return 1
 _stage_myfm_ui || return 1
 if [[ "${MY_LOCAL_RELR:-0}" == 1 ]];then
  cargo rustc --locked --offline --release -p myfm-core --bin myfm -- -C link-arg=-Wl,-z,pack-relative-relocs || return 1
  cargo build --locked --offline --release -p myfm-ui || return 1
 else
  cargo build --locked --offline --release -p myfm-core -p myfm-ui || return 1
 fi
 mkdir -p build; cd build; qmake6 ../myfm.pro; make; ln -f ../target/release/myfm myfm; }
check(){
 cd "$startdir" || return 1
 _stage_myfm_ui || return 1
 local frontend="$SMALLTHINGZ_UI/native/applications/myfm"
 mkdir -p .tmp
 python3 -B tests/stage_ui.py
 if [[ "${MY_LOCAL_RELR:-0}" == 1 ]];then
  local dynamic versions
  dynamic=$(readelf -dW target/release/myfm) || return 1
  versions=$(readelf -VW target/release/myfm) || return 1
  [[ "$dynamic" == *'(RELR)'* && "$versions" == *GLIBC_ABI_DT_RELR* ]] || return 1
 fi
 cargo test --locked --offline -p myfm-core -p myfm-ui -p myfm-usage
 # Unconditional GUI checks require the same exact uninstalled QA
 # worker and GUI module. Package consumes only normal release artifacts.
 MYFM_BUILD_JOBS=1 ./build-qa.sh || return 1
 [[ -x build/qa/myfm && -f build/qa/libmyfm_gui.so && build/qa/myfm -ef target/qa/myfm ]] || return 1
 # Both normal and private QA use the same exact executable-owned loader ABI.
 local module exported
 for module in build/libmyfm_gui.so build/qa/libmyfm_gui.so;do
  exported=$(nm -D --defined-only --format=posix "$module") || return 1
  [[ "$(printf '%s\n' "$exported" | awk '{print $1}')" == myfm_qt_main_v2 ]] || return 1
  [[ "$(printf '%s\n' "$exported" | awk '{print $2}')" == T ]] || return 1
 done
 local sandbox; sandbox=$(mktemp -d "$startdir/.tmp/pkg-test.XXXXXX")
 # Never inherit host Wayland/GTK theme plugins in the offscreen checks.
 unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET QT_QPA_PLATFORMTHEME GDK_BACKEND QT_STYLE_OVERRIDE MYFM_TEST_PLATFORM
 export MYFM_TEST_TRASH_HOME_ONLY=1 XDG_CONFIG_HOME="$sandbox/config" XDG_STATE_HOME="$sandbox/state" XDG_DATA_HOME="$sandbox/data" XDG_CACHE_HOME="$sandbox/cache" QT_QPA_PLATFORM=offscreen
 # Linked host native unit tests are part of the Rust test above.
 python3 -B tests/desktop_cli.py || return 1
 mkdir -m700 "$sandbox/partial-delete" || return 1
 python3 -I -B tests/delete_progress_partial.py "$startdir/target/release/myfm" "$sandbox/partial-delete" || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/linked_devices.cpp -o "$sandbox/linked_devices" $(pkg-config --cflags --libs Qt6Widgets Qt6Concurrent) || return 1
 "$sandbox/linked_devices" || return 1
 c++ -std=c++20 -fPIC -Iui tests/remote_thumbnail_grid.cpp -o "$sandbox/remote_thumbnail_grid" $(pkg-config --cflags --libs Qt6Widgets Qt6Concurrent) || return 1
 "$sandbox/remote_thumbnail_grid" || return 1
 cc -shared -fPIC tests/fixtures/mtp_rw_mock.c -o "$sandbox/mtp_rw_mock.so" || return 1
 c++ -std=c++20 -fPIC -Iui -I"$frontend" tests/mtp_listing_qt.cpp -o "$sandbox/mtp_listing_qt" $(pkg-config --cflags --libs Qt6Widgets Qt6Concurrent) || return 1
 "$sandbox/mtp_listing_qt" "$startdir/target/release/myfm" "$sandbox/mtp_rw_mock.so" || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/linked_typed_route_owner.cpp -o "$sandbox/linked_typed_route_owner" $(pkg-config --cflags --libs Qt6Core) || return 1
 "$sandbox/linked_typed_route_owner" || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/linked_typed_browse_adapter.cpp -o "$sandbox/linked_typed_browse_adapter" $(pkg-config --cflags --libs Qt6Core) || return 1
 "$sandbox/linked_typed_browse_adapter" "$startdir/tests/fixtures/linked_typed_browse.py" "$sandbox" || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/linked_operation_durability.cpp -o "$sandbox/linked_operation_durability" $(pkg-config --cflags --libs Qt6Core) || return 1
 "$sandbox/linked_operation_durability" "$sandbox" || return 1
 "$sandbox/linked_operation_durability" "$sandbox" --owned-file-sync-fault || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/linked_typed_copy_adapter.cpp -o "$sandbox/linked_typed_copy_adapter" $(pkg-config --cflags --libs Qt6Core) || return 1
 "$sandbox/linked_typed_copy_adapter" "$startdir/tests/fixtures/linked_typed_browse.py" "$sandbox" || return 1
 # Direct native ABI tests; legacy wire fixture checks alone cannot qualify it.
 mkdir -m700 "$sandbox/native-linked-api"
 bash tests/run-linked-listing-read.sh "$sandbox/native-linked-api" /usr/lib/libmysync.so.1 || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/device_mutation_task.cpp -o "$sandbox/device_mutation_task" $(pkg-config --cflags --libs Qt6Core Qt6Concurrent) || return 1
 "$sandbox/device_mutation_task" || return 1
 c++ -std=c++20 -fPIC -I"$frontend" "$frontend/tests/file_icon_theme.cpp" -o "$sandbox/file_icon_theme" $(pkg-config --cflags --libs Qt6Widgets) || return 1
 mkdir -p "$sandbox/icon-theme" || return 1
 "$sandbox/file_icon_theme" "$sandbox/icon-theme" resolver || return 1
 c++ -std=c++20 -fPIC "$frontend/tests/file_row_selection.cpp" -o "$sandbox/file-row-selection" $(pkg-config --cflags --libs Qt6Widgets) || return 1
 "$sandbox/file-row-selection" || return 1
 c++ -std=c++20 -fPIC "$frontend/tests/trash_refresh_selection.cpp" -o "$sandbox/trash-refresh-selection" $(pkg-config --cflags --libs Qt6Widgets) || return 1
 QT_QPA_PLATFORM=offscreen "$sandbox/trash-refresh-selection" || return 1
 c++ -std=c++20 -fPIC "$frontend/tests/trash_transfer_receipt.cpp" -o "$sandbox/trash-transfer-receipt" $(pkg-config --cflags --libs Qt6Core) || return 1
 "$sandbox/trash-transfer-receipt" || return 1
 python3 -B tests/trash_checked_describe.py || return 1
 python3 -B tests/trash_restore_checked.py || return 1
 python3 -B tests/trash_info_spec.py || return 1
 python3 -B tests/ui_trash_transfer_controls.py || return 1
 python3 -B tests/virtual_drop_receipt.py || return 1
 python3 -B tests/nested_trash_move.py || return 1
 python3 -B tests/ui_virtual_drop_choice.py || return 1
 MYFM_TEST_LOCAL_ARCHIVE_UI=1 python3 -B tests/local_archive_receipt.py || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/trash_details.cpp -o "$sandbox/trash_details" $(pkg-config --cflags --libs Qt6Widgets Qt6Test) || return 1
 "$sandbox/trash_details" || return 1
 for t in ui_icon_theme ui_surface_palette ui_system_palette ui_vow_chrome ui_menu_geometry ui_chrome_scale ui_sidebar_narrow ui_sidebar_resize core deletion_access properties properties_contents default_open context_launch local_launch ui_keyboard_actions icons devices device_actions archive archive_clipboard archive_extract_here archive_export_identity archive_export_group search search_session open_with usage usage_session usage_delete rename ui_bulk_preview ui_read_worker rename_record fileops_regression ui_cut_clipboard batch self_copy batch_undo progress progress_dirs undo undo_copy trash trash_browse trash_clipboard trash_state undo_trash mtp_uri mtp_protocol mtp_session mtp_rw mtp_listing_stream mtp_tree mtp_properties ui_layout ui_archive ui_archive_clipboard ui_archive_extract ui_mtp_mock ui_mtp_rw_mock ui_mtp_tree_mock ui_mtp_properties ui_mtp_cooperative_owner ui_mtp_navigation ui_mtp_failed_navigation ui_mtp_clipboard_routing ui_interactions ui_inline_rename ui_tab_identity ui_history_selection ui_usage_toolbar ui_dialog_size ui_usage_tabs ui_usage_navigation ui_clipboard ui_model ui_model_mixed model_navigation ui_session_writes ui_hidden ui_trash ui_trash_activation ui_trash_clipboard ui_places ui_trash_band ui_grid_gesture ui_secondary_dialogs trash_checked ui_trash_delete_identity; do python "tests/$t.py"; done
 python3 -B tests/blank_route_context.py || return 1
 python3 -B tests/ui_mtp_preview.py || return 1
 python3 -B tests/mtp_preview.py || return 1
 python3 -B tests/mtp_put_drop.py || return 1
 cc -O1 tests/mtp_checked_storage.c -lmtp -o "$sandbox/mtp-checked-storage" || return 1
 "$sandbox/mtp-checked-storage" || return 1
 c++ -std=c++20 -fPIC -I"$frontend" tests/mtp_deferred_drop.cpp -o "$sandbox/mtp-deferred-drop" $(pkg-config --cflags --libs Qt6Core Qt6Network) || return 1
 "$sandbox/mtp-deferred-drop" --pure || return 1
 "$sandbox/mtp-deferred-drop" --same-process || return 1
 python3 -B tests/mtp_deferred_drop.py "$sandbox/mtp-deferred-drop" || return 1
 cc -O1 tests/mtp_preview_sink.c -lmtp -o "$sandbox/mtp-preview-sink" || return 1
 (cd "$sandbox"; ./mtp-preview-sink) || return 1
 python3 -B tests/ui_local_drop_choice.py
 mkdir -m700 "$sandbox/drop-checked-cli"
 python3 -B tests/drop_checked_cli.py "$startdir/target/qa/myfm" "$sandbox/drop-checked-cli"
 python tests/operation_tasks.py "$startdir/target/qa/myfm"
 python tests/unknown_copy_progress.py "$startdir/target/qa/myfm"
 python tests/partial_transfer_invalidation.py
 python tests/controlled_regular_copy.py "$startdir/target/qa/myfm"
 TMPDIR="$sandbox" python tests/controlled_directory.py "$startdir/target/qa/myfm"
 c++ -std=c++20 -fPIC "$frontend/tests/task_panel.cpp" -o "$sandbox/task_panel" $(pkg-config --cflags --libs Qt6Widgets Qt6DBus)
 "$sandbox/task_panel"
 c++ -std=c++20 "$frontend/tests/grid_interaction.cpp" -o "$sandbox/grid-interaction"
 "$sandbox/grid-interaction"
 c++ -std=c++20 -fPIC -O1 "$frontend/tests/primary_release_activation.cpp" -o "$sandbox/primary-release-activation" $(pkg-config --cflags --libs Qt6Widgets Qt6Concurrent Qt6Network Qt6DBus) || return 1
 "$sandbox/primary-release-activation" || return 1
 c++ -std=c++20 -fPIC "$frontend/tests/drag_lease_retirement.cpp" -o "$sandbox/drag-lease-retirement" $(pkg-config --cflags --libs Qt6Widgets Qt6Concurrent Qt6Network Qt6DBus)
 TMPDIR="$sandbox" python3 -B tests/drag_lease_retirement.py "$startdir/target/qa/myfm" "$sandbox/drag-lease-retirement"
 TMPDIR="$sandbox" python3 -B "$frontend/tests/drag_retirement_deadline.py" "$startdir/target/qa/myfm" "$sandbox/drag-lease-retirement"
 c++ -std=c++20 -fPIC "$frontend/tests/mtp_pin_preparation.cpp" -o "$sandbox/mtp-pin-preparation" $(pkg-config --cflags --libs Qt6Core)
 "$sandbox/mtp-pin-preparation"
 c++ -std=c++20 -fPIC "$frontend/tests/archive_drag_presentation.cpp" -o "$sandbox/archive-drag-presentation" $(pkg-config --cflags --libs Qt6Core)
 "$sandbox/archive-drag-presentation"
 c++ -std=c++20 -fPIC "$frontend/tests/drag_appearance.cpp" -o "$sandbox/drag-appearance" $(pkg-config --cflags --libs Qt6Widgets)
 "$sandbox/drag-appearance"
 # Explicit synthetic client-contract test on its own temporary D-Bus.
 # This is not a real document portal, file grant or desktop drag test.
 if [[ "${MYFM_TEST_PORTAL_PRIVATE:-0}" == 1 ]]; then
  local portal_tmp; portal_tmp=$(mktemp -d /tmp/myfm-portal-synthetic.XXXXXX) || return 1
  c++ -std=c++20 -fPIC "$frontend/tests/portal_drag_transfer.cpp" -o "$sandbox/portal-drag-transfer" $(pkg-config --cflags --libs Qt6Widgets Qt6Concurrent Qt6DBus) || return 1
  env -u DBUS_SESSION_BUS_ADDRESS -u DBUS_STARTER_ADDRESS -u DBUS_STARTER_BUS_TYPE MYFM_PORTAL_SYNTHETIC_TEST=1 MYFM_PORTAL_TEST_ROOT="$portal_tmp" dbus-run-session -- "$sandbox/portal-drag-transfer" || return 1
  rmdir "$portal_tmp" || return 1
 fi
 c++ -std=c++20 -fPIC -I"$frontend" tests/no_external_picker.cpp -o "$sandbox/no_external_picker" $(pkg-config --cflags --libs Qt6Core gio-2.0)
 "$sandbox/no_external_picker"
 # Bounded cooperative-copy receipt policy, with explicit opt-in to native
 # abstract sockets when the package build permits that Linux namespace.
 c++ -std=c++20 -fPIC -I"$frontend" tests/mtp_drag_capability.cpp -o "$sandbox/mtp-drag-capability" $(pkg-config --cflags --libs Qt6Core Qt6Network)
 if [[ "${MYFM_TEST_MTP_ABSTRACT:-0}" == 1 ]]; then
  python tests/mtp_drag_capability.py "$sandbox/mtp-drag-capability"
 else
  "$sandbox/mtp-drag-capability" --pure
 fi
 # Separate reusable clipboard Copy capability, with no GUI/device
 # access. Native abstract AF_UNIX is explicit opt-in as above.
 c++ -std=c++20 -fPIC -I"$frontend" tests/mtp_clipboard_capability.cpp -o "$sandbox/mtp-clipboard-capability" $(pkg-config --cflags --libs Qt6Core Qt6Network)
 if [[ "${MYFM_TEST_MTP_ABSTRACT:-0}" == 1 ]]; then
  python tests/mtp_clipboard_capability.py "$sandbox/mtp-clipboard-capability"
 else
  "$sandbox/mtp-clipboard-capability" --pure
 fi
 # Current-directory thumbnail receipt/event fencing and exact empty
 # stage parent/leaf cleanup, both using only private synthetic files.
 c++ -std=c++20 -fPIC "$frontend/tests/thumbnail_invalidation.cpp" -o "$sandbox/thumbnail-invalidation" $(pkg-config --cflags --libs Qt6Core)
 c++ -std=c++20 -fPIC -I"$frontend" tests/mtp_stage_cleanup.cpp -o "$sandbox/mtp-stage-cleanup" $(pkg-config --cflags --libs Qt6Core)
 TMPDIR="$sandbox" "$sandbox/thumbnail-invalidation"
 TMPDIR="$sandbox" "$sandbox/mtp-stage-cleanup"
 # Optional true cross-process XDND gate uses an explicitly supplied
 # isolated Xvfb and existing libXtst; no new runtime/build dependency.
 if [[ -n "${MYFM_TEST_XVFB:-}" ]]; then MYFM_TEST_STREAM_GUI=0 MYFM_GUI="$startdir/build/qa/myfm" MYFM_CORE="$startdir/target/qa/myfm" python tests/native_external_drag.py; fi
 # Explicit opt-in only. Refuse the mount test if an isolated mount namespace
 # cannot be created using existing permissions; ordinary checks never mount.
 if [[ "${MYFM_TEST_STREAM_MOUNT:-0}" == 1 ]]; then
  MYFM_TEST_PARENT_MNT_NS="$(readlink /proc/self/ns/mnt)" MYFM_TEST_PARENT_PID_NS="$(readlink /proc/self/ns/pid)" unshare --user --map-root-user --mount --propagation private --pid --fork --kill-child -- python tests/archive_stream_mount.py
  if [[ "${MYFM_TEST_STREAM_GUI:-0}" == 1 && -n "${MYFM_TEST_XVFB:-}" ]]; then
   MYFM_TEST_PARENT_MNT_NS="$(readlink /proc/self/ns/mnt)" MYFM_TEST_PARENT_PID_NS="$(readlink /proc/self/ns/pid)" MYFM_GUI="$startdir/build/qa/myfm" MYFM_CORE="$startdir/target/qa/myfm" unshare --user --map-root-user --mount --propagation private --pid --fork --kill-child -- python tests/native_external_drag.py
  fi
 fi
 rm -rf -- "$sandbox"
}
package(){
 cd "$startdir"
 # The exact staged shared UI introduces desktop theme/style MIT notices.
 _stage_myfm_ui || return 1
 install -Dm755 target/release/myfm "$pkgdir/usr/bin/myfm"
 install -Dm755 build/libmyfm_gui.so "$pkgdir/usr/lib/myfm/libmyfm_gui.so"
 install -Dm644 packaging/myfm-devices.service "$pkgdir/usr/lib/systemd/user/myfm-devices.service"
 install -Dm644 packaging/myfm.desktop "$pkgdir/usr/share/applications/itsmesamey.myfm.desktop"
 install -Dm644 packaging/myfm-usage.desktop "$pkgdir/usr/share/applications/myfm-usage.desktop"
 install -Dm644 packaging/myfm.svg "$pkgdir/usr/share/icons/hicolor/scalable/apps/myfm.svg"
 install -Dm644 packaging/myfm-usage.svg "$pkgdir/usr/share/icons/hicolor/scalable/apps/myfm-usage.svg"
 if [[ "${MY_LOCAL_PACKAGE:-0}" != 1 ]]; then
     install -Dm644 LICENSE "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
 fi
 install -Dm644 "$SMALLTHINGZ_UI/qt/include/smallthingz/LICENSE-myted" "$pkgdir/usr/share/licenses/$pkgname/LICENSE-SHARED-MYTED" || return 1
 install -Dm644 "$SMALLTHINGZ_UI/qt/licenses/MyVid-MIT.txt" "$pkgdir/usr/share/licenses/$pkgname/LICENSE-SHARED-MYVID" || return 1
 install -Dm644 THIRD_PARTY_LICENSES "$pkgdir/usr/share/licenses/$pkgname/THIRD_PARTY_LICENSES"
 # Same source notices cover the shared disk-usage implementation without
 # pulling the standalone TUI executable or its dependencies into MyFM.
 install -Dm644 packaging/ldu-notices/LICENSE-LDU "$pkgdir/usr/share/licenses/$pkgname/LICENSE-LDU"
 bash packaging/install-rust-notice.sh "$pkgdir/usr/share/licenses/$pkgname" || return 1
 # A reused, exact older UI static library may carry a different Rust
 # standard-library notice. Fresh builds use only the current compiler notice.
 if [[ -n "${MYFM_REUSED_UI_NOTICE:-}" ]];then
  [[ -f "$MYFM_REUSED_UI_NOTICE" && ! -L "$MYFM_REUSED_UI_NOTICE" && $(stat -c %s "$MYFM_REUSED_UI_NOTICE") == 1172 ]] || return 1
  printf '%s  %s\n' f55e6d106c501e0e18b3653a22f33cfcd3fa3afaafcb3988017ab8b697bdf43e target/release/libmyfm_ui.a 8433d35adc83e79d0ed72c853f28d814f66588970faa5fa65da3161667075a42 "$MYFM_REUSED_UI_NOTICE" | sha256sum --strict -c - || return 1
  install -Dm644 "$MYFM_REUSED_UI_NOTICE" "$pkgdir/usr/share/licenses/$pkgname/RUST-STDLIB-REUSED-UI-COPYRIGHT.html.gz" || return 1
 fi
 if [[ "${MY_LOCAL_PACKAGE:-0}" == 1 && -n "${MY_LOCAL_NOTICE_DIR:-}" ]]; then
     python3 packaging/local_notice_store.py \
         --stage-root "$pkgdir" --notice-root "$pkgdir/usr/share/licenses/$pkgname" \
         --external "$MY_LOCAL_NOTICE_DIR" --package "$pkgname" \
         --exclude-root "$srcdir" --exclude-root "$HOME/.tmp" --exclude-root "$PWD/.tmp" || return 1
 fi
}
