# Maintainer: ItsMeSamey
pkgname=itsmesamey.myfm
conflicts=('myfm')
pkgver=0.1.0
pkgrel=23
pkgdesc='Lightweight Linux file manager with Rust filesystem backend and Qt interface'
arch=('x86_64')
url='https://github.com/ItsMeSamey/myfm'
license=('MIT')
depends=('qt6-base' 'qt6-svg' 'libmtp' 'libarchive' 'glibc' 'libgcc' 'libstdc++' 'coreutils' 'util-linux' 'glib2' 'xdg-utils' 'udisks2' 'systemd' 'xz' 'gzip' 'bzip2' 'zstd' 'hicolor-icon-theme')
makedepends=('rust' 'gcc' 'make' 'binutils' 'pkgconf')
checkdepends=('python')
optdepends=('breeze-icons: KDE Breeze MIME and folder icons' 'ffmpeg: video thumbnails' 'poppler: PDF thumbnails' 'itsmesamey.myterm: default terminal integration' 'polkit: optional native administrator deletion authorization' 'fuse3: optional archive drag streaming; must also be available when building')
options=('!debug' '!lto')
source=()
sha256sums=()
prepare(){ cd "$startdir"; cargo fetch --locked --offline; }
build(){ cd "$startdir"; cargo build --locked --offline --release; mkdir -p build; cd build; qmake6 ../myfm.pro; make; }
check(){
 cd "$startdir"; mkdir -p .tmp
 cargo test --locked --offline
 local sandbox; sandbox=$(mktemp -d "$startdir/.tmp/pkg-test.XXXXXX")
 # Never inherit host Wayland/GTK theme plugins in the offscreen checks.
 unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET QT_QPA_PLATFORMTHEME GDK_BACKEND QT_STYLE_OVERRIDE MYFM_TEST_PLATFORM
 export MYFM_TEST_TRASH_HOME_ONLY=1 XDG_CONFIG_HOME="$sandbox/config" XDG_STATE_HOME="$sandbox/state" XDG_DATA_HOME="$sandbox/data" XDG_CACHE_HOME="$sandbox/cache" QT_QPA_PLATFORM=offscreen
 for t in ui_icon_theme ui_surface_palette ui_chrome_scale ui_sidebar_narrow core deletion_access properties icons devices device_actions archive archive_clipboard archive_extract_here archive_export_identity search search_session open_with usage usage_session usage_delete rename ui_bulk_preview ui_read_worker rename_record fileops_regression ui_cut_clipboard batch batch_undo progress progress_dirs undo undo_copy trash trash_browse trash_clipboard trash_state undo_trash mtp_uri mtp_protocol mtp_session ui_layout ui_archive ui_archive_clipboard ui_archive_extract ui_mtp_mock ui_interactions ui_dialog_size ui_usage_tabs ui_usage_navigation ui_clipboard ui_model ui_model_mixed model_navigation ui_session_writes ui_hidden ui_trash ui_trash_activation ui_trash_clipboard ui_places; do python "tests/$t.py"; done
 # Optional true cross-process XDND gate uses an explicitly supplied
 # isolated Xvfb and existing libXtst; no new runtime/build dependency.
 if [[ -n "${MYFM_TEST_XVFB:-}" ]]; then MYFM_TEST_STREAM_GUI=0 MYFM_GUI="$startdir/build/myfm" python tests/native_external_drag.py; fi
 # Explicit opt-in only. Refuse the mount test if an isolated mount namespace
 # cannot be created using existing permissions; ordinary checks never mount.
 if [[ "${MYFM_TEST_STREAM_MOUNT:-0}" == 1 ]]; then
  MYFM_TEST_PARENT_MNT_NS="$(readlink /proc/self/ns/mnt)" MYFM_TEST_PARENT_PID_NS="$(readlink /proc/self/ns/pid)" unshare --user --map-root-user --mount --propagation private --pid --fork --kill-child -- python tests/archive_stream_mount.py
  if [[ "${MYFM_TEST_STREAM_GUI:-0}" == 1 && -n "${MYFM_TEST_XVFB:-}" ]]; then
   MYFM_TEST_PARENT_MNT_NS="$(readlink /proc/self/ns/mnt)" MYFM_TEST_PARENT_PID_NS="$(readlink /proc/self/ns/pid)" MYFM_GUI="$startdir/build/myfm" unshare --user --map-root-user --mount --propagation private --pid --fork --kill-child -- python tests/native_external_drag.py
  fi
 fi
 rm -rf -- "$sandbox"
}
package(){
 cd "$startdir"
 install -Dm755 build/myfm "$pkgdir/usr/bin/myfm"
 install -Dm755 target/release/myfm-core "$pkgdir/usr/lib/myfm/myfm-core"
 install -Dm644 packaging/myfm.desktop "$pkgdir/usr/share/applications/myfm.desktop"
 install -Dm644 packaging/myfm-usage.desktop "$pkgdir/usr/share/applications/myfm-usage.desktop"
 install -Dm644 packaging/myfm.svg "$pkgdir/usr/share/icons/hicolor/scalable/apps/myfm.svg"
 install -Dm644 packaging/myfm-usage.svg "$pkgdir/usr/share/icons/hicolor/scalable/apps/myfm-usage.svg"
 install -Dm644 LICENSE "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
 install -Dm644 THIRD_PARTY_LICENSES "$pkgdir/usr/share/licenses/$pkgname/THIRD_PARTY_LICENSES"
 # Include the exact build toolchain's full standard-library notices, not
 # a hand-selected subset. Compression avoids unnecessary installed size.
 local rust_notice
 for rust_notice in "$(rustc --print sysroot)/share/doc/rust/COPYRIGHT-library.html" \
                    /usr/share/doc/rust/html/COPYRIGHT-library.html \
                    /usr/share/licenses/rust/COPYRIGHT-library.html; do
   if [[ -f "$rust_notice" ]]; then
     gzip -n -9 -c "$rust_notice" > "$pkgdir/usr/share/licenses/$pkgname/RUST-STDLIB-COPYRIGHT.html.gz"
     break
   fi
 done
 if [[ ! -s "$pkgdir/usr/share/licenses/$pkgname/RUST-STDLIB-COPYRIGHT.html.gz" ]]; then
   echo "Rust standard library copyright notices not found for the build toolchain" >&2
   return 1
 fi
}
