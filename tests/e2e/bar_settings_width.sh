#!/usr/bin/env bash
# Settings > System bar in windows of every width, in each desktop layout. Fails when:
#   - the drawing of the bar cuts off a part's name, an item, its "×" or a "+" at the window's edge,
#   - an item dragged to another part does not land there, with the parts beside each other or one under the other.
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

  # The Mac bar holds nothing in the middle: Launcher goes there from the right.
  page 900
  drag 620 310 333 246
  wait_for "an item dragged to the middle, beside its part, did not land there" holds center launcher_button
  layout macos
  page 440
  drag 175 434 220 308
  wait_for "an item dragged to the middle, over its part, did not land there" holds center launcher_button
  stable_grim "$OUT/dragged.png"
'
echo "PASS; pictures: $OUT"
