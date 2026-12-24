#!/usr/bin/env bash
# Install the standard-library attribution from the actual build compiler,
# never re-use an older compiler's notice bundle.
set -euo pipefail
dest=${1:?license-directory-required}
mkdir -p "$dest"
sysroot=$(rustc --print sysroot)
for notice in "$sysroot/share/doc/rust/COPYRIGHT-library.html" \
              /usr/share/doc/rust/html/COPYRIGHT-library.html \
              /usr/share/licenses/rust/COPYRIGHT-library.html; do
    if [[ -s "$notice" ]]; then
        gzip -n -9 -c "$notice" > "$dest/RUST-STDLIB-COPYRIGHT.html.gz"
        exit 0
    fi
done
echo 'Complete Rust standard library copyright catalog missing for the build toolchain' >&2
exit 1
