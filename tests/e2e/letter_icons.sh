#!/usr/bin/env bash
# The icon of an app that brings none (docs/design/rulebook/10-icons-cursors.md): a key with the first letter of its name,
# in the launcher, the dock and the bar. Fails when one of them shows something else, when two apps with one letter look
# the same, when an app that is not installed gets another letter in one place, or when an app that has an icon loses it.
# Shots go to $OUT (default ./artifacts/letter-icons).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/letter-icons}
source "$(dirname "$0")/lib.sh"
UNMAP=$ROOT/compositor/build-debug/tests/unmap-client
boot_headless 1
H=$RUNTIME/home
APPS=$H/.local/share/applications
mkdir -p "$APPS"
# TeXdoctk brings no Icon line, as its package does; the last one has an icon of its own.
entry() { printf '[Desktop Entry]\nType=Application\nName=%s\nExec=true\nCategories=Utility;\n%s\n' "$2" "${3:-}" > "$APPS/$1.desktop"; }
entry texdoctk TeXdoctk "MimeType=text/plain;"
entry tkinfo TkInfo
entry numbers 2048 "Icon=no-such-icon"
entry patro "नेपाली पात्रो"
entry painted Painted "Icon=$RUNTIME/painted.svg"
echo '<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><rect width="64" height="64" fill="#00ff00"/></svg>' \
  > "$RUNTIME/painted.svg"
cat >> "$H/.config/andromeda/shell/config.toml" <<'CONFIG'

[dock]
enabled = true
place = "edge"
hide = "never"
pinned = ["texdoctk", "tkinfo", "numbers", "patro", "painted"]
CONFIG
# shows SHOT COLOR WHY [TOP BOTTOM]: the middle color of a key is there, in more than a few pixels (between two rows).
cat > "$RUNTIME/shows.py" <<'PY'
import sys
from PIL import Image
shot, color = Image.open(sys.argv[1]).convert("RGB"), sys.argv[2]
if len(sys.argv) > 3:
    shot = shot.crop((0, int(sys.argv[3]), shot.width, int(sys.argv[4])))
want = [int(color[i:i + 2], 16) for i in (0, 2, 4)]
pixels = zip(*[iter(shot.tobytes())] * 3)
found = sum(1 for p in pixels if max(abs(a - b) for a, b in zip(p, want)) <= 14)
print(f"{sys.argv[1].rsplit('/', 1)[-1]}: {found} pixels of #{color}")
sys.exit(found < 25)
PY
export UNMAP
with_noctalia '
  fail() { echo "FAIL: $*"; exit 1; }
  shows() { python3 -I "$RUNTIME/shows.py" "$OUT/$1.png" "$2" "${@:4}" || fail "$3"; }
  pink=e5558a; green=3fae78; violet=9360e0; blue=5a5fe0; red=ee6a52
  wtype -s 3600000 &
  all() {
    shows "$1" "$pink" "$1: TeXdoctk has no pink key"
    shows "$1" "$green" "$1: TkInfo has no green key"
    shows "$1" "$violet" "$1: 2048 has no violet key"
    shows "$1" "$blue" "$1: the Nepali name has no blue key"
    shows "$1" 00ff00 "$1: an app lost its own icon"
  }
  settle_shell
  stable_grim "$OUT/dock.png"; all dock

  "$NOCTALIA" msg config-set dock.enabled false > /dev/null
  open_launcher TeXdoctk
  stable_grim "$OUT/list.png"; shows list "$pink" "the launcher list shows no key for TeXdoctk"
  open_launcher apps
  stable_grim "$OUT/grid.png"; all grid
  "$NOCTALIA" msg panel-close > /dev/null

  # A window of an app that is not installed: the last part of its id is its name. Both stand in the dock, and the bar
  # shows the one in front.
  windows() { [[ $("$ANDROMEDA" windows --json | jq length) -ge $1 ]]; }
  APP_ID=texdoctk FILL_COLOR=0xFF303030 "$UNMAP" "manual" 400 300 > /dev/null 2>&1 &
  wait_for "the first window did not open" windows 1
  APP_ID=org.example.Maps FILL_COLOR=0xFF505050 "$UNMAP" "streets" 400 300 > /dev/null 2>&1 &
  wait_for "the second window did not open" windows 2
  "$NOCTALIA" msg config-set dock.enabled true > /dev/null
  settle_shell
  stable_grim "$OUT/windows.png"
  shows windows "$red" "the dock shows no key for an app that is not installed" 620 720
  shows windows "$red" "the bar shows no key for the app in front" 0 48
  open_launcher manual
  stable_grim "$OUT/window.png"; shows window "$pink" "the launcher shows no key for a window" 0 600
'
echo "PASS; artifacts: $OUT"
