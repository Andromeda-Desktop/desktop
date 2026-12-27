#!/usr/bin/env bash
# The Stats in Settings > System Bar: a press on their row opens one row per value with a switch. Fails when the row
# or a switch is missing, a switch does not change the numbers in the bar at once, a fourth value can be switched on,
# or the last one can be switched off. The presses go through the accessibility tree, so they need no places on the
# screen.
# Pictures go to $OUT (default ./artifacts/stats-settings).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/stats-settings}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
export E2E_DIR
source "$E2E_DIR/lib.sh"
boot_headless 1
printf '\n[weather]\nenabled = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
cat > "$RUNTIME/press.py" <<'PY'
# press.py NAME [switch|state]: presses the button NAME of the shell or its switch NAME, or prints whether the switch is
# on and can be pressed. A value may share its name with a button: the bar has a Network of its own.
import sys, time
import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi

def walk(node):
    yield node
    for i in range(node.get_child_count()):
        child = node.get_child_at_index(i)
        if child is not None:
            yield from walk(child)

name, what = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else ""
roles = ("toggle button",) if what else ("button", "push button")
deadline = time.monotonic() + 10
while time.monotonic() < deadline:
    desktop = Atspi.get_desktop(0)
    for i in range(desktop.get_child_count()):
        app = desktop.get_child_at_index(i)
        if app is None or app.get_name() != "andromeda-shell":
            continue
        for node in walk(app):
            states = node.get_state_set()
            if node.get_name() != name or node.get_role_name() not in roles:
                continue
            if what == "state":
                print("on" if states.contains(Atspi.StateType.CHECKED) or states.contains(Atspi.StateType.PRESSED) else "off",
                      "free" if states.contains(Atspi.StateType.ENABLED) or states.contains(Atspi.StateType.SENSITIVE) else "waits")
                sys.exit(0)
            if node.do_action(0):
                sys.exit(0)
    time.sleep(0.2)
sys.exit(f"FAIL: no control named {name}")
PY

BEFORE_NOCTALIA='
  dbus-daemon --config-file=/usr/share/defaults/at-spi2/accessibility.conf --nofork --print-address=3 \
    3> "$RUNTIME/a11y-address" > "$OUT/at-spi.log" 2>&1 &
  poll_for 5 test -s "$RUNTIME/a11y-address" || true
  python3 -I "$E2E_DIR/a11y_bus_mock.py" "$(head -n1 "$RUNTIME/a11y-address")" >> "$OUT/at-spi.log" 2>&1 &
  poll_for 5 gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress > /dev/null 2>&1 || true
' with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$NOCTALIA" msg stats >&2; exit 1; }
  press() { python3 -I "$RUNTIME/press.py" "$1" || exit 1; }
  switch() { python3 -I "$RUNTIME/press.py" "$1" switch || exit 1; }
  state() { python3 -I "$RUNTIME/press.py" "$1" state; }
  says() { "$NOCTALIA" msg stats | grep -qE "$1"; }
  expect() { poll_for 15 says "$1" || fail "$2: wanted $1, got $("$NOCTALIA" msg stats)"; }
  picture() { sleep 1; settle_shell; grim "$OUT/$1.png"; }
  load="[0-9]+%"; memory="[0-9]+[GM]"; rate="[0-9.]+[KMG]"
  wait_for "the shell did not publish its tree" eval "grep -q \"accessibility tree published\" \"$OUT/noctalia.log\""
  expect "^$load\|$memory" "a new bar"
  "$NOCTALIA" msg settings-open bar > /dev/null
  picture bar-dark
  press Stats
  picture sheet-dark

  # Three are on: the others wait. One off makes room, and the new one goes last.
  [[ $(state Network) == "off waits" ]] || fail "a fourth value can be switched on: $(state Network)"
  switch "Processor Temperature"
  sleep 1
  switch Network
  expect "^$load\|$memory\|$rate$" "the network in place of the temperature"
  switch Processor
  sleep 1
  switch Memory
  expect "^$rate$" "only the network"
  sleep 1
  [[ $(state Network) == "on waits" ]] || fail "the last value can be switched off: $(state Network)"
  picture one-dark
  switch Memory
  sleep 1
  switch Processor
  expect "^$rate\|$memory\|$load$" "each new value goes last"
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  picture sheet-light
'
echo "PASS; artifacts: $OUT"
