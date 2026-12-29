#!/usr/bin/bash
# Owned actual nested MyWM physical-equivalent direct ABI product QA.
set -euo pipefail
(( $# == 5 )) || { echo "Usage: $0 empty-owned-dir exact-myfm-with-qa-plugin exact-mywm weston-prefix exact-client-library" >&2;exit 2; }
D=$(cd "$(dirname "$0")" && pwd);R=$(realpath "$1");GUI=$(realpath "$2");WM=$(realpath "$3");WESTON=$(realpath "$4");LIB=$(realpath "$5")
[[ -d "$R" && $(stat -c %a "$R") == 700 && $(stat -c %u "$R") == "$EUID" && -z $(ls -A "$R") ]] || exit 2
PLUGIN="$(dirname "$GUI")/libmyfm_gui.so";test -x "$GUI" && test -f "$PLUGIN" && test -x "$WM" && test -x "$WESTON/bin/weston"
for product in "$GUI" "$PLUGIN" "$LIB";do readelf -d "$product" | grep -F '[libmysync.so.1]' >/dev/null;done
header="$(dirname "$(dirname "$LIB")")/include/mysync.h";test -f "$header"
mkdir -m700 "$R/staged" "$R/runtime"
c++ -std=c++20 -O1 -fPIC -I"$(dirname "$header")" -shared -Wl,-soname,libmysync.so.1 "$D/fixtures/linked_listing_native_api.cpp" $(pkg-config --cflags --libs Qt6Core) -o "$R/staged/libmysync.so.1"
G=$(sha256sum "$GUI"|cut -d' ' -f1);P=$(sha256sum "$PLUGIN"|cut -d' ' -f1);W=$(sha256sum "$WM"|cut -d' ' -f1);N=$(sha256sum "$R/staged/libmysync.so.1"|cut -d' ' -f1)
# Legacy helper binary paths, if present, are non-executable in the private
# mount. The actual product has no subprocess/CLI fallback at all.
blocked=();for p in /usr/bin/centeral-folders /usr/bin/centeral-passwords;do [[ ! -e "$p" ]] || blocked+=(--ro-bind /dev/null "$p");done
exec bwrap --unshare-all --die-with-parent --new-session --clearenv --cap-drop ALL --ro-bind /usr /usr "${blocked[@]}" --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64  --dir /etc --ro-bind /etc/fonts /etc/fonts --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group --ro-bind /etc/nsswitch.conf /etc/nsswitch.conf --ro-bind /etc/machine-id /etc/machine-id  --proc /proc --dev /dev --tmpfs /dev/shm --tmpfs /run --tmpfs /tmp --dir /inputs --dir /inputs/myfm --dir /inputs/native --ro-bind "$GUI" /inputs/myfm/myfm --ro-bind "$PLUGIN" /inputs/myfm/libmyfm_gui.so  --ro-bind "$WM" /inputs/mywm --ro-bind "$R/staged/libmysync.so.1" /inputs/native/libmysync.so.1 --ro-bind "$WESTON" /weston --ro-bind "$D" /tests --bind "$R/runtime" /fixture  --setenv HOME /fixture --setenv PATH /usr/bin --setenv LC_ALL C.UTF-8 --setenv PYTHONDONTWRITEBYTECODE 1  --setenv MYFM_BROAD_GUI_SHA "$G" --setenv MYFM_BROAD_PLUGIN_SHA "$P" --setenv MYFM_BROAD_WM_SHA "$W" --setenv MYFM_BROAD_LIB_SHA "$N"  --setenv MYFM_BROAD_PARENT_PID "$(readlink /proc/self/ns/pid)" --setenv MYFM_BROAD_PARENT_MNT "$(readlink /proc/self/ns/mnt)" --setenv MYFM_BROAD_PARENT_NET "$(readlink /proc/self/ns/net)"  --chdir /fixture /usr/bin/python3 -B /tests/native_broad_device_gui.py
