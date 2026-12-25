#!/usr/bin/env bash
# org.andromeda.Compositor1.Apps holds (docs/system-health.md §5) on the real systemd user manager: List shows an app
# scope; a freeze hold does not touch the focused app, freezes it once hidden, and ends on Release and when its owner
# leaves the bus; a hold on an unknown unit fails; Presenting follows a screen recorder; Game follows a fullscreen game. Writes result.txt to $OUT (default ./artifacts/qos-holds).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/qos-holds}
source "$(dirname "$0")/lib.sh"
CLIENT=${CLIENT:-$ROOT/compositor/build-debug/tests/background-client}
USER_BUS=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/bus
[[ -S $USER_BUS ]] || { echo "SKIP: no systemd user bus at $USER_BUS"; exit 77; }
UNIT=app-qos-holds-$$.scope
# The session's own compositor owns org.andromeda.Compositor1; the headless one takes its own name.
export ANDROMEDA_COMPOSITOR_BUS_NAME=org.andromeda.Compositor1.QosHolds$$
APPS=("$ANDROMEDA_COMPOSITOR_BUS_NAME" /org/andromeda/Compositor1/Apps org.andromeda.Compositor1.Apps)

# The compositor's private runtime dir reaches the real user bus through this link.
ln -s "$USER_BUS" "$RUNTIME/bus"
trap 'systemctl --user thaw "$UNIT" 2>/dev/null; systemctl --user stop "$UNIT" 2>/dev/null; kill $(jobs -p) 2>/dev/null || true; wait 2>/dev/null; rm_runtime' EXIT
boot_headless 1

fail() {
  echo "FAIL: $*" >&2
  tail -n 20 "$OUT/andromeda.log" >&2
  exit 1
}
ms() { echo $(($(date +%s%N) / 1000000)); }
freeze() { awk '$1 == "frozen" {print $2}' "$CGROUP/cgroup.events"; }
# await LABEL WANT LIMIT_MS CMD...: no event reports a cgroup change to a script, so this reads CMD every 20 ms.
await() {
  local label=$1 want=$2 limit=$3 start got
  shift 3
  start=$(ms)
  while got=$("$@"); [[ $got != "$want" ]]; do
    (($(ms) - start > limit)) && fail "$label: '$got', want '$want'"
    sleep 0.02
  done
  echo "$label in $(($(ms) - start)) ms" | tee -a "$OUT/result.txt"
}
: > "$OUT/result.txt"

app_on_bus() { busctl --user status "${APPS[0]}" > /dev/null 2>&1; }
WAIT_S=5 wait_for "the compositor did not take ${APPS[0]}" app_on_bus

systemd-run --user --scope --quiet --unit="$UNIT" \
  env WAYLAND_DISPLAY="$RUNTIME/wayland-0" XDG_RUNTIME_DIR="$RUNTIME" "$CLIENT" qos-holds > "$OUT/client.log" 2>&1 &
poll_for 5 grep -q '^mapped$' "$OUT/client.log" 2> /dev/null || fail "client never mapped: $(cat "$OUT/client.log")"
CGROUP=/sys/fs/cgroup$(systemctl --user show -P ControlGroup "$UNIT")
listed() { busctl --user call "${APPS[@]}" List | grep -c "\"$UNIT\"" || true; }
await "List shows the app" 1 2000 listed

# A holder that keeps its bus connection: a hold ends when its owner leaves the bus.
coproc HOLDER {
  python3 -u -c '
import sys, dbus
apps = dbus.Interface(dbus.SessionBus().get_object(sys.argv[1], sys.argv[2]), sys.argv[3])
for line in sys.stdin:
    cmd, arg = line.split()
    try:
        print(apps.HoldFreeze(arg, "e2e") if cmd == "freeze" else (apps.Release(arg), "released")[1], flush=True)
    except dbus.DBusException as e:
        print("error " + e.get_dbus_name(), flush=True)
' "${APPS[@]}"
}
ask() {
  echo "$1 $2" >&"${HOLDER[1]}"
  read -r -t 5 reply <&"${HOLDER[0]}" || fail "holder: no reply to $1"
  echo "$reply"
}

id=$(ask freeze "$UNIT")
[[ $id == apps-* ]] || fail "HoldFreeze: $id"
sleep 0.5
[[ $(freeze) == 0 ]] || fail "a freeze hold froze the focused app"
echo "focused app ignores the freeze hold" | tee -a "$OUT/result.txt"
run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
await "hidden: frozen by the hold" 1 2000 freeze
[[ $(ask release "$id") == released ]] || fail "Release failed"
await "Release: thawed" 0 1000 freeze

id=$(ask freeze "$UNIT")
await "hold again: frozen" 1 1000 freeze
kill "$HOLDER_PID" 2> /dev/null || true
await "owner left the bus: thawed" 0 2000 freeze

unknown=$(busctl --user call "${APPS[@]}" HoldFreeze ss app-none-$$.scope e2e 2>&1 || true)
[[ $unknown == *"not an app scope"* ]] || fail "hold on an unknown unit: $unknown"
echo "unknown unit: refused" | tee -a "$OUT/result.txt"
# display.fps_cap_hidden: SetHiddenFpsCap slows a hidden background_render window's frame callbacks, and the cap ends
# when its owner leaves the bus.
printf '\n[[window_rule]]\nmatch.title = "^paced$"\nbackground_render = true\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
mkfifo "$RUNTIME/paced.fifo"
REPAINT_ON_STDIN=1 env WAYLAND_DISPLAY="$RUNTIME/wayland-0" XDG_RUNTIME_DIR="$RUNTIME" \
  "$ROOT/compositor/build-debug/tests/unmap-client" paced 400 300 < "$RUNTIME/paced.fifo" > "$OUT/paced.log" 2>&1 &
