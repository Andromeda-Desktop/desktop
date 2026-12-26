#!/usr/bin/env bash
# X11 and Proton games get every pixel of a scaled display, and every other X11 window stays as large as it was
# (compositor/src/xwayland/xwayland.cpp, noteGameWindow). The display is 1280x720 at scale 2. Fails when:
#   - a fullscreen or borderless game gets fewer pixels than the display has, or one that creates and maps its window in
#     one go does not open fullscreen,
#   - an ordinary X11 window sees another size before a game runs, or changes its size when one does,
#   - a menu of an ordinary window ends up outside the display.
# Needs a renderer (GPU or /dev/udmabuf) and Xwayland. Logs and a picture go to $OUT (default ./artifacts/game-resolution).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/game-resolution}
source "$(dirname "$0")/lib.sh"
CLIENT=$ROOT/compositor/build-debug/tests/xwayland-size-client
command -v Xwayland > /dev/null || { echo "SKIP: no Xwayland"; exit 77; }
boot_headless 1
export XDG_RUNTIME_DIR=$RUNTIME WAYLAND_DISPLAY=wayland-0 ANDROMEDA_SOCKET=$RUNTIME/andromeda-wayland-0.sock
fail() { echo "FAIL: $*"; tail -n +1 "$OUT"/*.txt; "$ANDROMEDA" windows --json; exit 1; }
cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'
[animation]
enabled = false
[layout]
mode = "floating"
[output.HEADLESS-1]
scale = 2.0
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
DISPLAY=$(sed -n 's/.*Xwayland listening on DISPLAY=\(:[0-9]*\).*/\1/p' "$OUT/andromeda.log" | tail -n 1)
[[ -n $DISPLAY ]] || fail "no X11 display"
export DISPLAY

last() { sed -n "s/^$2 //p" "$OUT/$1.txt" | tail -n 1; }
is() { [[ $(last "$1" "$2") == "$3" ]]; }
expect() { poll_for 5 is "$1" "$2" "$3" || fail "$4: $2 is $(last "$1" "$2"), not $3"; }
size() { "$ANDROMEDA" windows --json | jq -r --arg id "$1" '.[] | select(.app_id == $id) | "\(.w)x\(.h)"'; }

# Without a game an X11 program sees the display at the size of its interface, as always.
"$CLIENT" notes 20 20 240 160 > "$OUT/notes.txt" 2>&1 &
expect notes screen 640x360 "before any game"
poll_for 5 test -n "$(size notes)" || true
notes=$(size notes)
[[ $notes == 240x160 ]] || fail "the ordinary window opened at $notes"

# The game finds the real resolution and gets all of it.
"$CLIENT" steam_app_42 0 0 640 360 fullscreen > "$OUT/game.txt" 2>&1 &
game=$!
expect game window 1280x720 "a fullscreen game"
expect notes screen 1280x720 "while a game runs"
[[ $(size notes) == "$notes" ]] || fail "the ordinary window went from $notes to $(size notes)"
kill "$game"

# A borderless game takes the size of the screen it sees instead of asking for fullscreen.
"$CLIENT" steam_app_43 0 0 1280 720 > "$OUT/borderless.txt" 2>&1 &
game=$!
opened() { [[ -n $(size steam_app_43) ]]; }
poll_for 5 opened || fail "the borderless game did not open"
"$ANDROMEDA" settle
read -r w h < <(size steam_app_43 | tr x ' ')
((w <= 640 && h <= 360)) || fail "the borderless game is ${w}x$h on a display of 640x360"
kill "$game"

# A menu at the far corner of the larger X screen still opens on the display.
POPUP=560,300,120,80 "$CLIENT" editor 380 180 240 160 > "$OUT/editor.txt" 2>&1 &
opened() { [[ -n $(size editor) ]]; }
poll_for 5 opened || fail "the second ordinary window did not open"
"$ANDROMEDA" settle
sleep 0.5
grim "$OUT/menu.png"
python3 - "$OUT/menu.png" <<'PY' || fail "the menu is cut off by the end of the display"
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
red = [(i % image.width, i // image.width) for i, p in enumerate(image.getdata()) if p[0] > 200 and p[1] < 60 and p[2] < 60]
xs, ys = [p[0] for p in red], [p[1] for p in red]
size = (max(xs) - min(xs) + 1, max(ys) - min(ys) + 1) if red else (0, 0)
print("menu", size)
sys.exit(0 if size[0] >= 236 and size[1] >= 156 else 1)
PY
echo "PASS: $OUT"
