#!/usr/bin/env bash
# Settings > Displays goes back to the old layout after its countdown even when the displays' modes are not the ones it
# started from. R1: a display that got another mode during the countdown has its old size again after "Go back".
# R2: a display that reconnects during the countdown neither ends the shell nor keeps the turn that was tried.
# R3: a display that is away when the countdown ends goes back once it is connected again.
# R4: when the shell ends during the countdown, the next one goes back.
# Writes the shell log, outputs-*.json and pictures to $OUT (default ./artifacts/displays-revert-replug).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/displays-revert-replug}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
export E2E_DIR
source "$E2E_DIR/lib.sh"
rm -rf "$OUT"
boot_headless 2
export OM=$ROOT/compositor/build-debug/tests/output-management-client

# The accessibility bus of a11y_launcher_tree.sh: controls are pressed by name.
# shellcheck disable=SC2016 # the shell in with_noctalia expands it
BEFORE_NOCTALIA='
  dbus-daemon --config-file=/usr/share/defaults/at-spi2/accessibility.conf --nofork --print-address=3 \
    3> "$RUNTIME/a11y-address" > "$OUT/at-spi.log" 2>&1 &
  poll_for 5 test -s "$RUNTIME/a11y-address" || true
  python3 -I "$E2E_DIR/a11y_bus_mock.py" "$(head -n1 "$RUNTIME/a11y-address")" >> "$OUT/at-spi.log" 2>&1 &
  poll_for 5 gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress > /dev/null 2>&1 || true
' with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" outputs --json > "$OUT/outputs-fail.json" || true; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  press() { python3 -I "$E2E_DIR/a11y_press.py" "$1" "$OUT/tree.txt" || fail "no control called $1"; settle_shell; }
  field() { "$ANDROMEDA" outputs --json | jq -r --arg n "$1" ".[] | select(.name == \$n) | $2"; }
  size() { field "$1" ".modes[] | select(.current) | \"\(.width)x\(.height)\""; }
  turned() { "$ANDROMEDA" outputs --json | jq -r "[.[] | select(.transform == \"180\")][0].name // empty"; }
  any_turned() { [[ -n $(turned) ]]; }
  none_turned() { ! any_turned; }
  sized() { [[ $(size "$1") == "$2" ]]; }
  alive() { "$NOCTALIA" msg status > /dev/null 2>&1; }
  try_turn() { # turns the display the page shows by 180 degrees; sets $on to it and $beside to the other one
    press "180°"
    press "Apply"
    wait_for "$1: Apply did not turn a display" any_turned
    on=$(turned)
    beside=HEADLESS-1
    [[ $on == HEADLESS-1 ]] && beside=HEADLESS-2
    "$ANDROMEDA" outputs --json > "$OUT/outputs-$1-tried.json"
  }

  wait_for "the shell did not publish its tree" grep -q "accessibility tree published" "$OUT/noctalia.log"
  "$NOCTALIA" msg settings-open displays > /dev/null
  wait_for "Settings did not open" eval "\"$ANDROMEDA\" windows --json | grep -q dev.andromeda.Settings"
  settle_shell

  try_turn R1
  before=$(size "$beside")
  OUTPUT_MANAGEMENT_MODE=1024x768@60000 "$OM" apply enable "$beside" > /dev/null || fail "R1: no other mode for $beside"
  wait_for "R1: $beside did not get another mode" sized "$beside" 1024x768
  press "Go back"
  wait_for "R1: the turn stayed" none_turned
  wait_for "R1: $beside did not get its $before back" sized "$beside" "$before"
  alive || fail "R1: the shell ended"
  echo "R1 pass: a display gets its old mode back"

  try_turn R2
  "$ANDROMEDA" output-destroy "$beside" > /dev/null || fail "output-destroy failed"
  sleep 1
  "$ANDROMEDA" output-create "$beside" > /dev/null || fail "output-create failed"
  sleep 1
  "$ANDROMEDA" outputs --json > "$OUT/outputs-R2-replugged.json"
  sleep 17 # past the 15 s countdown
  alive || fail "R2: the shell ended"
  none_turned || fail "R2: the turn stayed after the countdown"
  echo "R2 pass: a display that reconnected does not break the revert"

  try_turn R3
  "$ANDROMEDA" output-destroy "$on" > /dev/null || fail "output-destroy failed"
  sleep 17 # past the 15 s countdown
  "$ANDROMEDA" output-create "$on" > /dev/null || fail "output-create failed"
  WAIT_S=3 wait_for "R3: the compositor did not bring $on back as it was tried" any_turned
  wait_for "R3: the turn stayed on a display that was away when the countdown ended" none_turned
  alive || fail "R3: the shell ended"
  echo "R3 pass: a display goes back when it is connected again"

  try_turn R4
  kill -s KILL "$(pgrep -f -x "$NOCTALIA" | head -n 1)" || fail "R4: no shell to end"
  any_turned || fail "R4: the turn went without a shell"
  "$NOCTALIA" > "$OUT/noctalia-2.log" 2>&1 &
  wait_for "R4: the next shell does not answer" alive
  wait_for "R4: the turn stayed after the shell ended during the countdown" none_turned
  echo "R4 pass: the next shell puts back what was never kept"
  echo PASS
'
