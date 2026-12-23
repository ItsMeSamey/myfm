# Maintainer: ItsMeSamey
pkgname=itsmesamey.myfm
conflicts=('myfm')
pkgver=0.1.0
pkgrel=17
pkgdesc='Lightweight Linux file manager with Rust filesystem backend and Qt interface'
arch=('x86_64')
url='https://github.com/ItsMeSamey/myfm'
license=('MIT')
depends=('qt6-base' 'qt6-svg' 'libmtp' 'libarchive' 'glibc' 'libgcc' 'libstdc++' 'coreutils' 'util-linux' 'glib2' 'xdg-utils' 'udisks2' 'systemd' 'xz' 'gzip' 'bzip2' 'zstd' 'hicolor-icon-theme')
makedepends=('rust' 'gcc' 'make' 'binutils' 'pkgconf')
checkdepends=('python')
optdepends=('breeze-icons: KDE Breeze MIME and folder icons' 'ffmpeg: video thumbnails' 'poppler: PDF thumbnails' 'itsmesamey.myterm: default terminal integration' 'polkit: optional native administrator deletion authorization')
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
 for t in ui_icon_theme ui_chrome_scale ui_sidebar_narrow core deletion_access icons devices device_actions archive search search_session usage usage_session usage_delete rename rename_record batch batch_undo progress progress_dirs undo undo_copy trash trash_browse trash_state undo_trash mtp_uri mtp_protocol mtp_session ui_layout ui_archive ui_mtp_mock ui_interactions ui_dialog_size ui_usage_tabs ui_usage_navigation ui_clipboard ui_model ui_model_mixed model_navigation ui_session_writes ui_hidden ui_trash ui_trash_activation ui_places; do python "tests/$t.py"; done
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
}
