#!/usr/bin/env bash
# What ends a share and what a share outlives, on a private bus and PipeWire against fake_compositor.cpp, which needs
# no graphics card.
set -euo pipefail

readonly PORTAL=$(realpath "${1:?usage: share_lifetime.sh PORTAL FAKE_COMPOSITOR SCREENCAST_TEST_CLIENT}")
readonly COMPOSITOR=$(realpath "${2:?fake-compositor required}")
readonly CLIENT=$(realpath "${3:?screencast-test-client required}")
for command in dbus-daemon dbus-send pipewire pw-cli pw-link pw-cat; do
  command -v "$command" >/dev/null || {
    echo "Missing test command: $command"
    exit 77
  }
done
readonly RUNTIME=$(mktemp -d "${TMPDIR:-/tmp}/andromeda-share-lifetime.XXXXXXXX")
chmod 700 "$RUNTIME"
PIDS=()
SUCCESS=0
cleanup() {
  local pid
  for pid in "${PIDS[@]}"; do kill -CONT "$pid" 2>/dev/null || true; done
  for pid in "${PIDS[@]}"; do kill "$pid" 2>/dev/null || true; done
  for pid in "${PIDS[@]}"; do wait "$pid" 2>/dev/null || true; done
  if ((SUCCESS)); then rm -rf "$RUNTIME"; else echo "Logs retained in $RUNTIME"; fi
}
trap cleanup EXIT

export HOME=$RUNTIME XDG_RUNTIME_DIR=$RUNTIME
export XDG_CONFIG_HOME=$RUNTIME/config
export XDG_STATE_HOME=$RUNTIME/state
export XDG_DATA_HOME=$RUNTIME/data
export XDG_CACHE_HOME=$RUNTIME/cache
export DBUS_SESSION_BUS_ADDRESS=unix:path=$RUNTIME/bus
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=$RUNTIME/no-system-bus
export PIPEWIRE_RUNTIME_DIR=$RUNTIME
export PIPEWIRE_REMOTE=pipewire-0
export ANDROMEDA_SOCKET=$RUNTIME/andromeda.sock
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET NOTIFY_SOCKET PIPEWIRE_CONFIG_DIR PIPEWIRE_CONFIG_NAME
mkdir -p "$XDG_CONFIG_HOME"/{xdg-desktop-portal-andromeda,pipewire/{client,pipewire}.conf.d}
# PipeWire asks the portal frontend for realtime rights, and the test clients that play the frontend never answer.
for kind in client pipewire; do
  echo 'context.properties = { module.rt = false }' >"$XDG_CONFIG_HOME/pipewire/$kind.conf.d/no-rt.conf"
done

