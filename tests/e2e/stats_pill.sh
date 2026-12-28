#!/usr/bin/env bash
# The computer's numbers in the bar (docs/design/rulebook/08-layout.md, "Stats"), in the Andromeda, Windows and macOS
# layouts. Fails when:
#   - the numbers do not show, or show in another order than the setting says, or more than three show,
#   - the clock is not in the middle beside the narrower pill,
#   - a press does not open the card, or the card lacks the processor or the memory,
#   - the stats go on reading while the displays are off or the session is locked,
#   - on the taskbar the stats and the live places do not share the places left of Start.
# Pictures of each layout in light and dark go to $OUT (default ./artifacts/stats-pill).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/stats-pill}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
export CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$CONFIG"
cp "$CONFIG" "$RUNTIME/base.toml"

HELPERS='
  fail() { echo "FAIL: $*" >&2; msg stats >&2; msg stats-card >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  says() { msg stats | grep -qE "$1"; }
  expect() { poll_for 15 says "$1" || fail "$2: wanted $1, got $(msg stats)"; }
  panel_is() { [[ $(msg panel-state) == "$1" ]]; }
  at() { "$POINTER" 1280 720 move "$@" > /dev/null; }
  picture() { at 640 500; sleep 1; settle_shell; grim -g "$2" "$OUT/$1.png"; }
  both() { # NAME BOX: in dark and in light
    msg theme-mode-set dark > /dev/null; picture "$1-dark" "$2"
    msg theme-mode-set light > /dev/null; picture "$1-light" "$2"
    msg theme-mode-set dark > /dev/null; settle_shell
  }
  card() { # X Y: the press that opens the card
    at "$1" "$2" pause 200 click 272
    poll_for 5 panel_is stats || fail "the press does not open the card: $(msg panel-state)"
    rows() { msg stats-card | grep -qE "^Processor\|[0-9]+" && msg stats-card | grep -qE "^Memory\|[0-9]+ GB"; }
    poll_for 10 rows || fail "the card lacks a row"
  }
  gone() { panel_is none; }
  load="[0-9]+%"; memory="[0-9]+[GM]"; celsius="-?[0-9]+°"
'

# The Andromeda bar. A machine without a temperature sensor shows two numbers.
cat >> "$CONFIG" <<'CONFIG_END'

[weather]
enabled = false
CONFIG_END
with_noctalia "$HELPERS"'
  expect "^$load\|$memory(\|$celsius)?$" "the numbers of a new bar"
  picture first "320,0 640x48"
  python3 - "$OUT/first.png" <<PY || fail "the pill does not end 8 from the clock"
import sys
from PIL import Image
# The clock is 560 to 720 with a gap of 8 on each side, where the wallpaper shows, darker than the pills beside it.
image = Image.open(sys.argv[1]).convert("RGB")
scale = image.width / 640
places = (548, 556, 564, 716, 724, 732)
pill, before, clock, clock_end, after, next_pill = [sum(image.getpixel((int((x - 320) * scale), int(24 * scale)))) for x in places]
print("brightness at", places, pill, before, clock, clock_end, after, next_pill)
sys.exit(0 if min(pill, clock) - before > 25 and min(clock_end, next_pill) - after > 25 else 1)
PY
  both andromeda "0,0 1280x60"
  # The end of the pill is 8 before the clock.
  card 530 24
  both andromeda-card "0,0 1280x420"
  at 100 600 click 272
  poll_for 5 gone || fail "a press beside the card does not close it"
  at 530 24 pause 200 click 273
  sleep 1; settle_shell; grim -g "0,0 1280x420" "$OUT/andromeda-menu.png"
'

# Another choice: its order, and never more than three.
printf '\n[widget.stats]\nvalues = ["network", "memory", "cpu", "cpu", "gpu", "nonsense"]\n' >> "$CONFIG"
with_noctalia "$HELPERS"'
  expect "^[0-9.]+[KMG]\|$memory\|$load$" "the values in the order of the setting"
  both choice "320,0 640x48"
  # Nothing is read while nobody can see it.
  msg dpms-off > /dev/null; expect "^paused$" "the stats with the displays off"
  msg dpms-on > /dev/null; expect "\|$load$" "the stats with the displays on again"
'

layout() { cp "$RUNTIME/base.toml" "$CONFIG"; cat >> "$CONFIG"; }
layout <<'CONFIG_END'

[bar.default]
position = "bottom"
islands = false
start = ["stats", "live_places"]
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
[weather]
enabled = false
CONFIG_END
# Two places of 160 at 1280 px: the stats from 12, one live place from 180.
with_noctalia "$HELPERS"'
  expect "^$load\|$memory" "the numbers on the taskbar"
  [[ $(msg live-places | wc -l) == 1 ]] || fail "the live places do not leave one to the stats: $(msg live-places)"
  both windows "0,660 1280x60"
  card 90 696
  both windows-card "0,300 1280x420"
'

layout <<'CONFIG_END'

[bar.default]
position = "top"
islands = false
start = ["brand", "macos_app"]
center = []
end = ["stats", "live_capsules", "group:status", "macos_clock", "notifications"]
thickness = 32
margin_ends = 0
margin_edge = 0
padding = 12
padding_end = 16
widget_spacing = 16
[[bar.default.capsule_group]]
id = "status"
members = ["status_network", "status_volume", "status_battery"]
fill = "#00000000"
radius = 8
hover_as_one = false

[weather]
enabled = false
CONFIG_END
with_noctalia "$HELPERS"'
  expect "^$load\|$memory" "the numbers in the menu bar"
  both macos "0,0 1280x44"
  msg panel-open stats > /dev/null
  poll_for 5 panel_is stats || fail "the card does not open by its name"
  both macos-card "0,0 1280x420"
  msg session lock > /dev/null; expect "^paused$" "the stats while locked"
'
echo "PASS; artifacts: $OUT"
