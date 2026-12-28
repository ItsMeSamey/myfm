#!/usr/bin/bash
# Compile and exercise only the actual linked read worker and generated owner
# block; no product install or real account/device. Exact synthetic helper is
# the only centeral-folders visible in private mount/PID/network namespaces.
set -euo pipefail
(( $# == 2 )) || { echo "Usage: $0 empty-owned-output-dir private-etc-prefix" >&2;exit 2; }
source=$(realpath "$(dirname "$0")/..");out=$(realpath "$1");etc=$(realpath "$2")
[[ -d "$out" && $(stat -c %a "$out") == 700 && $(stat -c %u "$out") == "$(id -u)" && -z $(ls -A "$out") ]]
python3 -B - "$source" "$out" <<'PY'
from pathlib import Path
import sys
source,out=map(Path,sys.argv[1:]);s=(source/'ui/devices_ui.inc').read_text()
a=s.index('struct DeviceListingRequest{');b=s.index('\nvoid activateDevice',a)
(out/'generated-scheduler.inc').write_text(s[a:b])
PY
c++ -std=c++20 -O1 -fPIC -I"$source/ui" $(pkg-config --cflags Qt6Core) -c "$source/ui/linked_devices.cpp" -o "$out/linked-devices.o"
for n in linked_listing_read linked_listing_scheduler;do
 c++ -std=c++20 -O1 -fPIC -I"$source/ui" -I"$out" "$source/tests/$n.cpp" "$out/linked-devices.o" $(pkg-config --cflags --libs Qt6Core Qt6Concurrent) -o "$out/$n"
 mkdir -m700 "$out/$n-runtime"
 bwrap --unshare-all --cap-drop ALL --die-with-parent --new-session --clearenv --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib /lib64 --dir /etc \
 --ro-bind "$etc/passwd" /etc/passwd --ro-bind "$etc/group" /etc/group --ro-bind "$etc/nsswitch.conf" /etc/nsswitch.conf --ro-bind "$etc/machine-id" /etc/machine-id \
 --proc /proc --dev /dev --tmpfs /run --tmpfs /tmp --dir /inputs --ro-bind "$out/$n" /inputs/fixture --ro-bind "$source/tests/fixtures/linked_listing_retirement_peer.py" /usr/bin/centeral-folders --bind "$out/$n-runtime" /fixture --chdir /fixture --setenv HOME /fixture --setenv PATH /usr/bin --setenv LC_ALL C.UTF-8 /inputs/fixture
done
