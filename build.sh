#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
SMALLTHINGZ_UI=$(python3 scripts/stage_ui.py)
export SMALLTHINGZ_UI
cargo build --locked --offline --release -p myfm-core -p myfm-ui
mkdir -p build
cd build
qmake6 ../myfm.pro
make -j"$(nproc)"

# Development entry is the same Rust executable, not a worker shim.
ln -f ../target/release/myfm myfm
