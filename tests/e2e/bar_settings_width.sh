#!/usr/bin/env bash
# Settings > System bar in windows of every width, in each desktop layout. Fails when:
#   - an item dragged to another part does not land there, with its items in three columns or in one,
#   - "×" does not take an item off, or "Undo" does not bring it back.
# The pictures show whether a part's name, an item or a "+" is cut off at the window's edge.
# Pictures go to $OUT (default ./artifacts/bar-settings-width).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/bar-settings-width}
source "$(dirname "$0")/lib.sh"
export DESK_LAYOUT_STRICT=1
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
cp "$RUNTIME/andromeda.toml" "$RUNTIME/base.toml"
measured_at_scale_1
printf '\n[weather]\nenabled = false\n[dock]\nenabled = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  win() { "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.Settings\" and .w > 0)][0] // empty"; }
  gone() { [[ -z $(win) ]]; }
  as_wide() { [[ $(win | jq .w) == "$1" ]]; }
  # The page in a new window this wide.
  page() {
    { cat "$RUNTIME/base.toml"; printf "\n[[window_rule]]\nmatch.app_id = \"^dev.andromeda.Settings$\"\ndefault_floating = true\ndefault_floating_size_px = { width = $1, height = 660 }\n"; } > "$RUNTIME/andromeda.toml"
    "$ANDROMEDA" msg config-reload > /dev/null
    msg settings-close > /dev/null
    wait_for "Settings did not close" gone
    msg settings-open bar:default > /dev/null
    wait_for "Settings is not $1 wide" as_wide "$1"
    settle_shell
  }
  layout() {
    applied() { [[ $(msg desktop-layout-set "$1") == ok ]]; }
    poll_for 10 applied "$1" || fail "the layout $1 did not apply"
    settle_shell
  }
  holds() { msg config-get "bar.default.$1" | grep -q "$2"; }
  # drag FROM TO: points of the window.
  drag() {
    local x y
    x=$(win | jq .x); y=$(win | jq .y)
    "$POINTER" 1280 720 move $((x + $1)) $((y + $2)) pause 200 press 272 pause 60 move $((x + $1)) $((y + $2 + 12)) \
      move $((x + $3)) $((y + $4 - 8)) move $((x + $3)) $((y + $4)) pause 200 release 272 pause 100 > /dev/null
  }
  for name in andromeda windows macos; do
    layout "$name"
    for width in 440 520 560 608 640 760 900; do
      page "$width"
      stable_grim "$OUT/$name-$width.png"
    done
  done

  # click X Y: a point of the window, with the pointer on it first, which brings an "×".
  click() {
    "$POINTER" 1280 720 move $(($(win | jq .x) + $1)) $(($(win | jq .y) + $2)) pause 400 press 272 pause 60 release 272 pause 100 > /dev/null
  }

  # The Mac bar holds nothing in the middle: Launcher goes there from the right.
  page 900
  drag 168 376 300 258
  wait_for "an item dragged to the middle, out of three columns, did not land there" holds center launcher_button
  settle_shell
  click 571 206
  without() { ! holds start macos_app; }
  wait_for "× did not take App Menus off the bar" without
  settle_shell
  stable_grim "$OUT/taken-off.png"
  click 186 430
  wait_for "Undo did not bring App Menus back" holds start macos_app
  layout macos
  page 440
  drag 161 536 200 292
  wait_for "an item dragged to the middle, out of one column, did not land there" holds center launcher_button
  stable_grim "$OUT/dragged.png"
'
echo "PASS; pictures: $OUT"
