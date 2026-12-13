#!/usr/bin/env bash
# The same private dylib closure as the app, without modifying the build or signing a distribution bundle.
set -euo pipefail
cd "$(dirname "$0")/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
app="$tmp/Header Test.app"
bin="$app/Contents/MacOS/cocoa_window_controls_test"
mkdir -p "$(dirname "$bin")"
cp "$1" "$bin"
tools/macos/bundle-libdesk.sh "$app" "" "$bin"
cp -R libdesk-ui/assets "$app/Contents/Resources/"
for file in "$app"/Contents/Frameworks/*.dylib "$bin"; do
  codesign --force --sign - "$file"
done
"$bin" "$tmp/state.json"
