#!/usr/bin/env bash
# Private Andromeda session: simulated seat keyboard, genuine session shell, and a fake service to select.
# Configure compositor bindir to build/subprojects/shell and enable test IPC, as for settings_shortcut.sh.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/activity-shortcut}
source "$(dirname "$0")/lib.sh"
if [[ -e $ROOT/compositor/build-debug/andromeda_data_dir.h ]] &&
  ! grep -Fq "\"$(dirname "$(realpath "$NOCTALIA")")\"" "$ROOT/compositor/build-debug/andromeda_data_dir.h"; then
  echo "SKIP: configure compositor bindir to the private shell build directory"
  exit 77
fi
boot_headless 1
cat >> "$RUNTIME/andromeda.toml" <<'TOML'
focus_on_activate = false
[layout]
mode = "scrolling"
[[window_rule]]
match.app_id = "^dev.andromeda.Activity$"
default_floating = false
[output.HEADLESS-1]
workspaces = 3
[keybinds]
"Ctrl+Shift+Escape" = { action = "shell:activity-open", repeat = false }
"Mod+I" = { action = "shell:settings-open", repeat = false }
TOML
run "$ANDROMEDA" msg config-reload > /dev/null

export ANDROMEDA_CGROUP_ROOT=$RUNTIME/cgroup
CG=$ANDROMEDA_CGROUP_ROOT/user.slice/user-1000.slice/user@1000.service/app.slice/opencode.service
mkdir -p "$CG" "$RUNTIME/home/.config/systemd/user"
printf "usage_usec 10000000\nuser_usec 1\nsystem_usec 1\n" > "$CG/cpu.stat"
printf "anon %d\n" $((480 * 1024 * 1024)) > "$CG/memory.stat"
: > "$RUNTIME/home/.config/systemd/user/opencode.service"
export MOCK_SYSTEMD=$ROOT/tests/e2e/mock_systemd1.py
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
: > "$OUT/mock-calls.txt"
BEFORE_NOCTALIA='
  python3 "$MOCK_SYSTEMD" "$OUT/mock-calls.txt" > "$OUT/mock.log" 2>&1 &
  poll_for 5 grep -q ready "$OUT/mock.log"
'

