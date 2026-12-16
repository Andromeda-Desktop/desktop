#!/usr/bin/env bash
# Both the shipped Mod+N and a saved pre-fix binding open and close the same panel as the bell.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-shortcut}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1

# Use the shipped binding, not a copy of its action. The remaining test config
# stays private and avoids starting services from the full shipped config.
export SHIPPED_N
SHIPPED_N=$(grep -m1 '^"Mod+N"[[:space:]]*=' "$ROOT/compositor/examples/config.toml")
[[ "$SHIPPED_N" == *"shell:panel-toggle notification-center"* ]]
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'CONFIG'

[bar.default]
position = "top"
islands = false
start = []
center = ["notifications"]
end = []
thickness = 40
margin_ends = 0
margin_edge = 0

[dock]
enabled = false
CONFIG

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  panel_is() { [[ $("$NOCTALIA" msg panel-state) == "$1" ]]; }
  press_bind() { "$POINTER" 1280 720 mod logo tap 49 mod none > /dev/null; } # evdev KEY_N
  for binding in "$SHIPPED_N" "\"Mod+N\" = { action = \"shell:panel-toggle notifications\", repeat = false }"; do
    printf "[general]\nautostart = []\n\n[keybinds]\n%s\n" "$binding" > "$RUNTIME/andromeda.toml"
    "$ANDROMEDA" msg config-reload > /dev/null
    press_bind
    poll_for 5 panel_is notification-center || fail "did not open with $binding"
    press_bind
    poll_for 5 panel_is none || fail "did not close with $binding"
  done
  "$ANDROMEDA" settle > /dev/null
  "$POINTER" 1280 720 move 640 20 click 272 > /dev/null
  poll_for 5 panel_is notification-center || fail "the notification bell did not open the panel"
  echo PASS
'
