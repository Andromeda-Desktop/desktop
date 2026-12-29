#!/usr/bin/env bash
# Clicks the Activity window's button with label TEXT (the Nth match, from 0) through the pointer client. A button
# below the window's bottom edge is scrolled into view first with the wheel over its own column.
# Usage: activity_click.sh TEXT [N]. Needs NOCTALIA, ANDROMEDA and POINTER; positions come from `msg activity-dump`.
set -euo pipefail
source "$(dirname "$0")/wait.sh"
target() {
  jq -r --arg t "$1" --argjson n "$2" '[.buttons[]? | select(.text == $t)][$n] // empty | "\(.x | floor) \(.y | floor)"' \
    <<< "$("$NOCTALIA" msg activity-dump)"
}
read -r wx wy wh < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.app_id == "dev.andromeda.Activity") | "\(.x) \(.y) \(.h)"')
shown() { pos=$(target "$1" "$2"); [[ -n $pos ]]; }
poll_for 5 shown "$1" "${2:-0}" || { echo "FAIL: no button \"$1\" in the Activity window" >&2; exit 1; }
read -r bx by <<< "$pos"
# The inspector keeps a row of buttons over its lower end: what lies there is not free to click.
free=$((wh * 3 / 4))
if (( by > free )); then
  "$POINTER" 1280 720 move $((wx + bx)) $((wy + wh / 2)) axis vertical $((by - wh / 2)) axis-stop vertical > /dev/null
  # At its end the column stretches and springs back: the button's place counts once two reads 100 ms apart agree.
  button_at_rest() {
    local first
    first=$(target "$1" "$2")
    sleep 0.1
    pos=$(target "$1" "$2")
    [[ $pos == "$first" ]] && read -r bx by <<< "$pos" && (( by <= free ))
  }
  poll_for 3 button_at_rest "$1" "${2:-0}" || true
fi
"$POINTER" 1280 720 move $((wx + bx)) $((wy + by)) click 272 > /dev/null
