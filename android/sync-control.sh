#!/bin/sh
set -eu
cd "$(dirname "$0")"
rev=82ea42f37539bd5a4123df46f49461be7b721eec
dir=control-sdk
if [ ! -d "$dir/.git" ]; then
    git clone --no-checkout --filter=blob:none https://github.com/SmallThingz/control.git "$dir"
    git -C "$dir" sparse-checkout set android/android-mcp-provider
fi
git -C "$dir" checkout --detach "$rev"
