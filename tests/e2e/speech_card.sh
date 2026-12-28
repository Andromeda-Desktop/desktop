#!/usr/bin/env bash
# Reading aloud on a bar with live things, and its rows in Settings. Fails when:
#   - the card does not name the sentence that is read, or a live place repeats it,
#   - the card does not show under the clock of the Andromeda bar, or over the Windows taskbar, beside their live places,
#   - its close button does not stop the reading, or the sentence shows while the screen is shared,
#   - `settings-open read-aloud` does not open the Accessibility page, or `text-in-pictures` the apps and tools.
# Pictures go to $OUT (default ./artifacts/speech-card).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/speech-card}
source "$(dirname "$0")/lib.sh"
export ROOT POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml
printf '\n[weather]\nenabled = false\n' >> "$CONFIG"
cp "$CONFIG" "$RUNTIME/base.toml"

export CALLS=$OUT/speech-calls.log
rm -f "$CALLS"
BEFORE_NOCTALIA='
  python3 "'"$ROOT"'/tests/e2e/mock_speech.py" "$CALLS" 2> "$OUT/mock.log" &
  poll_for 5 busctl --user status org.andromeda.Speech1 > /dev/null 2>&1 || { echo "FAIL: no mock" >&2; cat "$OUT/mock.log" >&2; exit 1; }
'

READS='
  fail() { echo "FAIL: $*" >&2; msg live-activity >&2; msg live-places >&2; cat "$CALLS" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  is() { [[ $(msg live-activity) == "$1" ]]; }
  reads() { # NAME BOX: the card shows in the box, and is gone once it is stopped
    grim -g "$2" "$OUT/$1-before.png"
    printf "The first sentence. The second one." | wl-copy --primary
    msg read-aloud > /dev/null
    poll_for 10 is "Reading aloud|The first sentence.||close" || fail "the card does not say what is read"
    msg live-places | grep -q "Reading" && fail "a live place repeats the card"
    sleep 1; settle_shell; grim -g "$2" "$OUT/$1.png"
    python3 - "$OUT/$1-before.png" "$OUT/$1.png" <<PY || fail "the card does not show ($1)"
import sys
from PIL import Image, ImageChops
before, after = (Image.open(path).convert("L") for path in sys.argv[1:])
box = ImageChops.difference(before, after).point(lambda v: 255 if v > 12 else 0).getbbox()
scale = before.width / 640
print("changed", box)
# The card with its row of controls is about 440 wide and over 100 high.
sys.exit(0 if box and (box[2] - box[0]) / scale > 300 and (box[3] - box[1]) / scale > 80 else 1)
PY
    msg live-activity-action primary > /dev/null
    poll_for 5 is none || fail "the close button does not stop it"
    grep -qx Stop "$CALLS" || fail "the service was not told to stop"
    rm "$CALLS"
  }
'

with_noctalia "$READS"'
  reads andromeda "320,0 640x240"
  current() { msg settings-open "$1" > /dev/null; sleep 1.5; settle_shell; grim "$OUT/settings-$1.png"; }
  current wifi # the first page opened paints its sidebar in another state
  "$POINTER" 1280 720 move 760 500 pause 100 > /dev/null # off the sidebar, whose rows light up under it
  current accessibility
  poll_for 5 grep -qx Models "$CALLS" || fail "the page does not ask for the voices"
  # The voices and languages stand at its end.
  down=(); for _ in {1..40}; do down+=(notch 1); done
  "$POINTER" 1280 720 move 760 500 pause 200 "${down[@]}" pause 200 > /dev/null
  sleep 1; settle_shell; grim "$OUT/settings-voices.png"
  current wifi
  current read-aloud
  current apps-tools
  current text-in-pictures
'
# The sidebar of an old page name is that of the page it stands on now. Glass rounds a colour step differently each time.
for page in accessibility read-aloud apps-tools text-in-pictures; do
  magick "$OUT/settings-$page.png" -crop 232x600+68+40 +repage "$OUT/sidebar-$page.png"
done
same_sidebar() { magick compare -metric AE -fuzz 1% "$OUT/sidebar-$1.png" "$OUT/sidebar-$2.png" null: 2> /dev/null; }
same_sidebar read-aloud accessibility || { echo "FAIL: read-aloud opens another page" >&2; exit 1; }
same_sidebar text-in-pictures apps-tools || { echo "FAIL: text-in-pictures opens another page" >&2; exit 1; }
! same_sidebar accessibility apps-tools || { echo "FAIL: Settings does not change its page" >&2; exit 1; }

cp "$RUNTIME/base.toml" "$CONFIG"
cat >> "$CONFIG" <<'CONFIG_END'

[bar.default]
position = "bottom"
islands = false
start = ["live_places"]
center = ["start", "search_pill", "task_view", "windows_taskbar"]
thickness = 48
margin_ends = 0
margin_edge = 0
padding = 12
padding_end = 0
widget_spacing = 4
end = ["tray", "group:status", "windows_clock", "notifications", "show_desktop"]
[[bar.default.capsule_group]]
id = "status"
members = ["status_network", "status_volume", "status_battery"]
fill = "#00000000"
radius = 12
hover_as_one = false

[dock]
enabled = false
CONFIG_END
with_noctalia "$READS"'
  reads windows "640,480 640x240" # by a full-width bar the card stands at the trailing edge

  # Someone else sees the screen (this client holds a capture session, as a screen share does): what is read stays out.
  printf "The first sentence. The second one." | wl-copy --primary
  msg read-aloud > /dev/null
  poll_for 10 is "Reading aloud|The first sentence.||close" || fail "it does not read a second time"
  "$ROOT/compositor/build-debug/tests/capture-client" > "$OUT/capture.log" 2>&1 &
  capture=$!
  poll_for 10 is "Reading aloud|||close" || fail "a screen share shows what is read"
  kill "$capture"
  poll_for 10 is "Reading aloud|The first sentence.||close" || fail "the sentence does not come back after the share"
'
echo "PASS: reading aloud keeps its card beside live things; artifacts: $OUT"
