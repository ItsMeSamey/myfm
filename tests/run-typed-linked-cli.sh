#!/usr/bin/bash
set -euo pipefail
if (( $# != 3 )); then echo "Usage: $0 exact-myfm exact-myfm-core empty-owned-artifact-dir" >&2;exit 2;fi
here=$(cd "$(dirname "$0")"&&pwd); gui=$(realpath "$1"); core=$(realpath "$2"); work=$(realpath "$3")
for f in "$gui" "$core" "$here/fixtures/linked_typed_cli_peer.py";do test -x "$f";done
[[ -d "$work" && $(stat -c %a "$work") == 700 && $(stat -c %u "$work") == "$(id -u)" && -z $(ls -A "$work") ]]
# Actual normal CLI binary and core, fixed production helper path bound only
# inside this private fixture. No live Provider endpoint, user home or network.
exec bwrap --unshare-all --new-session --die-with-parent --clearenv --cap-drop ALL \
 --tmpfs / --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --proc /proc --dev /dev --tmpfs /run --tmpfs /tmp \
 --dir /etc --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group --ro-bind /etc/nsswitch.conf /etc/nsswitch.conf \
 --dir /install --dir /install/build --dir /install/target --dir /install/target/release \
 --ro-bind "$gui" /install/build/myfm --ro-bind "$(dirname "$gui")/libmyfm_gui.so" /install/build/libmyfm_gui.so --ro-bind "$core" /install/target/release/myfm-core \
 --ro-bind "$here/fixtures/linked_typed_cli_peer.py" /usr/bin/centeral-folders --dir /code --ro-bind "$here/linked_typed_cli.py" /code/test.py --bind "$work" /fixture \
 --setenv PATH /usr/bin --setenv HOME /fixture --setenv LC_ALL C.UTF-8 --chdir /fixture -- /usr/bin/bash -c '
 set -eu;test "$(ip -o link show|wc -l)" = 1;test -z "$(ip route show default)";test -z "$(ip -6 route show default)";
 exec /usr/bin/python3 -B /code/test.py /install/build/myfm /fixture'
