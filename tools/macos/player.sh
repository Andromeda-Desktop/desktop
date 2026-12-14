#!/usr/bin/env bash
# Builds "Andromeda Player.app" for arm64 macOS: the Darwin andromeda-player target, staged by tools/stage-macos.py
# with the LGPL media stack of deps.py --media, then an ad-hoc signature. Out: $OUT (default /var/tmp/andromeda-macos).
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${OUT:-/var/tmp/andromeda-macos}
deps=$HOME/.cache/andromeda-mac/deps
cross=$HOME/.cache/andromeda-mac/cross.ini
[ -e "$deps/lib/libmpv.2.dylib" ] || tools/macos/deps.py --media

[ -d apps/player/build-macos ] || meson setup apps/player/build-macos apps/player --cross-file "$cross" --buildtype=release
tools/build.sh ninja -C apps/player/build-macos andromeda-player

app="$out/Andromeda Player.app"
mkdir -p "$out"
rm -rf "$app"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp apps/player/build-macos/andromeda-player "$work/"
llvm-strip -S "$work/andromeda-player"
python3 tools/stage-macos.py "$work/andromeda-player" "$deps" "$deps/share/licenses/Inventory.json" "$out"

# Signs every Mach-O in the bundle; install-name changes broke their old signatures. A Mac has codesign.
if command -v rcodesign > /dev/null; then
  rcodesign sign "$app" 2>&1 | grep -c 'signing Mach-O' | sed 's/^/player.sh: signed Mach-O files: /'
else
  codesign --force --deep --sign - "$app"
fi
echo "player.sh: $app ($(du -sh "$app" | cut -f1))"
