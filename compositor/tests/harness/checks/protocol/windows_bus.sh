#!/usr/bin/env bash
# harness: outputs=1
# Compositor1.Apps `Windows()` answers the focused window's process and the process of each Wayland client, also
# one without a window, and follows connects, maps, unmaps and focus: the memory job guard of andromeda-system never
# freezes these processes. A closed window's process is no longer focused. Runs one private instance on the user bus,
# where the object lives.
set -euo pipefail
source "$ANDROMEDA_REPO/../tests/headless.sh"

readonly USER_BUS=/run/user/$(id -u)/bus
if [[ ! -S $USER_BUS ]]; then
  echo "SKIP: needs the user bus"
  exit 0
fi
command -v foot > /dev/null || { echo "foot is not available"; exit 1; }

RUNTIME_DIR=$(mktemp -d /tmp/wbus.XXXXXXXX)
SERVER_PID=
cleanup() {
  [[ -n ${FIRST_PID:-} ]] && kill "$FIRST_PID" 2> /dev/null || true
  [[ -n ${SECOND_PID:-} ]] && kill "$SECOND_PID" 2> /dev/null || true
  [[ -n ${HEADLESS_PID:-} ]] && kill "$HEADLESS_PID" 2> /dev/null || true
  if [[ -n $SERVER_PID ]] && kill -0 "$SERVER_PID" 2> /dev/null; then
    kill -KILL "$SERVER_PID" 2> /dev/null || true
    wait "$SERVER_PID" 2> /dev/null || true
  fi
  rm -rf "$RUNTIME_DIR"
}
trap cleanup EXIT

readonly CONFIG=$RUNTIME_DIR/config.toml
readonly SOCKET=$RUNTIME_DIR/andromeda-wayland-0.sock
readonly BUS_NAME=org.andromeda.Compositor1.Windows$$
ln -s "$USER_BUS" "$RUNTIME_DIR/bus"
cat > "$CONFIG" << 'EOF'
[general]
xwayland = false
autostart = []
EOF

headless_compositor "$RUNTIME_DIR" 1 "$CONFIG" -uDBUS_SESSION_BUS_ADDRESS \
  ANDROMEDA_COMPOSITOR_BUS_NAME="$BUS_NAME" \
  > "$RUNTIME_DIR/compositor.log" 2>&1 &
SERVER_PID=$!
sorted() { printf '%s\n' "$@" | sort -n | paste -sd' '; }
# "<focused> <owners, sorted>", e.g. "0 -" or "123 123 456".
windows() {
  local reply _signature focused count owners
  reply=$(busctl --address="unix:path=$USER_BUS" call "$BUS_NAME" /org/andromeda/Compositor1/Apps \
    org.andromeda.Compositor1.Apps Windows 2> /dev/null) || return 0
  read -r _signature focused count owners <<< "$reply"
  if [[ $count == 0 ]]; then
    echo "$focused -"
  else
    echo "$focused $(sorted $owners)"
  fi
}
for _ in $(seq 40); do
  [[ -S $SOCKET ]] && [[ -n $(windows) ]] && break
  sleep 0.25
done

expect() {
  local want=$1 what=$2
  for _ in $(seq 100); do
    [[ $(windows) == "$want" ]] && return 0
    sleep 0.05
  done
  echo "$what: Windows is '$(windows)', want '$want'"
  grep -iE 'qos|scope|systemd|focus' "$RUNTIME_DIR/compositor.log" | tail -20 | sed 's/^/  | /'
  exit 1
}
expect "0 -" "before any window"
XDG_RUNTIME_DIR=$RUNTIME_DIR WAYLAND_DISPLAY=wayland-0 foot --server="$RUNTIME_DIR/foot.sock" --config=/dev/null \
  > /dev/null 2>&1 &
HEADLESS_PID=$!
expect "0 $HEADLESS_PID" "a client without a window"
kill "$HEADLESS_PID"
wait "$HEADLESS_PID" 2> /dev/null || true
HEADLESS_PID=
expect "0 -" "after the client without a window left"
XDG_RUNTIME_DIR=$RUNTIME_DIR WAYLAND_DISPLAY=wayland-0 foot --config=/dev/null --app-id=wbus-first sh -c 'sleep 60' \
  > /dev/null 2>&1 &
FIRST_PID=$!
expect "$FIRST_PID $FIRST_PID" "the first window"
XDG_RUNTIME_DIR=$RUNTIME_DIR WAYLAND_DISPLAY=wayland-0 foot --config=/dev/null --app-id=wbus-second sh -c 'sleep 60' \
  > /dev/null 2>&1 &
SECOND_PID=$!
expect "$SECOND_PID $(sorted "$FIRST_PID" "$SECOND_PID")" "the second window"
kill "$SECOND_PID"
wait "$SECOND_PID" 2> /dev/null || true
SECOND_PID=
expect "$FIRST_PID $FIRST_PID" "after the second window closed"
kill "$FIRST_PID"
wait "$FIRST_PID" 2> /dev/null || true
FIRST_PID=
expect "0 -" "after the last window closed"

echo "Windows listed a client without a window and followed two windows opening and closing; the focused process went" \
  "back to 0 with the last one"
