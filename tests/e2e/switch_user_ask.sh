#!/usr/bin/env bash
# The questions of switch user. C1: while an app uses the microphone a switch asks first: Escape stays, Enter goes.
# C2: without it the switch goes at once. S1: Shut Down with somebody else logged in counts nothing down; Enter is Sleep.
# R1: a restart from search, a script or into the firmware asks the same, and R2: it restarts once that is answered.
# Shots (call, shutdown, restart), calls.txt and the logs go to $OUT (default ./artifacts/switch-user-ask).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/switch-user-ask}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
# PipeWire before the shell, off the real session bus; no monitor touches the machine's own devices.
mkdir -p "$RUNTIME/pw-config/wireplumber/wireplumber.conf.d" "$RUNTIME/pw-config/pipewire/pipewire.conf.d"
cat > "$RUNTIME/pw-config/wireplumber/wireplumber.conf.d/90-e2e.conf" << 'CONF'
wireplumber.profiles = { main = { monitor.alsa = disabled, monitor.alsa-midi = disabled, monitor.bluez = disabled,
  monitor.bluez-midi = disabled, monitor.v4l2 = disabled, monitor.libcamera = disabled } }
CONF
cat > "$RUNTIME/pw-config/pipewire/pipewire.conf.d/90-e2e.conf" << 'CONF'
context.objects = [ { factory = adapter args = { factory.name = support.null-audio-sink node.name = e2e-mic
  node.description = e2e-mic media.class = Audio/Source/Virtual audio.position = [ MONO ] } } ]
CONF
run env -u DBUS_SESSION_BUS_ADDRESS XDG_CONFIG_HOME="$RUNTIME/pw-config" pipewire > "$OUT/pipewire.log" 2>&1 &
poll_for 5 test -S "$RUNTIME/pipewire-0" || true
run env -u DBUS_SESSION_BUS_ADDRESS XDG_CONFIG_HOME="$RUNTIME/pw-config" wireplumber > "$OUT/wireplumber.log" 2>&1 &
export E2E=$ROOT/tests/e2e
export POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
BEFORE_NOCTALIA='
  export MOCK_PEOPLE="asha:Asha+"
  python3 "$E2E/mock_people.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  poll_for 5 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.andromeda.System1 > /dev/null 2>&1
'
with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  called() { grep -qx "$1" "$OUT/calls.txt" 2> /dev/null; }
  recording() { pw-cli ls Node 2> /dev/null | grep -q "Stream/Input/Audio"; }
  switch_to_asha() {
    "$NOCTALIA" msg panel-open launcher "switch to asha" > /dev/null
    settle_shell; sleep 1
    wtype -k Return
    settle_shell; sleep 1
  }
  # A keyboard must exist before a surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &
  # As with the keyboard: a pointer that stays, or the shell binds one too late for the click.
  "$POINTER" 1280 720 move 640 300 hold < <(sleep 3600) > /dev/null 2>&1 &

  pw-record --target e2e-mic -P "{ application.name = Talk }" "$RUNTIME/call.wav" > "$OUT/record.log" 2>&1 &
  call=$!
  wait_for "nothing records" recording
  sleep 1
  switch_to_asha; grim "$OUT/call.png"
  called "Switch asha" && fail "C1: a switch cut the call without a question"
  wtype -k Escape
  sleep 1
  called "Switch asha" && fail "C1: Escape switched"
  switch_to_asha
  wtype -k Return
  wait_for "C1: Enter does not switch" called "Switch asha"
  echo "C1 pass: a call asks first"

  kill "$call"; wait "$call" 2> /dev/null || true
  sleep 1
  : > "$OUT/calls.txt"
  switch_to_asha
  wait_for "C2: a switch without a call waits for something" called "Switch asha"
  echo "C2 pass: without a call it goes at once"

  : > "$OUT/calls.txt"
  "$NOCTALIA" msg power-overlay end shutdown > /dev/null
  sleep 1.5; grim "$OUT/shutdown.png"
  grep -q "power-off" "$OUT/calls.txt" && fail "S1: it asked for a shutdown by itself"
  wtype -k Return
  wait_for "S1: Enter is not Sleep" called "Power suspend"
  grep -q "power-off" "$OUT/calls.txt" && fail "S1: Sleep shut down"
  echo "S1 pass: Sleep comes first"

  asks() { # NAME CMD...: the question instead of a restart, answered with Sleep
    local name=$1; shift
    : > "$OUT/calls.txt"
    "$@" > /dev/null
    sleep 1.5; grim "$OUT/$name.png"
    grep -q reboot "$OUT/calls.txt" && fail "R1: $name restarted without a question"
    wtype -k Return
    wait_for "R1: $name shows no question" called "Power suspend"
  }
  restart_from_search() {
    "$NOCTALIA" msg panel-open launcher "restart"
    settle_shell; sleep 1
    wtype -k Return; sleep 1; wtype -k Return # the second one confirms the row
  }
  asks script "$NOCTALIA" msg session reboot
  asks search restart_from_search
  asks firmware "$NOCTALIA" msg session reboot-uefi
  echo "R1 pass: every restart asks"

  : > "$OUT/calls.txt"
  "$NOCTALIA" msg session reboot > /dev/null
  sleep 1.5
  "$POINTER" 1280 720 move 710 460 click 272 > /dev/null # Restart...
  wait_for "R2: the answered question restarts nothing" called "Power reboot"
  sleep 1
  [[ $(grep -cx "Power reboot" "$OUT/calls.txt") == 1 ]] || fail "R2: more than one restart"
  echo "R2 pass: answered once, it restarts"
  echo PASS
'
