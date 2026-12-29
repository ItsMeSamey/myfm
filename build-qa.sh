#!/bin/bash
# Explicit uninstalled qualification binaries. Never use these for packaging.
set -euo pipefail
cd "$(dirname "$0")"
if [[ -z ${SMALLTHINGZ_UI:-} ]]; then SMALLTHINGZ_UI=$(python3 scripts/stage_ui.py);export SMALLTHINGZ_UI;fi
# The Qt-facing static model has no fixture code and can reuse the actual
# release artifact. The worker's opt-in QA feature is a separate profile.
cargo build --locked --offline --release -p myfm-ui
cargo build --locked --offline --profile qa -p myfm-core --features native-qa
mkdir -p build/qa
(cd build/qa; qmake6 ../../myfm.pro CONFIG+=myfm_native_qa; make -j"${MYFM_BUILD_JOBS:-1}"; ln -f ../../target/qa/myfm myfm)
