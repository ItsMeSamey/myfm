#!/usr/bin/bash
# Real isolated mount fixtures only. No access to actual user Trash/devices.
set -euo pipefail
if (( $# != 3 ));then echo 'Usage: private-empty-root exact-core exact-core-unit-test-ELF' >&2;exit 2;fi
work=$(realpath "$1");core=$(realpath "$2");testbin=$(realpath "$3")
[[ -d "$work" && $(stat -c %a "$work") == 700 && $(stat -c %u "$work") == "$(id -u)" && -z $(ls -A "$work") ]]
test -x "$core";test -x "$testbin"
script="$(dirname "$(readlink -f "$0")")/cross_mount_trash_move.py"
nested="$(dirname "$(readlink -f "$0")")/nested_cross_mount_trash_move.py"
mkdir -m700 "$work/private-tests" "$work/private-worker" "$work/private-bind-source" "$work/private-bind-dest"
base=(bwrap --unshare-all --cap-drop ALL --die-with-parent --new-session --clearenv --ro-bind /usr /usr
 --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --proc /proc --dev /dev --dir /case
 --setenv PATH /usr/bin --setenv HOME /fixture --setenv LC_ALL C.UTF-8
 --setenv MYFM_CROSS_VERIFY_SOURCE /fixture --setenv MYFM_CROSS_VERIFY_DEST /cross)
"${base[@]}" --tmpfs /cross --ro-bind "$testbin" /case/test --bind "$work/private-tests" /fixture /case/test trash::cross_mount_ --ignored --test-threads=1 --nocapture
"${base[@]}" --tmpfs /cross --ro-bind "$testbin" /case/test --bind "$work/private-tests" /fixture /case/test trash::nested_move::cross_tests --ignored --test-threads=1 --nocapture
for mode in tmpfs bind;do
 if [[ "$mode" = tmpfs ]];then mounts=(--tmpfs /cross --bind "$work/private-worker" /fixture)
 else mounts=(--bind "$work/private-bind-dest" /cross --bind "$work/private-bind-source" /fixture)
 fi
 "${base[@]}" "${mounts[@]}" --ro-bind "$script" /case/test.py --dir /inputs --ro-bind "$core" /inputs/core --setenv MYFM_CORE /inputs/core /usr/bin/python3 -B /case/test.py
 "${base[@]}" "${mounts[@]}" --ro-bind "$nested" /case/test.py --dir /inputs --ro-bind "$core" /inputs/core --setenv MYFM_CORE /inputs/core /usr/bin/python3 -B /case/test.py
done