with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" windows --json >&2; "$ANDROMEDA" workspaces --json >&2; exit 1; }
  app() { "$ANDROMEDA" windows --json | jq -c --arg app "$1" "[.[] | select(.app_id == \$app)]"; }
  activity() { app dev.andromeda.Activity; }
  settings() { app dev.andromeda.Settings; }
  workspace() { "$ANDROMEDA" workspaces --json | jq -er ".[] | select(.active) | .id"; }
  activities_on() {
    activity | jq -e --arg id "$id" --arg ws "$1" \
      "length == 1 and .[0].id == \$id and .[0].workspace == \$ws and (.[0].floating | not)" > /dev/null
  }
  active() { activity | jq -e "length == 1 and .[0].visible and .[0].active" > /dev/null; }
  hidden() { [[ $(workspace) != "$1" ]] && activities_on "$1" && activity | jq -e ".[0].visible | not" > /dev/null; }
  button() {
    "$NOCTALIA" msg activity-dump | jq -e --arg label "$1" "any(.buttons[]?; .text == \$label)" > /dev/null
  }
  activity_shortcut() {
    "$ANDROMEDA" seat-key-test press 29
    "$ANDROMEDA" seat-key-test press 42
    "$ANDROMEDA" seat-key-test tap 1
    "$ANDROMEDA" seat-key-test release 42
    "$ANDROMEDA" seat-key-test release 29
    settle_shell
    settle_shell
  }
  settings_shortcut() {
    "$ANDROMEDA" seat-key-test press 125
    "$ANDROMEDA" seat-key-test tap 23
    "$ANDROMEDA" seat-key-test release 125
    settle_shell
    settle_shell
  }

  "$NOCTALIA" msg settings-open about > /dev/null
  settings_mapped() { settings | jq -e "length == 1 and .[0].visible" > /dev/null; }
  poll_for 5 settings_mapped || fail "Settings did not map"
  sid=$(settings | jq -er ".[0].id | select(length > 0)")
  "$NOCTALIA" msg activity-open opencode.service > /dev/null
  poll_for 5 active || fail "Activity did not open"
  poll_for 8 button "Stop…" || fail "fixture service is not inspected"
  id=$(activity | jq -er ".[0].id | select(length > 0)")
  ws1=$(workspace)
  activities_on "$ws1" || fail "Activity fixture must start tiled"
  "$ANDROMEDA" msg workspace-next > /dev/null
  settle_shell
  ws2=$(workspace)
  hidden "$ws1" || fail "Activity was not hidden"

  "$NOCTALIA" msg activity-open > /dev/null
  "$ANDROMEDA" msg shell:activity-open > /dev/null
  "$POINTER" 1280 720 keyboard-only mod control+shift tap 1 mod none > /dev/null
  settle_shell
  settle_shell
  hidden "$ws1" && [[ $(workspace) == "$ws2" ]] || fail "IPC or a virtual keyboard moved Activity"

  events="$RUNTIME/activity-workspaces.jsonl"
  "$ANDROMEDA" subscribe workspaces > "$events" &
  observer=$!
  poll_for 5 test -s "$events" || fail "no workspace events"
  activity_shortcut
  poll_for 5 active && activities_on "$ws2" || fail "Ctrl+Shift+Esc did not summon the same Activity"
  poll_for 5 button "Stop…" || fail "Activity lost its inspected row"
  settings | jq -e --arg id "$sid" --arg ws "$ws1" \
    "length == 1 and .[0].id == \$id and .[0].workspace == \$ws and (.[0].visible | not)" > /dev/null \
    || fail "Activity shortcut affected the Settings role"
  focused_event() {
    jq -se --arg id "$id" --arg ws "$ws2" \
      "any(.[] | select(.event == \"workspaces\") | .data[]; .active and .id == \$ws and .focused_window == \$id)" \
      "$events" > /dev/null
  }
  poll_for 5 focused_event || fail "no focus event for Activity on the destination"
  kill "$observer"
  wait "$observer" || :
  jq -se --arg ws "$ws2" "all(.[] | select(.event == \"workspaces\") | .data[] | select(.active); .id == \$ws)" \
    "$events" > /dev/null || fail "Activity summon published a switch to its old workspace"

  activity_shortcut
  active && activities_on "$ws2" || fail "repeat replaced or hid Activity"
  settings_shortcut
  settings | jq -e --arg id "$sid" --arg ws "$ws2" \
    "length == 1 and .[0].id == \$id and .[0].workspace == \$ws and .[0].active" > /dev/null \
    || fail "Settings shortcut did not target its own root"
  activities_on "$ws2" || fail "Settings shortcut affected Activity"

  "$ANDROMEDA" msg "window-focus:$id" > /dev/null
  poll_for 5 active || fail "explicit selection did not focus Activity"
  "$ANDROMEDA" seat-key-test tap 111
  poll_for 5 button Cancel || fail "Delete did not open the harmless fake-service confirmation"
  "$ANDROMEDA" msg workspace-next > /dev/null
  settle_shell
  ws3=$(workspace)
  hidden "$ws2" || fail "could not hide Activity with its confirmation"
  activity_shortcut
  hidden "$ws2" && [[ $(workspace) == "$ws3" ]] || fail "shortcut moved a pending confirmation"
  "$ANDROMEDA" msg "window-focus:$id" > /dev/null
  poll_for 5 active && [[ $(workspace) == "$ws2" ]] && button Cancel \
    || fail "explicit selection did not reveal Activity with the same confirmation"
  "$ANDROMEDA" seat-key-test tap 1
  poll_for 5 button "Stop…" || fail "Escape did not dismiss the confirmation"
  ! grep -qF "StopUnit opencode.service" "$OUT/mock-calls.txt" || fail "unexpected service action"

  "$ANDROMEDA" msg workspace-next > /dev/null
  settle_shell
  hidden "$ws2" || fail "could not hide Activity for the placement test"
  "$ANDROMEDA" msg workspace-set-layout:floating > /dev/null
  settle_shell
  "$ANDROMEDA" workspaces --json | jq -e ".[] | select(.active and .layout == \"floating\")" > /dev/null
  activity_shortcut
  hidden "$ws2" || fail "shortcut retiled Activity in a different layout"

  echo "PASS: exact Activity and Settings roles, simulated seat summon, retained detail and prompt, repeat, IPC/virtual-input/layout negatives"
'
