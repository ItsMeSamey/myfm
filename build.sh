#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
cargo build --locked --offline --release -p myfm-core -p myfm-ui
mkdir -p build
cd build
qmake6 ../myfm.pro
make -j"$(nproc)"
