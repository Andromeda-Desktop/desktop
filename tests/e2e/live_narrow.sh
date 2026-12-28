#!/usr/bin/env bash
# A taskbar with no room for a live place (docs/design/rulebook/08-layout.md, "Narrow bars") shows one symbol that opens
# the card of everything live. Fails when:
#   - a running thing floats over the windows in place of the symbol,
#   - Start moves when it starts, or the press on the symbol does not open the card with its row.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/live-narrow}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
printf '\n[output.HEADLESS-1]\nmode = "1024x720@60"\nscale = 1\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
is_narrow() { run "$ANDROMEDA" outputs --json | jq -e ".[0].usable_area.width == 1024" > /dev/null; }
WAIT_S=5 wait_for "the output did not take 1024 px" is_narrow
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'CONFIG'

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
[weather]
enabled = false
CONFIG

with_noctalia '
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-places; echo "card:"; "$NOCTALIA" msg live-card; exit 1; }
  bar_reserved() {
    area=$("$ANDROMEDA" outputs --json | jq -r ".[0].usable_area.height // empty" 2> /dev/null || true)
    [[ -n $area && $area -lt 720 ]]
  }
  WAIT_S=10 wait_for "the bottom bar reserved no row" bar_reserved
  start_cell="68,$((area + 4)) 40x40"
  settle_shell
  stable_grim -g "$start_cell" "$OUT/start-idle.png"
  stable_grim -g "560,$((area - 110)) 464x100" "$OUT/above-idle.png"
  stable_grim "$OUT/idle.png"

  notify-send -p -t 0 -a Backup -h boolean:x-andromeda-resident:true -A resume=Resume Photos "81 left" > "$OUT/a.txt" &
  shows() { [[ $("$NOCTALIA" msg live-places) == "Photos|81 left|player-play" ]]; }
  poll_for 5 shows || fail "the symbol is not about the job"
  quiet_above() { stable_grim -g "560,$((area - 110)) 464x100" "$OUT/above.png"; cmp -s "$OUT/above-idle.png" "$OUT/above.png"; }
  poll_for 25 quiet_above || fail "the job floats over the windows"
  stable_grim -g "$start_cell" "$OUT/start-busy.png"
  cmp -s "$OUT/start-idle.png" "$OUT/start-busy.png" || fail "Start moved"
  stable_grim "$OUT/job.png"

  "$POINTER" 1024 720 move 32 $(( (720 + area) / 2 )) click 272 > /dev/null
  row() { "$NOCTALIA" msg live-card | grep -qxF "Photos|81 left||player-play"; }
  poll_for 5 row || fail "the press on the symbol does not open the card with the job"
  settle_shell
  stable_grim "$OUT/card.png"
'
echo "ok live_narrow"
