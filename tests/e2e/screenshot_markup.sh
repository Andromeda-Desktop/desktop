#!/usr/bin/env bash
# A screenshot goes to the mark-up window and comes back. Fails when:
#   - `screenshot-annotate` opens no window for the picture,
#   - another program than the shell may hand it a picture,
#   - Done (Ctrl+S) saves no picture of the screen's size, or Copy (Ctrl+C) saves one,
#   - the picture is delivered without its marks after the window died, or cannot be opened again from the notification,
#   - a picture is not saved as it was taken when the window cannot open.
# Writes markup.log, window.png and the saved pictures to $OUT (default ./artifacts/screenshot-markup).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/screenshot-markup}
source "$(dirname "$0")/lib.sh"
MARKUP=${MARKUP:-$ROOT/apps/markup/build/andromeda-markup}
export MARKUP
boot_headless 1
rm -rf "$OUT/pictures"

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  export PICTURES=$OUT/pictures
  mkdir -p "$PICTURES"
  saved() { find "$PICTURES" -name "*.png" | wc -l; }
  has() { [[ $(saved) -eq $1 ]]; }
  export -f saved has
  start() {
    "$MARKUP" --service >> "$OUT/markup.log" 2>&1 &
    APP=$!
    poll_for 10 gdbus introspect --session -d dev.andromeda.Markup -o /dev/andromeda/Markup > /dev/null 2>&1 \
      || fail "the mark-up app does not start"
  }
  window() {
    poll_for 10 grep -q "window first frame" "$OUT/markup.log" || fail "no mark-up window"
    sleep 1 # real time: the picture is drawn on a thread of its own
  }
  open() {
    : > "$OUT/markup.log"
    start
    [[ $("$NOCTALIA" msg screenshot-annotate --save-to-file --copy-to-clipboard --directory "$PICTURES") == ok ]] \
      || fail "no picture taken"
    window
  }

  open
  # A stranger is refused before the picture is looked at. busctl sends a file that it was started with.
  bash -c "LISTEN_PID=\$\$ LISTEN_FDS=1 exec busctl --user call dev.andromeda.Markup /dev/andromeda/Markup \
    dev.andromeda.Markup1 Edit huua{sv} 3 1 1 0" 3< "$OUT/markup.log" > "$OUT/stranger.txt" 2>&1 \
    && fail "a stranger may hand over a picture"
  grep -qi "access denied" "$OUT/stranger.txt" || fail "refused for another reason: $(cat "$OUT/stranger.txt")"
  grim "$OUT/window.png"
  wtype -M ctrl -k s -m ctrl
  poll_for 10 has 1 || fail "Done saved no picture"

  open
  wtype -M ctrl -k c -m ctrl
  sleep 2 # real time: nothing may come
  has 1 || fail "Copy saved a picture"

  # The window dies: something may have been hidden in its picture, so the plain one goes nowhere.
  open
  wl-copy untouched
  kill -KILL "$APP"
  sleep 2 # real time: nothing may come
  has 1 || fail "a picture was saved without its marks"
  [[ $(wl-paste) == untouched ]] || fail "a picture was copied without its marks"
  # It is not lost: the notification opens it again.
  : > "$OUT/markup.log"
  start
  [[ $("$NOCTALIA" msg notification-invoke-latest reopen) == ok ]] || fail "no way back to the picture"
  window
  wtype -M ctrl -k s -m ctrl
  poll_for 10 has 2 || fail "the picture that was opened again was not saved"

  # The app is gone and this bus starts none.
  "$NOCTALIA" msg screenshot-annotate --save-to-file --directory "$PICTURES" > /dev/null
  poll_for 10 has 3 || fail "the picture was lost with the window"
'
for picture in "$OUT"/pictures/*.png; do
  [[ $(magick identify -format '%wx%h' "$picture") == 1280x720 ]] || { echo "FAIL: $picture is not the screen"; exit 1; }
done
echo "PASS; artifacts: $OUT"
