#!/usr/bin/env bash
# harness: outputs=1
# The QoS actuator reclaims memory from an app that stays hidden for good (docs/qos.md §5): a client scope that holds
# 200 MiB of page cache and is frozen at T3 (freeze_when_hidden on battery) loses memory.current to one memory.reclaim
# pass per freeze; once its window is focused again no pass runs, so its memory.current stops falling. Delays, the
# battery and the pass interval are test-only overrides. Runs one private instance on the user bus and its systemd
# user manager, where the app scope lives.
set -euo pipefail
source "$ANDROMEDA_REPO/../tests/headless.sh"

readonly USER_BUS=/run/user/$(id -u)/bus
if [[ ! -S $USER_BUS ]] || ! command -v systemd-run > /dev/null; then
  echo "SKIP: needs the systemd user manager"
  exit 0
fi
readonly CLIENT=$(dirname "$ANDROMEDA")/tests/background-client

RUNTIME_DIR=$(mktemp -d /tmp/qosreclaim.XXXXXXXX)
BLOB=$(mktemp /var/tmp/qosreclaim.XXXXXXXX)
UNIT=app-qosreclaim-$$.scope
SERVER_PID=
userd() {
  XDG_RUNTIME_DIR=/run/user/$(id -u) DBUS_SESSION_BUS_ADDRESS=unix:path=$USER_BUS "$@"
}
cleanup() {
  userd systemctl --user stop "$UNIT" 2> /dev/null || true
  kill $(jobs -p) 2> /dev/null || true
  if [[ -n $SERVER_PID ]] && kill -0 "$SERVER_PID" 2> /dev/null; then
    kill -KILL "$SERVER_PID" 2> /dev/null || true
    wait "$SERVER_PID" 2> /dev/null || true
  fi
  rm -rf "$RUNTIME_DIR" "$BLOB"
}
trap cleanup EXIT

readonly CONFIG=$RUNTIME_DIR/config.toml
readonly SOCKET=$RUNTIME_DIR/andromeda-wayland-0.sock
ln -s "$USER_BUS" "$RUNTIME_DIR/bus"
mkdir -p "$RUNTIME_DIR/power/BAT0"
echo Battery > "$RUNTIME_DIR/power/BAT0/type"
echo Discharging > "$RUNTIME_DIR/power/BAT0/status"
cat > "$CONFIG" << 'EOF'
[general]
xwayland = false
autostart = []

[[window_rule]]
match.title = "^qos-reclaim$"
qos = "freeze_when_hidden"
EOF

headless_compositor "$RUNTIME_DIR" 1 "$CONFIG" -uDBUS_SESSION_BUS_ADDRESS \
  ANDROMEDA_QOS_TEST_DELAYS_MS=300,600 \
  ANDROMEDA_QOS_TEST_POWER_SUPPLY="$RUNTIME_DIR/power" \
  ANDROMEDA_QOS_TEST_RECLAIM_MS=200 \
  > "$RUNTIME_DIR/compositor.log" 2>&1 &
SERVER_PID=$!
wait_compositor "$SERVER_PID" "$SOCKET" || { echo "the private compositor never started"; exit 1; }
private() {
  ANDROMEDA_SOCKET=$SOCKET XDG_RUNTIME_DIR=$RUNTIME_DIR WAYLAND_DISPLAY=wayland-0 "$@"
}
fail() {
  echo "$*"
  [[ -n ${CGROUP:-} ]] && echo "  memory.current $(($(current) / MIB)) MiB"
  kill -0 "$SERVER_PID" 2> /dev/null || echo "  the compositor is gone"
  tail -12 "$RUNTIME_DIR/compositor.log" | sed 's/^/  | /'
  exit 1
}
# await LABEL CMD...: polls CMD (no event reports a cgroup change to a script) for up to 15 s.
await() {
  local label=$1
  shift
  for _ in $(seq 300); do
    "$@" && return 0
    sleep 0.05
  done
  fail "$label"
}
readonly MIB=$((1024 * 1024))

# The window process writes 200 MiB of clean page cache in its own scope before it maps.
userd systemd-run --user --scope --quiet --unit="$UNIT" \
  env WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR="$RUNTIME_DIR" \
  sh -c 'dd if=/dev/zero of="$1" bs=1M count=200 conv=fsync status=none && exec "$2" qos-reclaim' sh "$BLOB" "$CLIENT" \
  > "$RUNTIME_DIR/client.log" 2>&1 &
mapped() { grep -q '^mapped$' "$RUNTIME_DIR/client.log" 2> /dev/null; }
await "the client never mapped" mapped
CGROUP=/sys/fs/cgroup$(userd systemctl --user show -P ControlGroup "$UNIT")
current() { cat "$CGROUP/memory.current"; }
frozen() { [[ $(awk '$1 == "frozen" {print $2}' "$CGROUP/cgroup.events") == "$1" ]]; }
start=$(current)
((start >= 150 * MIB)) || fail "the client scope holds only $((start / MIB)) MiB, want its 200 MiB of page cache"
private "$ANDROMEDA" settle > /dev/null

# Focused or visible, nothing is reclaimed: the memory stays while the delays pass.
frozen 0 || fail "the focused client scope is frozen"
sleep 0.7 # real time: a reclaim of the visible window would come within three 0.2 s pass intervals
((start - $(current) < 4 * MIB)) || fail "the visible window lost $(((start - $(current)) / MIB)) MiB to reclaim"

# Hidden for good: frozen at T3, then reclaimed once.
private "$ANDROMEDA" msg workspace-switch:2 > /dev/null
frozen_now() { frozen 1; }
await "the hidden client scope never froze" frozen_now
first_drop() { (($(current) <= start - 30 * MIB)); }
await "the first reclaim pass never took 30 MiB of the 200 MiB" first_drop
sleep 0.3 # real time: the pass in flight ends within one chunk
after_first=$(current)
sleep 0.7 # real time: three pass intervals in which a second pass would show
((after_first - $(current) < 4 * MIB)) || fail "the frozen scope got a second pass in the same freeze: $((after_first / MIB)) MiB, now $(($(current) / MIB)) MiB"

# Thawed and hidden again: a frozen cgroup cannot fault, so this is the next pass, after the interval since the last.
private "$ANDROMEDA" msg workspace-switch:1 > /dev/null
thawed() { frozen 0; }
await "the client scope did not thaw" thawed
private "$ANDROMEDA" msg workspace-switch:2 > /dev/null
await "the hidden client scope never froze again" frozen_now
second_drop() { (($(current) <= after_first - 10 * MIB)); }
await "no reclaim pass followed the second freeze" second_drop

# Focused again: the scope thaws and no further pass runs. A pass in flight ends within one chunk.
private "$ANDROMEDA" msg workspace-switch:1 > /dev/null
await "the client scope did not thaw" thawed
sleep 0.3 # real time: a pass in flight stops after its current 64 MiB chunk
settled=$(current)
sleep 0.7 # real time: three pass intervals in which a reclaim would show
((settled - $(current) < 4 * MIB)) || fail "a focused client scope kept losing memory: $((settled / MIB)) MiB, now $(($(current) / MIB)) MiB"

echo "the hidden scope fell from $((start / MIB)) MiB to $((after_first / MIB)) MiB in one pass per freeze, lost more after the next freeze, and stayed at about $((settled / MIB)) MiB once focused"
