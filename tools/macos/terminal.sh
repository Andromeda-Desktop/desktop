#!/usr/bin/env bash
# Cross-builds "Andromeda Terminal.app" for arm64 macOS on Linux: terminal, ptyd, agentd, the agent hook, the dylibs they load,
# the data files, and an ad-hoc signature. Out: $OUT (default /var/tmp/andromeda-macos).
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
out=${OUT:-/var/tmp/andromeda-macos}
cross=$HOME/.cache/andromeda-mac/cross.ini
[ -f "$cross" ] || tools/macos/deps.py
ghostty_lib=$root/andromeda-term/libghostty-vt/prefix-macos/lib

tools/build-libghostty.sh macos
[ -d apps/terminal/build-macos ] || meson setup apps/terminal/build-macos apps/terminal --cross-file "$cross" -Dplatform=macos --buildtype=release
tools/build.sh ninja -C apps/terminal/build-macos andromeda-terminal

for crate in ptyd agentd term-hook; do
  GHOSTTY_VT_PREFIX=${ghostty_lib%/lib} tools/macos/cargo.sh --manifest-path apps/terminal/$crate/Cargo.toml
done
tools/macos/cargo.sh --manifest-path system/Cargo.toml -p andromeda-app-updater

app="$out/Andromeda Terminal.app"
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Frameworks" "$app/Contents/Resources"
macos=$app/Contents/MacOS
res=$app/Contents/Resources
cp apps/terminal/build-macos/andromeda-terminal "$macos/"
cp /var/tmp/andromeda-macos-cargo/aarch64-apple-darwin/release/andromeda-{ptyd,agentd,term-hook,app-updater} "$macos/"

tools/macos/bundle-libdesk.sh "$app" "$ghostty_lib" "$macos/andromeda-terminal" "$macos/andromeda-ptyd" "$macos/andromeda-agentd"

tools/macos/notices.py "$app/Contents"
cp licenses/libghostty-vt.txt "$res/licenses/"
cp apps/terminal/agentd/LICENSE "$res/licenses/claude-code-acp.txt"
CARGO_BUILD_TARGET=aarch64-apple-darwin tools/rust-notices.py "$res/licenses/rust-crates.txt" \
  apps/terminal/{ptyd,agentd,term-hook}/Cargo.toml system/crates/andromeda-app-updater/Cargo.toml

mkdir -p "$res/assets" "$res/terminfo"
rsync -a --exclude '*-wallpaper.png' andromeda-ui/assets/ "$res/assets/"
cp -r andromeda-term/data/shell-integration "$res/"
cp -r andromeda-ui/themes "$res/"
tic -x -o "$res/terminfo" apps/terminal/data/andromeda.terminfo
# macOS ncurses looks entries up under the hex name of their first letter.
# tic on a Mac writes them so already.
shopt -s nullglob
for dir in "$res/terminfo"/?; do mv "$dir" "$res/terminfo/$(printf '%x' "'${dir##*/}")"; done
shopt -u nullglob
mkdir -p "$res/translations/terminal"
cp apps/terminal/translations/*.json "$res/translations/terminal/"
tools/macos/icns.py apps/terminal/data/icons/dev.andromeda.Terminal.svg "$res/AppIcon.icns"

# A bundle version is at most three numbers: drop the .rN build suffix.
version=$(tools/unit-version.sh terminal)
version=${version%%.r*}
cat > "$app/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>org.andromeda.Terminal</string>
  <key>CFBundleName</key><string>Andromeda Terminal</string>
  <key>CFBundleExecutable</key><string>andromeda-terminal</string>
  <key>CFBundleIconFile</key><string>AppIcon</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$version</string>
  <key>CFBundleVersion</key><string>$version</string>
  <key>LSMinimumSystemVersion</key><string>26.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSPrincipalClass</key><string>NSApplication</string>
</dict>
</plist>
EOF

llvm-strip -S "$macos/andromeda-terminal"
tools/macos/sign.sh "$app"
echo "terminal.sh: $app ($(du -sh "$app" | cut -f1))"
