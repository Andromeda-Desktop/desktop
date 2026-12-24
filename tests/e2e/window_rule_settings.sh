#!/usr/bin/env bash
# One app's window rule from Settings (org.andromeda.Compositor1.Apps SetWindowRule, WindowRules). Fails when:
#   - the next window of the app does not open floating on the workspace that was set,
#   - WindowRules misses the rule, or a rule in config.toml with the file and line it stands at,
#   - a setting that does not exist or is out of range is taken,
#   - WindowRulesChanged does not follow a change,
#   - setting nothing leaves the rule behind, or config.toml changed.
# Writes the bus replies to $OUT (default ./artifacts/window-rule-settings).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/window-rule-settings}
source "$(dirname "$0")/lib.sh"
boot_headless 1
fail() {
  echo "FAIL: $*" >&2
  tail -n 20 "$OUT/andromeda.log" >&2
  exit 1
}
APPS=(org.andromeda.Compositor1 /org/andromeda/Compositor1/Apps org.andromeda.Compositor1.Apps)
bus() { DBUS_SESSION_BUS_ADDRESS=$BUS_ADDRESS busctl --user call "${APPS[@]}" "$@"; }
rules() { bus WindowRules | tee -a "$OUT/rules.txt"; }
window() { run "$ANDROMEDA" windows --json | jq -r --arg key "$1" '.[] | select(.app_id == "rule-foot") | .[$key]'; }
# The position of the workspace the window is on.
place() { run "$ANDROMEDA" workspaces --json | jq -r --arg id "$(window workspace)" '.[] | select(.id == $id) | .index'; }

printf '\n[output.HEADLESS-1]\nworkspaces = 3\n\n[[window_rule]]\nmatch.app_id = "^mpv$"\ndefault_pinned = true\nshadow = false\n' \
  >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
line=$(grep -n '^\[\[window_rule' "$RUNTIME/andromeda.toml" | cut -d: -f1)
cp "$RUNTIME/andromeda.toml" "$OUT/config.before.toml"
DBUS_SESSION_BUS_ADDRESS=$BUS_ADDRESS busctl --user monitor --match "type='signal',member='WindowRulesChanged'" \
  > "$OUT/signals.txt" 2>&1 &
poll_for 5 grep -q '^Monitoring' "$OUT/signals.txt" || fail "the bus monitor did not start"

bus SetWindowRule 'sa{sv}' rule-foot 4 workspace u 2 floating b true width u 640 height u 480 > /dev/null
[[ $(rules) == *'"mpv"'*"andromeda.toml\" $line"*'"rule-foot"'* ]] || fail "WindowRules: $(rules)"
poll_for 5 grep -q 'default_floating' "$RUNTIME/settings.toml" || fail "settings.toml has no rule"
poll_for 5 grep -q WindowRulesChanged "$OUT/signals.txt" || fail "no WindowRulesChanged"

spawn foot --config=/dev/null --app-id=rule-foot sleep 60
opened() { [[ -n $(window id) ]]; }
poll_for 5 opened || fail "the window never opened"
run "$ANDROMEDA" windows --json > "$OUT/windows.json"
[[ $(place) == 2 && $(window floating) == true ]] || fail "the window opened on workspace $(place), floating $(window floating)"
for bad in 'workspace u 65' 'opacity d 2' 'colour s red' 'width s wide'; do
  # shellcheck disable=SC2086 # a setting is three words
  ! bus SetWindowRule 'sa{sv}' rule-foot 1 $bad > /dev/null 2>&1 || fail "took $bad"
done
[[ $(rules) == *'"workspace" i 2'* ]] || fail "a refused setting changed the rule: $(rules)"

bus SetWindowRule 'sa{sv}' rule-foot 0 > /dev/null
[[ $(rules) != *rule-foot* ]] || fail "setting nothing left the rule: $(rules)"
cmp -s "$RUNTIME/andromeda.toml" "$OUT/config.before.toml" || fail "config.toml changed"
echo "PASS: an app's window rule is set, listed beside the user's own, followed by its next window, and removed; artifacts: $OUT"
