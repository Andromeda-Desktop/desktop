#!/usr/bin/env bash
# Cross-builds release Rust binaries for arm64 macOS into /var/tmp/andromeda-macos-cargo/aarch64-apple-darwin/release.
#   tools/macos/cargo.sh --manifest-path <Cargo.toml> [cargo build args...]
set -euo pipefail
cross=$HOME/.cache/andromeda-mac/cross.ini
[ -f "$cross" ] || "$(dirname "$0")/deps.py"
sdk=$(sed -n "s/^cpp = .*'-isysroot', '\([^']*\)'.*/\1/p" "$cross")
export MACOSX_DEPLOYMENT_TARGET=26.0 SDKROOT=$sdk
export CARGO_TARGET_AARCH64_APPLE_DARWIN_LINKER=clang CC_aarch64_apple_darwin=clang CFLAGS_aarch64_apple_darwin="-isysroot $sdk"
export CARGO_TARGET_AARCH64_APPLE_DARWIN_RUSTFLAGS="-C link-arg=-target -C link-arg=arm64-apple-macos26 -C link-arg=-isysroot -C link-arg=$sdk -C link-arg=-fuse-ld=lld"
exec cargo build -q --release --locked --target aarch64-apple-darwin --target-dir /var/tmp/andromeda-macos-cargo "$@"