exec 4> "$RUNTIME/paced.fifo"
window_paced() { run "$ANDROMEDA" windows --json 2> /dev/null | grep -q '"paced"'; }
poll_for 5 window_paced || true
# Back to workspace 1, which always exists: the window maps during the 1 → 2 slide, and a dynamic group appends its
# trailing empty workspace 3 only when the slide ends.
run "$ANDROMEDA" msg workspace-switch:1 > /dev/null
# Mid-slide the outputs still draw the window and send its callbacks.
run "$ANDROMEDA" settle > /dev/null
# Milliseconds for ten frame callbacks one after another.
ten_frames() {
  local start=$(ms) before
  for _ in $(seq 10); do
    before=$(grep -c '^repainted ' "$OUT/paced.log" || true)
    printf R >&4
    until (($(grep -c '^repainted ' "$OUT/paced.log" || true) > before)); do
      (($(ms) - start > 5000)) && fail "the hidden background_render window stopped getting frame callbacks"
      sleep 0.005
    done
  done
  echo $(($(ms) - start))
}
coproc CAPPER {
  python3 -u -c '
import sys, dbus
apps = dbus.Interface(dbus.SessionBus().get_object(sys.argv[1], sys.argv[2]), sys.argv[3])
apps.SetHiddenFpsCap(dbus.UInt32(5)); print("capped", flush=True); sys.stdin.readline()
' "${APPS[@]}"
}
read -r -t 5 reply <&"${CAPPER[0]}" || fail "SetHiddenFpsCap: no reply"
capped=$(ten_frames)
((capped >= 1600)) || fail "ten hidden frames at a 5 Hz cap took ${capped} ms, want >= 1600"
kill "$CAPPER_PID" 2> /dev/null || true
sleep 0.5
free=$(ten_frames)
((free < 800)) || fail "after the capper left, ten hidden frames took ${free} ms, want < 800"
echo "fps cap: ten hidden frames ${capped} ms at 5 Hz, ${free} ms after the owner left" | tee -a "$OUT/result.txt"
# Settings > Battery app rules: SetAppRule writes a window rule to the settings file, AppRules lists it, normal removes it.
busctl --user call "${APPS[@]}" SetAppRule ss org.example.Tool never_throttle > /dev/null
[[ $(busctl --user call "${APPS[@]}" AppRules) == *'"org.example.Tool" "never_throttle"'* ]] || fail "AppRules: $(busctl --user call "${APPS[@]}" AppRules)"
grep -q 'never_throttle' "$RUNTIME/settings.toml" || fail "settings.toml has no app rule: $(cat "$RUNTIME/settings.toml" 2>&1)"
busctl --user call "${APPS[@]}" SetAppRule ss org.example.Tool normal > /dev/null
[[ $(busctl --user call "${APPS[@]}" AppRules) == "a(ss) 0" ]] || fail "normal did not remove the rule"
echo "app rules: set, listed, removed" | tee -a "$OUT/result.txt"
# Presenting (the mode.presenting rule): true while a capture session is open, false after its client quits.
presenting() { busctl --user get-property "${APPS[@]}" Presenting; }
[[ $(presenting) == "b false" ]] || fail "Presenting before a capture: $(presenting)"
# The recorder holds an ext-image-copy-capture session, as the portal's screen share does.
env WAYLAND_DISPLAY="$RUNTIME/wayland-0" XDG_RUNTIME_DIR="$RUNTIME" "$ROOT/compositor/build-debug/tests/capture-client" \
  > "$OUT/recorder.log" 2>&1 &
RECORDER_PID=$!
await "Presenting on capture" "b true" 5000 presenting
kill "$RECORDER_PID" 2> /dev/null || true
wait "$RECORDER_PID" 2> /dev/null || true
await "Presenting after capture" "b false" 5000 presenting
# Game: the app id of a game that fills the screen. Meanwhile an app hidden for 5 s steps back, on mains too.
game() { busctl --user get-property "${APPS[@]}" Game; }
tier() { busctl --user call "${APPS[@]}" List | grep -o "\"$UNIT\" [a-z]* [a-z]* \"[A-Za-z0-9]*\"" | awk '{print $4}'; }
[[ $(game) == 's ""' ]] || fail "Game with none running: $(game)"
run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
before=$(tier)
APP_ID=steam_app_620 REQUEST_FULLSCREEN=1 env WAYLAND_DISPLAY="$RUNTIME/wayland-0" XDG_RUNTIME_DIR="$RUNTIME" \
  "$ROOT/compositor/build-debug/tests/unmap-client" game > "$OUT/game.log" 2>&1 &
GAME_PID=$!
await "Game on fullscreen" 's "steam_app_620"' 5000 game
echo "hidden app tier: $before, after 6 s of a game: $(sleep 6; tier)" | tee -a "$OUT/result.txt"
kill "$GAME_PID" 2> /dev/null || true
wait "$GAME_PID" 2> /dev/null || true
await "Game after it quit" 's ""' 5000 game
echo "PASS: $OUT/result.txt"
