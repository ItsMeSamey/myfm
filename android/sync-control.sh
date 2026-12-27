#!/bin/sh
set -eu
cd "$(dirname "$0")"
rev=dfe3decf5deb0754bb96a56ea9ac94664cfcee83
dir=control-sdk
if [ ! -d "$dir/.git" ]; then
    git clone --no-checkout --filter=blob:none https://github.com/SmallThingz/control.git "$dir"
    git -C "$dir" sparse-checkout set android/android-mcp-provider
fi
git -C "$dir" checkout --detach "$rev"
