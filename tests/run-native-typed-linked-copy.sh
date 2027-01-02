#!/usr/bin/bash
# Explicit owned runtime. Usage: script stage fixed GUI GUISHA CORE CORESHA WM WMSHA WESTON RUNTIME_PARENT NATIVE_PROVIDER PROVIDER_SHA
set -eu
D=$(cd "$(dirname "$0")"&&pwd); stage=${1:?}; expected=${2:?}; GUI=${3:?}; G=${4:?}; CORE=${5:?}; C=${6:?}; WM=${7:?}; W=${8:?}; WESTON=${9:?}; BASE=${10:?}; PROVIDER=${11:?}; N=${12:?}
[[ $# == 12 ]] || exit 2
case "$stage" in copy|revoke|cancel|partial|open|open-cancel|open-no-handler);; *)exit 2;;esac; case "$expected" in fixed);; *)exit 2;;esac
for path in "$GUI" "$CORE" "$WM" "$WESTON" "$BASE" "$PROVIDER"; do [[ "$path" == /* && "$(realpath -e "$path")" == "$path" ]] || exit 2; done
for sha in "$G" "$C" "$W" "$N";do [[ "$sha" =~ ^[0-9a-f]{64}$ ]] || exit 2; done
[[ -d "$BASE" && $(stat -c %u "$BASE") == "$EUID" && $(stat -c %a "$BASE") == 700 ]] || exit 2
printf '%s  %s\n' "$G" "$GUI" "$C" "$CORE" "$W" "$WM" "$N" "$PROVIDER" | sha256sum --strict -c --quiet
for f in "$WESTON/bin/weston" "$WESTON/lib/libweston-17/headless-backend.so" "$WESTON/lib/libweston-17/pixman-renderer.so" "$WESTON/lib/weston/kiosk-shell.so";do test -f "$f";sha256sum "$f";done
R=$(mktemp -d "$BASE/runtime-$stage-$expected.XXXXXXXX"); chmod 700 "$R"; printf '%s\n' "$R"
exec bwrap --unshare-all --new-session --die-with-parent --clearenv --cap-drop ALL \
 --tmpfs / --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --dev /dev --proc /proc --tmpfs /dev/shm --tmpfs /run --tmpfs /tmp --dir /etc \
 --ro-bind /etc/fonts /etc/fonts --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group --ro-bind /etc/nsswitch.conf /etc/nsswitch.conf --ro-bind /etc/machine-id /etc/machine-id \
 --dir /code --dir /code/native --ro-bind "$PROVIDER" /code/native/libmysync.so.1 \
 --ro-bind "$GUI" /code/myfm --ro-bind "$(dirname "$GUI")/libmyfm_gui.so" /code/libmyfm_gui.so --ro-bind "$D/qa_bundle.py" /code/qa_bundle.py --ro-bind "$CORE" /code/myfm-core --ro-bind "$WM" /code/mywm --ro-bind "$D/native_typed_linked_copy.py" /code/driver --ro-bind "$D" /code/tests --ro-bind "$WESTON" /weston --bind "$R" /f \
 --setenv HOME /f --setenv TMPDIR /f --setenv PATH /usr/bin --setenv LC_ALL C.UTF-8 --setenv XDG_CONFIG_HOME /f/config --setenv XDG_RUNTIME_DIR /f/run --setenv XDG_DATA_HOME /f/data \
 --setenv MYFM_UI_GUI /code/myfm --setenv MYFM_UI_CORE /code/myfm-core --setenv MYFM_UI_WM /code/mywm --setenv MYFM_UI_WESTON /weston --setenv MYFM_UI_TESTS /code/tests --setenv MYFM_UI_GUI_SHA "$G" --setenv MYFM_UI_CORE_SHA "$C" --setenv MYFM_UI_WM_SHA "$W" --setenv MYFM_UI_NATIVE_SHA "$N" \
 --setenv MYFM_UI_PARENT_PID "$(readlink /proc/self/ns/pid)" --setenv MYFM_UI_PARENT_MNT "$(readlink /proc/self/ns/mnt)" --setenv MYFM_UI_PARENT_NET "$(readlink /proc/self/ns/net)" \
 --chdir /f -- /usr/bin/bash -c 'set -eu;test "$(ip -o link show|wc -l)" = 1;test -z "$(ip route show default)";test -z "$(ip -6 route show default)";exec /usr/bin/python3 /code/driver "$@"' runner "$stage" "$expected"
