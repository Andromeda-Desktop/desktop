#!/usr/bin/env bash
# Activity window (S5). A foot window runs in a real transient scope that the private bus's mock systemd mirrors.
# Fails when:
#   - `msg activity-open act-test` maps no Activity window,
#   - the act-test row (tcp_chatter.py, about 2.5 MB/s over localhost) reports no TCP rate (net_bps) in the dump,
#   - the selected act-test row does not reach the dump,
#   - Delete while typing in the search field (Ctrl+F) quits the selected app,
#   - Delete (Quit… on the selected row) stops the scope before Enter confirms it,
#   - the window or its inspector cuts off a text, a symbol or a control,
#   - Delete then Enter does not stop the scope and close the foot window.
# Writes window.png (for the mockup crop: UI_SCALE=1; default 1.1, the size people get) to $OUT (default ./artifacts/activity-window[-<scale>]).
set -euo pipefail
UI_SCALE=${UI_SCALE:-1.1}
export DESK_LAYOUT_STRICT=1
OUT=${OUT:-$(pwd)/artifacts/activity-window-$UI_SCALE}
source "$(dirname "$0")/lib.sh"
REAL_RUNTIME=/run/user/$(id -u)
require_user_manager "$REAL_RUNTIME"
SCOPE="app-act\\x2dtest-$$.scope"
trap 'XDG_RUNTIME_DIR=$REAL_RUNTIME systemctl --user stop "$SCOPE" > /dev/null 2>&1 || true; kill $(jobs -p) 2>/dev/null || true; wait 2>/dev/null; rm_runtime' EXIT
boot_headless 1
printf '\n[accessibility]\nui_scale = %s\n' "$UI_SCALE" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_systemd1.py"
export SCOPE REAL_RUNTIME POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export CLICK="$(cd "$(dirname "$0")" && pwd)/activity_click.sh"
export CHATTER="$(cd "$(dirname "$0")" && pwd)/tcp_chatter.py"
BEFORE_NOCTALIA='REAL_RUNTIME=$REAL_RUNTIME python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  poll_for 5 grep -q ready "$OUT/mock.log" || true'
with_noctalia '
  XDG_RUNTIME_DIR=$REAL_RUNTIME systemd-run --user --quiet --scope --unit="$SCOPE" \
    env XDG_RUNTIME_DIR="$RUNTIME" foot --config=/dev/null --app-id=act-test --title=act-test python3 "$CHATTER" > /dev/null 2>&1 &
  foot_pid=$!
  scope_cgroup=""
  scope_up() { scope_cgroup=$(XDG_RUNTIME_DIR=$REAL_RUNTIME systemctl --user show -P ControlGroup "$SCOPE" 2> /dev/null || true); [[ -n $scope_cgroup ]]; }
  WAIT_S=5 wait_for "foot scope did not start" scope_up
  dbus-send --session --print-reply --dest=org.freedesktop.systemd1 /org/freedesktop/systemd1 \
    org.andromeda.MockSystemd.StartWithCgroup string:"$SCOPE" string:app.slice string:"$scope_cgroup" > /dev/null

  # The shell binds a new virtual keyboard after it appears and drops its first keys: hold one bound keyboard first.
  "$POINTER" 1280 720 keyboard-only mod none pause 300000 > /dev/null 2>&1 &
  WAIT_S=5 wait_for "the shell did not bind the held keyboard" grep -q "keyboard: bound" "$OUT/noctalia.log"
  # The window that maps last has the keyboard, and it must be Activity.
  focused_is() { "$ANDROMEDA" windows --json | jq -e --arg a "$1" '"'"'any(.[]; .focused and .app_id == $a)'"'"' > /dev/null; }
  WAIT_S=10 wait_for "foot did not get the keyboard" focused_is act-test
  "$NOCTALIA" msg activity-open act-test > /dev/null
  row_has_memory() {
    "$NOCTALIA" msg activity-dump > "$OUT/dump.json"
    jq -e '"'"'any(.rows[]; .app_id == "act-test" and .has_window and .memory_bytes > 0)'"'"' "$OUT/dump.json" > /dev/null 2>&1
  }
  poll_for 6 row_has_memory || true
  jq -e '"'"'any(.rows[]; .app_id == "act-test" and .has_window)'"'"' "$OUT/dump.json" > /dev/null \
    || { echo "FAIL: act-test row not in the dump"; exit 1; }
  activity_window_up() {
    "$ANDROMEDA" windows --json > "$OUT/windows.json"
    jq -e '"'"'any(.. | objects; .app_id? == "dev.andromeda.Activity")'"'"' "$OUT/windows.json" > /dev/null
  }
  poll_for 5 activity_window_up || true
  jq -e '"'"'any(.. | objects; .app_id? == "dev.andromeda.Activity")'"'"' "$OUT/windows.json" > /dev/null \
    || { echo "FAIL: no Activity window mapped"; exit 1; }
  WAIT_S=5 wait_for "Activity did not get the keyboard" focused_is dev.andromeda.Activity
  row_has_net() {
    "$NOCTALIA" msg activity-dump > "$OUT/dump.json"
    jq -e '"'"'any(.rows[]; .app_id == "act-test" and (.net_bps // 0) > 100000)'"'"' "$OUT/dump.json" > /dev/null
  }
  poll_for 5 row_has_net || true
  jq -e '"'"'any(.rows[]; .app_id == "act-test" and (.net_bps // 0) > 100000)'"'"' "$OUT/dump.json" > /dev/null \
    || { echo "FAIL: no TCP rate for act-test: $(jq -c '"'"'.rows[] | select(.app_id == "act-test") | .net_bps'"'"' "$OUT/dump.json")"; exit 1; }
  grim "$OUT/window.png"

  alive() { local s; s=$(ps -o stat= -p "$foot_pid" 2> /dev/null || true); [[ -n $s && $s != Z* ]]; } # an exited child stays a zombie
  # Delete while the search field has focus edits the query; it must not quit the selected row.
  "$POINTER" 1280 720 mod control tap 33 mod none tap 33 tap 24 tap 24 tap 111 > /dev/null # Ctrl+F, "foo", Delete
  for _ in $(seq 10); do # a wrong quit shows up as a StopUnit within 1 s
    ! grep -qF "StopUnit $SCOPE" "$OUT/calls.txt" || { echo "FAIL: Delete in the search field quit the selected app"; exit 1; }
    sleep 0.1
  done
  alive || { echo "FAIL: foot exited while typing in search"; exit 1; }
  "$POINTER" 1280 720 tap 1 > /dev/null # Escape: leave the search field

  # Shift turns Quit… into Force Quit… while held (one client: a closed virtual keyboard releases its keys).
  label_shown() { "$NOCTALIA" msg activity-dump | jq -e --arg t "$1" '"'"'any(.buttons[]?; .text == $t)'"'"' > /dev/null; }
  "$ANDROMEDA" settle > /dev/null
  "$POINTER" 1280 720 key-press 42 pause 2000 key-release 42 > /dev/null &
  WAIT_S=2 wait_for "Shift did not show Force Quit…" label_shown "Force Quit…"
  ! label_shown "Quit…" || { echo "FAIL: Quit… still shown while Shift is held"; exit 1; }
  wait $!
  WAIT_S=2 wait_for "Quit… did not return after Shift" label_shown "Quit…"

  # Sample: 5 s of thread snapshots, then the report with Copy; Done returns to the actions.
  ANDROMEDA="$ANDROMEDA" NOCTALIA="$NOCTALIA" bash "$CLICK" "Sample"
  ! label_shown "Copy" || { echo "FAIL: the sample report showed before 5 s"; exit 1; }
  wait_for "no sample report after 10 s" label_shown "Copy"
  grim "$OUT/sample.png"
  ANDROMEDA="$ANDROMEDA" NOCTALIA="$NOCTALIA" bash "$CLICK" "Done"
  WAIT_S=2 wait_for "Done did not return to the Sample action" label_shown "Sample"

  # A stopped client misses the ping a key press sends (foot may still slide in, so a click could miss it): its row is flagged; its first frame after SIGCONT clears it.
  responding() { "$NOCTALIA" msg activity-dump | jq -e --argjson v "$1" '"'"'any(.rows[]; .app_id == "act-test" and .not_responding == $v)'"'"' > /dev/null; }
  hung() { "$ANDROMEDA" windows --json | jq -e '"'"'any(.[]; .title == "act-test" and .not_responding)'"'"' > /dev/null; }
  "$POINTER" 1280 720 mod control tap 17 mod none > /dev/null # Ctrl+W: the Activity window closes, foot shows
  activity_gone() { "$ANDROMEDA" windows --json | jq -e '"'"'all(.[]; .app_id != "dev.andromeda.Activity")'"'"' > /dev/null; }
  WAIT_S=5 wait_for "Ctrl+W did not close the Activity window" activity_gone
  wpid=$("$ANDROMEDA" windows --json | jq -r '"'"'.[] | select(.title == "act-test") | .pid'"'"')
  kill -STOP "$wpid" # the window client itself; $foot_pid may be the systemd-run parent
  "$POINTER" 1280 720 tap 42 > /dev/null # Shift: foot has keyboard focus once Activity closes
  poll_for 8 hung || true
  hung || { kill -CONT "$wpid"; grim "$OUT/hang.png"; "$ANDROMEDA" windows --json > "$OUT/hang-windows.json"; "$ANDROMEDA" layers --json > "$OUT/hang-layers.json"; echo "FAIL: the compositor did not mark the stopped act-test window (pid $wpid $(ps -o stat= -p "$wpid"))"; exit 1; }
  "$NOCTALIA" msg activity-open act-test > /dev/null
  poll_for 5 responding true || true
  responding true || { kill -CONT "$wpid"; echo "FAIL: Activity does not mark the stopped act-test"; exit 1; }
  kill -CONT "$wpid" # foot draws its unfocused state: a commit
  WAIT_S=5 wait_for "the not-responding mark stayed after act-test resumed" responding false

  "$POINTER" 1280 720 tap 111 > /dev/null # Delete: Quit… on the selected row asks first
  for _ in $(seq 10); do
    ! grep -qF "StopUnit $SCOPE" "$OUT/calls.txt" || { echo "FAIL: Delete quit the app without asking"; exit 1; }
    sleep 0.1
  done
  grim "$OUT/confirm.png"
  "$POINTER" 1280 720 tap 28 > /dev/null # Enter confirms the Quit
  foot_gone() { ! alive; }
  WAIT_S=5 wait_for "Quit did not close the foot window" foot_gone
  grep -qF "StopUnit $SCOPE" "$OUT/calls.txt" || { echo "FAIL: no StopUnit for $SCOPE"; exit 1; }
'
echo "PASS: Activity window opened with act-test selected; Quit closed the window; artifacts: $OUT"
