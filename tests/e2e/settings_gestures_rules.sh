#!/usr/bin/env bash
# Settings > Keyboard and mouse > Gestures, and Settings > Windows > Apps with their own rules. Fails when:
#   - a gesture's menu does not write its choice, or splitting it does not give each way its own action,
#   - the sheet of an app does not write its rule, or the app's next window does not follow it,
#   - "Remove these rules" leaves the rule, or a rule written by hand changed.
# Writes pictures of both sections and the sheet in light and dark to $OUT (default ./artifacts/settings-gestures-rules).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-gestures-rules}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
export E2E_DIR
source "$E2E_DIR/lib.sh"
boot_headless 1
cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'

[output.HEADLESS-1]
workspaces = 3
[[window_rule]]
match.app_id = "^mpv$"
default_floating = true
default_position = { x = 24, y = 24, anchor = "bottom_right" }
[[window_rule]]
match.app_id = "^org\\.example\\."
match.title = "^Preferences$"
default_floating = true
shadow = false
CONFIG
run "$ANDROMEDA" msg config-reload > /dev/null
cp "$RUNTIME/andromeda.toml" "$OUT/config.before.toml"

# The accessibility bus of a11y_launcher_tree.sh: controls are pressed by name. A headless desktop has no touchpad.
# shellcheck disable=SC2016 # the shell in with_noctalia expands it
BEFORE_NOCTALIA='
  export ANDROMEDA_SETTINGS_TEST_TOUCHPAD=1
  dbus-daemon --config-file=/usr/share/defaults/at-spi2/accessibility.conf --nofork --print-address=3 \
    3> "$RUNTIME/a11y-address" > "$OUT/at-spi.log" 2>&1 &
  poll_for 5 test -s "$RUNTIME/a11y-address" || true
  python3 -I "$E2E_DIR/a11y_bus_mock.py" "$(head -n1 "$RUNTIME/a11y-address")" >> "$OUT/at-spi.log" 2>&1 &
  poll_for 5 gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress > /dev/null 2>&1 || true
' with_noctalia '
  wait_for "the shell did not publish its tree" eval "grep -q \"accessibility tree published\" \"$OUT/noctalia.log\""
  press() { python3 -I "$E2E_DIR/a11y_press.py" "$1" "$OUT/tree.txt"; settle_shell; }
  saved() { grep -qF -- "$1" "$RUNTIME/settings.toml" 2> /dev/null; }
  gone() { ! saved "$1"; }
  apps() { busctl --user call org.andromeda.Compositor1 /org/andromeda/Compositor1/Apps org.andromeda.Compositor1.Apps "$@" > /dev/null; }
  page() { "$NOCTALIA" msg settings-open "$1" > /dev/null; settle_shell; }

  apps SetWindowRule "sa{sv}" org.andromeda.Files 1 workspace u 2
  apps SetWindowRule "sa{sv}" foot 4 floating b true pinned b true width u 640 height u 400
  "$NOCTALIA" msg settings-open windows > /dev/null
  wait_for "Settings did not open" eval "\"$ANDROMEDA\" windows --json | grep -q dev.andromeda.Settings"
  "$ANDROMEDA" msg window-toggle-maximize > /dev/null
  settle_shell
  for mode in light dark; do
    "$NOCTALIA" msg theme-mode-set "$mode" > /dev/null
    page place:mouse/settings.gestures.title
    stable_grim "$OUT/gestures-$mode.png"
    page place:windows/settings.window-rules.title
    stable_grim "$OUT/rules-$mode.png"
    page window-rule:foot
    stable_grim "$OUT/sheet-$mode.png"
    press "Done"
  done

  page place:mouse/settings.gestures.title
  press "4 fingers sideways"
  stable_grim "$OUT/gesture-menu.png"
  press "Volume"
  wait_for "Volume was not saved" saved "shell:volume-up"
  press "4 fingers pinch"
  press "Pinch and spread on their own"
  wait_for "the pinch has no actions of its own" saved "overview-toggle"
  press "4 fingers pinch, spread"
  press "Show desktop"
  wait_for "the spread kept its action" saved "workspace-toggle-show-desktop"
  stable_grim "$OUT/gestures-chosen.png"
  press "4 fingers pinch, spread"
  "$NOCTALIA" msg theme-mode-set light > /dev/null # a change from outside rebuilds the page; the open menu stays
  stable_grim "$OUT/menu-kept.png"
  press "One thing for both ways"
  wait_for "the actions of the ways stayed" gone "workspace-toggle-show-desktop"

  page window-rule:rule-foot
  press "Always floats"
  wait_for "Always floats was not saved" saved "rule-foot"
  press "Its own size"
  wait_for "the size was not saved" saved "width = 800"
  stable_grim "$OUT/sheet-own-size.png"
  press "Done"
  "$NOCTALIA" msg settings-close > /dev/null
  foot --config=/dev/null --app-id=rule-foot sleep 600 > "$OUT/foot.log" 2>&1 &
  floats() { "$ANDROMEDA" windows --json | jq -e ".[] | select(.app_id == \"rule-foot\") | .floating and .w == 800 and .h == 600" > /dev/null; }
  poll_for 5 floats || { echo "FAIL: the next window does not follow the rule: $("$ANDROMEDA" windows --json)" >&2; exit 1; }
  page window-rule:rule-foot
  press "Remove these rules"
  wait_for "the rule stayed" gone "rule-foot"
'
cmp -s "$RUNTIME/andromeda.toml" "$OUT/config.before.toml" || { echo "FAIL: config.toml changed" >&2; exit 1; }
echo "PASS: gestures and app rules are changed from Settings; artifacts: $OUT"
