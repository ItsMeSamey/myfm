#!/bin/sh
set -eu
cd "$(dirname "$0")"
bin="$1/toolchains/llvm/prebuilt/linux-x86_64/bin"
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$bin/aarch64-linux-android28-clang"
export RUSTFLAGS="-C link-arg=-Wl,-z,max-page-size=16384"
cargo build --locked --release --target aarch64-linux-android
install -Dm755 target/aarch64-linux-android/release/libmyfm_android.so ../app/build/rust/arm64-v8a/libmyfm_android.so
