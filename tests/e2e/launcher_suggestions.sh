#!/usr/bin/env bash
# The empty search field, end to end: Down lists a pinned setting, the command used last and the last search; Up brings
# the last search back; with usage tracking off, Down lists only the pin. Shots (suggestions, recalled, off) and
# noctalia.log go to $OUT (default ./artifacts/launcher-suggestions).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-suggestions}
source "$(dirname "$0")/lib.sh"
boot_headless 1

with_noctalia '
  WAIT_S=5
  state=$HOME/.local/state/andromeda/shell
  conf=$state/overrides.toml
  wtype -s 3600000 &
  open_search() { "$NOCTALIA" msg panel-open launcher "$1" > /dev/null; settle_shell; }
  close() { "$NOCTALIA" msg panel-close > /dev/null; settle_shell; }
  height() { "$ANDROMEDA" layers --json | jq "[.. | objects | select(.namespace? == \"andromeda-panel\" and .mapped == true) | .height] | max // 0"; }
  dark() { [[ -f $conf ]] && grep -q "^mode = \"dark\"" "$conf"; }
  light() { ! dark; }

  # Nothing used yet: Down leaves the bare field.
  open_search ""
  wtype -k Down; settle_shell
  [[ ! -s $state/past_searches.json ]] || ! grep -q "[a-z]" "$state/past_searches.json" || { echo "searches kept before any" >&2; exit 1; }
  close

  open_search "dark mode on"
  wtype -k Return
  wait_for "\"dark mode on\" did not turn it on" dark
  wait_for "the search was not kept" grep -q "dark mode on" "$state/past_searches.json"
  close
  open_search magnification
  wtype -M ctrl -k period -m ctrl
  wait_for "Ctrl+. did not pin the setting" eval "grep -q \"^favorites = .*Settings:\" \"$conf\""
  close

  # The pin leads: Enter on the first row turns Magnification off.
  open_search ""
  wtype -k Down; settle_shell; grim "$OUT/suggestions.png"
  wtype -k Return
  wait_for "the pin is not the first suggestion" grep -q "^magnification = false" "$conf"
  close

  # Up brings the last search back.
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  wait_for "the theme did not go back to light" light
  open_search ""
  wtype -k Up; settle_shell; grim "$OUT/recalled.png"
  wtype -k Return
  wait_for "Up did not bring the last search back" dark
  close

  # Usage tracking off: no searches, only the pin.
  open_search "remember what i open"
  wtype -k Return
  wait_for "Remember What I Open did not turn off" grep -q "^track_usage = false" "$conf"
  close
  open_search ""
  wtype -k Up; wtype -k Return; settle_shell
  wtype -k Down; settle_shell; grim "$OUT/off.png"
  wtype -k Return
  wait_for "the pin is not listed without usage tracking" eval "! grep -q \"^magnification = false\" \"$conf\""
'
echo "PASS; artifacts: $OUT"
