#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
cargo build --offline --release
mkdir -p build
cd build
qmake6 ../myfm.pro
make -j"$(nproc)"