fail() {
  echo "FAIL: $1"
  tail -n 15 "$RUNTIME"/*.log
  exit 1
}
# eventually WHAT COMMAND...: the command succeeds within eight seconds.
eventually() {
  local what=$1
  shift
  for _ in $(seq 320); do
    "$@" && return 0
    sleep 0.025
  done
  fail "$what"
}
seen() { [[ $(grep -cF -- "$2" "$RUNTIME/$1.log") -ge ${3:-1} ]]; }
count() { grep -cF -- "$2" "$RUNTIME/$1.log" || true; }
background() {
  local log=$RUNTIME/$1.log
  shift
  "$@" <&0 >"$log" 2>&1 & # else a background command reads /dev/null
  PIDS+=("$!")
}

mkfifo "$RUNTIME/compositor.fifo"
exec {COMPOSITOR_FD}<>"$RUNTIME/compositor.fifo"
background compositor "$COMPOSITOR" <&"$COMPOSITOR_FD"
eventually 'the fake compositor starts' seen compositor 'ready display='
WAYLAND_DISPLAY=$(sed -n 's/^ready display=//p' "$RUNTIME/compositor.log")
export WAYLAND_DISPLAY
COMMANDS=0
# Returns once the compositor has done it.
compositor() {
  COMMANDS=$((COMMANDS + 1))
  printf '%s\necho %d\n' "$1" "$COMMANDS" >&"$COMPOSITOR_FD"
  eventually "the compositor does '$1'" seen compositor "done echo $COMMANDS"
}

# The picker answers with the file "choice"; without one it stays open.
cat >"$RUNTIME/choose" <<CHOOSER
#!/usr/bin/env bash
cat >/dev/null
echo "\$\$" >>"$RUNTIME/picker.log"
[[ -f "$RUNTIME/choice" ]] || exec sleep 1000
cat "$RUNTIME/choice"
CHOOSER
chmod +x "$RUNTIME/choose"
printf '[screencast]\nchooser_cmd = "%s"\n' "$RUNTIME/choose" >"$XDG_CONFIG_HOME/xdg-desktop-portal-andromeda/config.toml"
: >"$RUNTIME/picker.log"
# choose WINDOW [SOUND]
choose() {
  printf '{"selections":[{"kind":"window","identifier":"%s"}],"share_sound":%s}\n' "$1" "${2:-false}" >"$RUNTIME/choice"
}

background bus dbus-daemon --session --nofork --address="$DBUS_SESSION_BUS_ADDRESS"
eventually 'the bus starts' test -S "$RUNTIME/bus"
background pipewire pipewire
readonly PIPEWIRE_PID=$!
eventually 'PipeWire starts' test -S "$RUNTIME/pipewire-0"
compositor ipc-up
on_bus() {
  dbus-send --session --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus \
    org.freedesktop.DBus.NameHasOwner string:org.freedesktop.impl.portal.desktop.andromeda | grep -q 'boolean true'
}
background portal "$PORTAL"
readonly PORTAL_PID=$!
eventually 'the portal starts' on_bus
portal_runs() { kill -0 "$PORTAL_PID" 2>/dev/null || fail 'the portal exited'; }

# Each client is the frontend of its own share: a session belongs to the bus connection that created it.
client() {
  local name=$1
  shift
  mkfifo "$RUNTIME/$name.fifo"
  exec {CLIENT_FD}<>"$RUNTIME/$name.fifo"
  background "$name" env APP_ID="org.andromeda.${name^}" "$CLIENT" "$@" <&"$CLIENT_FD"
  CLIENT_PID=$!
}
share() {
  client "$1"
  eventually "share $1 starts" seen "$1" 'ready node='
}
nodes() { [[ $(pw-cli ls Node | grep -cF 'node.name = "andromeda-screen-capture"') == "$1" ]]; }

# --- the frontend dies --------------------------------------------------------

choose win-a
share one
eventually 'the share has a node' nodes 1
kill -9 "$CLIENT_PID"
eventually 'a share ends with its frontend' nodes 0
eventually 'its window is no longer captured' seen compositor 'capture of win-a ended'

rm "$RUNTIME/choice"
client picking
eventually 'the picker opens' seen picker '' 2
picker=$(tail -n 1 "$RUNTIME/picker.log")
kill -9 "$CLIENT_PID"
picker_gone() { ! kill -0 "$picker" 2>/dev/null; }
eventually 'an open picker closes with its frontend' picker_gone
portal_runs

# --- the shared window closes ---------------------------------------------------

# pw-cat needs no session manager when it brings its own port configuration.
readonly PORTS='{ adapter.auto-port-config = { mode = dsp } }'
mkdir -p "$RUNTIME/call/pipewire/client.conf.d"
echo 'context.properties = { module.rt = false, pipewire.access.portal.app_id = "org.andromeda.Call" }' \
  >"$RUNTIME/call/pipewire/client.conf.d/app.conf"
background player pw-cat --playback --raw -P "$PORTS" /dev/zero
background microphone env XDG_CONFIG_HOME="$RUNTIME/call" pw-cat --record --raw -P "$PORTS" /dev/null
sound() { [[ $(pw-link --links | grep -c -- '|-> pw-cat:input') == "$1" ]]; }
choose win-a true
share call
eventually 'Share Sound links the player to the call' sound 2
compositor 'close win-a'
eventually 'the sound ends with the shared window' sound 0
nodes 1 || fail 'the share itself ended'
compositor 'screencast "kind":"window","identifier":"win-b"'
eventually 'another window brings the sound back' sound 2
compositor 'screencast "kind":"clear"'
eventually 'clearing the target ends the sound' sound 0
kill "$CLIENT_PID"
eventually 'the call ends' nodes 0

# --- an output changes during a screenshot --------------------------------------

compositor hold
frames=$(count compositor 'frame of FAKE-1 requested')
client shot screenshot
eventually 'the screenshot asks for a frame' seen compositor 'frame of FAKE-1 requested' $((frames + 1))
compositor 'resize 320 180'
compositor release
eventually 'the screenshot is answered' seen shot 'response='
portal_runs
client shot2 screenshot
eventually 'the next screenshot works' seen shot2 'response=0'

# --- PipeWire is busy -----------------------------------------------------------

choose win-b
kill -STOP "$PIPEWIRE_PID"
captures=$(count compositor 'capture of win-b started')
client slow
eventually 'the slow share captures' seen compositor 'capture of win-b started' $((captures + 1))
sleep 0.5 # real time: PipeWire answers late
kill -CONT "$PIPEWIRE_PID"
eventually 'a share waits for PipeWire' seen slow 'ready node='
seen slow 'ready node=0' && fail 'a share started without a node'
kill -STOP "$PIPEWIRE_PID"
client never
eventually 'a share without PipeWire fails' seen never 'Start failed'
kill -CONT "$PIPEWIRE_PID"
eventually 'only the working share has a node' nodes 1

# --- the compositor drops the IPC connection ------------------------------------

subscriptions=$(count compositor 'ipc subscribed')
sharing=$(count compositor 'ipc sharing=true')
compositor ipc-down
compositor ipc-up
eventually 'the portal subscribes again' seen compositor 'ipc subscribed' $((subscriptions + 1))
eventually 'it reports the running share again' seen compositor 'ipc sharing=true' $((sharing + 1))

# A portal that found no compositor socket at its start joins later. The last command is then from before its shares.
compositor 'screencast "kind":"window","identifier":"win-b"'
compositor ipc-down
kill "$PORTAL_PID"
wait "$PORTAL_PID" || true
background portal2 "$PORTAL"
printf '{"selections":[{"kind":"monitor","output":"FAKE-1"}]}\n' >"$RUNTIME/choice"
eventually 'the second portal starts' on_bus
share late
captures=$(count compositor 'capture of win-b started')
sharing=$(count compositor 'ipc sharing=true')
compositor ipc-up
eventually 'the late portal reports its share' seen compositor 'ipc sharing=true' $((sharing + 1))
compositor 'screencast "kind":"window","identifier":"win-b"'
eventually 'a new command changes the source' seen compositor 'capture of win-b started' $((captures + 1))
[[ $(count compositor 'capture of win-b started') == $((captures + 1)) ]] || fail 'an old command moved a new share'

SUCCESS=1
echo 'shares end with their frontend, their sound with their window; they wait for PipeWire and outlive the IPC socket'
