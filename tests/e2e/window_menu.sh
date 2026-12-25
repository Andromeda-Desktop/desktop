#!/usr/bin/env bash
# The menu of a window, on a right-click of its title bar. Fails when:
#   - the shell opens no menu at the click, or Escape does not close it and give the window its focus back,
#   - "Keep on top" does not pin the window,
#   - "Open on workspace 2" under "Always for" writes no rule, or the app's next window opens elsewhere,
#   - a second click on the same row leaves the rule,
#   - "Open in this place" puts the app's next window anywhere but where this one is.
# Writes a picture of the menu in light and dark to $OUT (default ./artifacts/window-menu).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/window-menu}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
export E2E_DIR
source "$E2E_DIR/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'

[output.HEADLESS-1]
workspaces = 3
[appearance.title_bar]
mode = "forced"
[[window_rule]]
match.title = "^First$"
default_floating = true
default_floating_size_px = { width = 700, height = 420 }
default_position = { x = 200, y = 160, anchor = "top_left" }
CONFIG
run "$ANDROMEDA" msg config-reload > /dev/null

with_noctalia '
  wtype -s 3600000 &
  field() { "$ANDROMEDA" windows --json | jq -r --arg title "$1" --arg key "$2" ".[] | select(.title == \$title) | .[\$key]"; }
  is() { [[ $(field "$1" "$2") == "$3" ]]; }
  open_window() {
    foot --config=/dev/null --app-id=menu-foot --title="$1" --override=locked-title=yes sleep 600 > "$OUT/$1.log" 2>&1 &
    wait_for "$1 did not take focus" is "$1" active true
    settle_shell
  }
  menu_shown() { "$ANDROMEDA" layers --json | grep -q "andromeda-window-menu"; }
  menu_gone() { ! menu_shown; }
  open_menu() {
    local x=$(($(field First x) + 120)) y=$(($(field First y) - 12))
    stable_grim -g "$x,$((y + 40)) 160x100" "$OUT/before.png"
    drawn() { grim -g "$1" "$OUT/now.png"; ! cmp -s "$OUT/before.png" "$OUT/now.png"; }
    "$POINTER" 1280 720 move "$x" "$y" click 273
    wait_for "no menu at the title bar" menu_shown
    # Its layer comes before the menu itself, and a key in between goes to the window.
    wait_for "the menu did not draw" drawn "$x,$((y + 40)) 160x100"
    settle_shell
  }
  # From the end of the menu: the pointer may already rest on its first row.
  keys() { local key; for key in "$@"; do wtype -k "$key"; done; }
  rule() { cat "$RUNTIME/settings.toml" 2> /dev/null || true; }
  open_window First
  for mode in light dark; do
    "$NOCTALIA" msg theme-mode-set "$mode" > /dev/null
    settle_shell
    open_menu
    stable_grim "$OUT/menu-$mode.png"
    keys Escape
    wait_for "Escape left the menu open" menu_gone
    wait_for "the window did not get its focus back" is First active true
  done

  open_menu
  keys Up Up Up Up Return
  wait_for "Keep on top did not pin the window" is First pinned true
  open_menu
  keys Up Up Up Up Return
  wait_for "a second Keep on top did not let go" is First pinned false

  "$ANDROMEDA" msg window-move-to-workspace:2 > /dev/null
  wait_for "the window lost focus on workspace 2" is First active true
  settle_shell
  always() { open_menu; keys Up Up Right; stable_grim "$OUT/always-$1.png"; keys Return; wait_for "the menu stayed" menu_gone; }
  always on
  set_rule() { rule | grep -q "default_workspace = 2"; }
  wait_for "no rule for workspace 2" set_rule
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  open_window Second
  [[ $(field Second workspace) == "$(field First workspace)" ]] || { echo "FAIL: the next window opened on $(field Second workspace)" >&2; exit 1; }
  "$ANDROMEDA" msg "window-focus:$(field First id)" > /dev/null
  settle_shell
  always off
  no_rule() { ! rule | grep -q window_rule; }
  wait_for "a second click left the rule: $(rule)" no_rule

  open_menu
  keys Up Up Right Down Down Return
  place_rule() { rule | grep -q "default_position"; }
  wait_for "no rule for the place" place_rule
  open_window Third
  at() { echo "$(field "$1" x),$(field "$1" y)"; }
  [[ $(at Third) == "$(at First)" ]] || { echo "FAIL: the next window opened at $(at Third), not at $(at First)" >&2; exit 1; }
'
echo "PASS: a title bar's menu opens, acts on its window and keeps a rule for its app; artifacts: $OUT"
