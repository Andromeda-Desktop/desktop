#!/usr/bin/env bash
# Data-control follows the keyboard focus's app group (rule CB1, server/client_trust.h): a client the compositor does not
# trust sees, receives and sets the clipboard only while the client holding the keyboard focus runs in its app group
# (the app id of its systemd unit, or, when that unit names none, of the unit its first ancestor outside it runs in);
# a trusted client always can, and a client outside any app unit never can. Each client runs in its own transient
# scope on the user's systemd manager.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly GATE_CLIENT="${ANDROMEDA_DATA_CONTROL_GATE_CLIENT:-./build-debug/tests/data-control-gate-client}"
readonly SEAT_LOG_CLIENT="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly LOCK_CLIENT="${ANDROMEDA_LOCK_CLIENT:-./build-debug/tests/lock-client}"
USER_RUNTIME=/run/user/$(id -u)
readonly USER_RUNTIME

if [[ ! -x $GATE_CLIENT || ! -x $SEAT_LOG_CLIENT || ! -x $LOCK_CLIENT ]]; then
  echo "required harness clients are not built"
  exit 1
fi

# Runs a command in its own scope on the user manager, inside this instance's Wayland session.
in_scope() {
  local unit=$1
  shift
  env -u DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR="$USER_RUNTIME" \
    systemd-run --user --scope --quiet --unit="$unit" \
    env XDG_RUNTIME_DIR="$ANDROMEDA_RUNTIME_DIR" WAYLAND_DISPLAY=wayland-0 "$@"
}

# Runs a command in UNIT. A clipgate-nogroup unit is a service, a child of the user manager: it has no ancestor in an
# app unit even when the terminal that started this check is one.
in_unit() {
  local unit=$1
  shift
  if [[ $unit != clipgate-nogroup-* ]]; then
    in_scope "$unit.scope" "$@"
    return
  fi
  env -u DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR="$USER_RUNTIME" \
    systemd-run --user --pipe --wait --collect --quiet --same-dir --unit="$unit.service" \
    env XDG_RUNTIME_DIR="$ANDROMEDA_RUNTIME_DIR" WAYLAND_DISPLAY=wayland-0 "$@"
}

if ! in_scope "clipgate-probe-$$.scope" true 2> /dev/null; then
  echo "SKIP: needs the user's systemd manager to start scopes"
  exit 0
fi

# Headless starts trust binaries under the runtime dir and the build dir: the untrusted copy lives outside both.
UNTRUSTED_DIR=$(mktemp -d /tmp/clipgate.XXXXXX)
readonly UNTRUSTED_DIR
readonly UNTRUSTED_CLIENT="$UNTRUSTED_DIR/untrusted-gate-client"
cp "$GATE_CLIENT" "$UNTRUSTED_CLIENT"

declare -A READER_FD READER_LOG
PIDS=()
cleanup() {
  for pid in "${PIDS[@]}"; do
    kill "$pid" 2> /dev/null || true
  done
  env -u DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR="$USER_RUNTIME" \
    systemctl --user stop "clipgate-nogroup-$$w.service" "clipgate-nogroup-$$r.service" 2> /dev/null || true
  rm -rf "$UNTRUSTED_DIR"
}
trap cleanup EXIT

readonly SUFFIX=$$
readonly GROUP_A="app-andromeda-dev.andromeda.GateA-$SUFFIX"
readonly GROUP_B="app-andromeda-dev.andromeda.GateB-$SUFFIX"

# start_reader NAME UNIT BINARY [TAB_UNIT]: a gate client reading commands from a fifo; an empty UNIT runs it in no
# extra scope. With TAB_UNIT, a shell in UNIT starts the client in TAB_UNIT, a scope with no app id: kitty runs each
# tab's programs so (kitty-<pid>-<n>.scope).
start_reader() {
  local name=$1 unit=$2 binary=$3 tab=${4:-}
  local fifo="$ANDROMEDA_RUNTIME_DIR/gate-$name.fifo"
  READER_LOG[$name]="$ANDROMEDA_RUNTIME_DIR/gate-$name.log"
  mkfifo "$fifo"
  local fd
  exec {fd}<> "$fifo"
  READER_FD[$name]=$fd
  if [[ -n $tab ]]; then
    # Not the last command, so bash forks and stays the client's parent in UNIT.
    in_scope "$unit.scope" bash -c '"$@"; exit $?' tab-shell \
      env XDG_RUNTIME_DIR="$USER_RUNTIME" systemd-run --user --scope --quiet --unit="$tab.scope" \
      env XDG_RUNTIME_DIR="$ANDROMEDA_RUNTIME_DIR" WAYLAND_DISPLAY=wayland-0 "$binary" <&"$fd" > "${READER_LOG[$name]}" 2>&1 &
  elif [[ -n $unit ]]; then
    in_unit "$unit" "$binary" <&"$fd" > "${READER_LOG[$name]}" 2>&1 &
  else
    env XDG_RUNTIME_DIR="$ANDROMEDA_RUNTIME_DIR" WAYLAND_DISPLAY=wayland-0 "$binary" <&"$fd" > "${READER_LOG[$name]}" 2>&1 &
  fi
  PIDS+=("$!")
  await_lines "${READER_LOG[$name]}" 'ready ' 1
}

TAG=0
REPLY=
# ask NAME COMMAND...: sends the command, waits until the client has processed it, and sets REPLY to what it printed.
ask() {
  local name=$1
  shift
  local log=${READER_LOG[$name]} fd=${READER_FD[$name]}
  local before
  before=$(wc -l < "$log")
  TAG=$((TAG + 1))
  printf '%s\n' "$*" >&"$fd"
  printf 'sync %s:\n' "$TAG" >&"$fd"
  await_lines "$log" "synced $TAG:" 1 > /dev/null || { echo "$name never answered '$*': $(tr '\n' '|' < "$log")"; exit 1; }
  REPLY=$(tail -n +"$((before + 1))" "$log")
}

expect() {
  local label=$1 pattern=$2
  if ! grep -qx -- "$pattern" <<< "$REPLY"; then
    echo "$label: expected the line '$pattern', got: $(tr '\n' '|' <<< "$REPLY")"
    exit 1
  fi
}

refuse() {
  local label=$1 pattern=$2
  if grep -q -- "$pattern" <<< "$REPLY"; then
    echo "$label: unexpected '$pattern' in: $(tr '\n' '|' <<< "$REPLY")"
    exit 1
  fi
}

declare -A EVENTS_AT
# Sets EVENTS_NOW to the client's `events` line; not a subshell, so the sync tag counter advances.
events_now() {
  ask "$1" events
  EVENTS_NOW=$(grep '^events ' <<< "$REPLY")
}

# snapshot_events NAME...: remembers how many selection events each client has received.
snapshot_events() {
  local name
  for name in "$@"; do
    events_now "$name"
    EVENTS_AT[$name]=$EVENTS_NOW
  done
}

# expect_quiet LABEL NAME...: none of the clients has received a selection event since the snapshot. A focus change
# must not resend the clipboard to a client whose access did not change; a clipboard history reads every offer it gets.
expect_quiet() {
  local label=$1 name
  shift
  for name in "$@"; do
    events_now "$name"
    if [[ $EVENTS_NOW != "${EVENTS_AT[$name]}" ]]; then
      echo "$label: $name got new selection events: was '${EVENTS_AT[$name]}', now '$EVENTS_NOW'"
      exit 1
    fi
  done
}

window_log() { echo "$ANDROMEDA_RUNTIME_DIR/gate-window-$1.log"; }

# start_window NAME UNIT: a toplevel in its own scope; it takes the keyboard focus as it maps.
start_window() {
  local name=$1 unit=$2
  in_unit "$unit" "$SEAT_LOG_CLIENT" "gate-window-$name" > "$(window_log "$name")" 2>&1 &
  PIDS+=("$!")
  await_window "gate-window-$name"
  await_events "$(window_log "$name")" keyboard-enter 1 "window $name"
}

WINDOW_ENTERS_A=0
WINDOW_ENTERS_B=0
WINDOW_ENTERS_N=0
# focus_window NAME: moves the keyboard focus to that window and waits for its keyboard enter.
focus_window() {
  local name=$1 id
  id=$("$ANDROMEDA" windows --json | jq -r --arg t "gate-window-$name" '.[] | select(.title == $t) | .id')
  local counter="WINDOW_ENTERS_${name^^}"
  local expected=$((${!counter} + 1))
  "$ANDROMEDA" msg "window-focus:$id" > /dev/null
  await_events "$(window_log "$name")" keyboard-enter "$expected" "window $name"
  printf -v "$counter" '%s' "$expected"
}

# A window in no app unit: a service name without an app id.
start_window b "$GROUP_B"
WINDOW_ENTERS_B=1
start_window n "clipgate-nogroup-${SUFFIX}w"
WINDOW_ENTERS_N=1
start_window a "$GROUP_A"
WINDOW_ENTERS_A=1

start_reader granted "" "$GATE_CLIENT"
start_reader a "${GROUP_A}r" "$UNTRUSTED_CLIENT"
start_reader b "${GROUP_B}r" "$UNTRUSTED_CLIENT"
start_reader n "clipgate-nogroup-${SUFFIX}r" "$UNTRUSTED_CLIENT"
start_reader t "${GROUP_A}s" "$UNTRUSTED_CLIENT" "kitty-${SUFFIX}-1"

for name in granted a b n t; do
  grep -qx 'ready ext=1 legacy=1' "${READER_LOG[$name]}" || {
    echo "$name: both data-control globals must be advertised: $(< "${READER_LOG[$name]}")"
    exit 1
  }
done

# --- Focus on A ---------------------------------------------------------------------------------------------------
ask granted set ext sel g1 hello-from-g
expect "granted set" 'set ext sel g1'
refuse "granted set" '^cancelled'

ask a state
expect "A sees the selection while A is focused" 'state ext=offer/none legacy=offer/none'
ask a receive ext sel
expect "A receives it" 'received ext sel len=12 data=hello-from-g'
ask a receive legacy sel
expect "A receives it through the legacy protocol" 'received legacy sel len=12 data=hello-from-g'
ask t state
expect "a program in a tab of A sees the selection while A is focused" 'state ext=offer/none legacy=offer/none'
ask t receive ext sel
expect "the tab program receives it" 'received ext sel len=12 data=hello-from-g'

for name in b n; do
  ask "$name" state
  expect "$name sees nothing while A is focused" 'state ext=none/none legacy=none/none'
  ask "$name" receive ext sel
  expect "$name has no offer" 'received ext sel no-offer'
  ask "$name" set ext sel "$name"1 must-not-land
  expect "$name set is refused" "cancelled ext ${name}1"
  ask "$name" set legacy sel "$name"2 must-not-land
  expect "$name legacy set is refused" "cancelled legacy ${name}2"
  ask "$name" set ext pri "$name"3 must-not-land
  expect "$name primary set is refused" "cancelled ext ${name}3"
done
ask granted receive ext sel
expect "no refused source reached the clipboard" 'received ext sel len=12 data=hello-from-g'

ask a set ext pri a1 prim-from-a
expect "A sets the primary selection" 'set ext pri a1'
refuse "A primary set" '^cancelled'
ask granted receive ext pri
expect "the granted client receives A's primary selection" 'received ext pri len=11 data=prim-from-a'
ask a set legacy sel a2 from-a
expect "A sets the selection" 'set legacy sel a2'
refuse "A set" '^cancelled'
ask granted receive legacy sel
expect "the granted client receives A's selection" 'received legacy sel len=6 data=from-a'

# --- Focus on B: the refresh withdraws what A saw and shows B ----------------------------------------------------
snapshot_events granted n
focus_window b
expect_quiet "focus A to B" granted n

ask a state
expect "A sees nothing once B is focused" 'state ext=none/none legacy=none/none'
ask a receive ext sel stale
expect "A's earlier offer no longer sends data" 'received ext sel len=0 data='
ask a receive legacy sel stale
expect "A's earlier legacy offer no longer sends data" 'received legacy sel len=0 data='
ask a set ext sel a3 must-not-land
expect "A set is refused once B is focused" 'cancelled ext a3'
ask t state
expect "the tab program of A sees nothing once B is focused" 'state ext=none/none legacy=none/none'
ask t set ext sel t3 must-not-land
expect "the tab program's set is refused once B is focused" 'cancelled ext t3'

ask b state
expect "B sees the selection and the primary selection" 'state ext=offer/offer legacy=offer/offer'
ask b receive legacy sel
expect "B receives A's selection" 'received legacy sel len=6 data=from-a'
ask b receive ext pri
expect "B receives A's primary selection" 'received ext pri len=11 data=prim-from-a'
ask b set ext sel b4 b-wrote
expect "B sets the selection" 'set ext sel b4'
refuse "B set" '^cancelled ext b4'
ask granted receive ext sel
expect "the granted client receives B's selection" 'received ext sel len=7 data=b-wrote'

ask n state
expect "a client in no app unit sees nothing" 'state ext=none/none legacy=none/none'

# --- Focus on a window in no app unit: nobody but the granted client matches ------------------------------------
snapshot_events granted a n
focus_window n
expect_quiet "focus B to a window in no app unit" granted a n

for name in a b n t; do
  ask "$name" state
  expect "$name sees nothing while a window without an app group is focused" 'state ext=none/none legacy=none/none'
  ask "$name" set legacy sel "$name"5 must-not-land
  expect "$name set is refused" "cancelled legacy ${name}5"
done
ask granted set legacy sel g2 after-n
expect "the granted client still sets the selection" 'set legacy sel g2'
refuse "granted set" '^cancelled legacy g2'
for name in a b n; do
  ask "$name" state
  expect "$name still sees nothing" 'state ext=none/none legacy=none/none'
done

# --- Back to A ----------------------------------------------------------------------------------------------------
snapshot_events granted b n
focus_window a
expect_quiet "focus N to A" granted b n

ask a state
expect "A sees the selection and its primary selection again" 'state ext=offer/offer legacy=offer/offer'
ask a receive legacy sel
expect "A receives what the granted client set" 'received legacy sel len=7 data=after-n'
ask t state
expect "the tab program of A sees the selection again" 'state ext=offer/offer legacy=offer/offer'
for name in b n; do
  ask "$name" state
  expect "$name sees nothing again" 'state ext=none/none legacy=none/none'
done

# --- Locked: the focus is on the lock surface, so the untrusted clients are denied with no rule of their own ----------
# await_state NAME STATE: the client's `state` line becomes STATE within a few seconds.
await_state() {
  local name=$1 state=$2
  for _ in $(seq 50); do
    ask "$name" state
    grep -qx -- "$state" <<< "$REPLY" && return 0
    sleep 0.1
  done
  echo "$name never reached '$state': $REPLY"
  exit 1
}

snapshot_events granted b n
LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/gate-lock.fifo"
LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/gate-lock.log"
mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
"$LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
PIDS+=("$!")
await_lines "$LOCK_LOG" 'locked$' 1

await_state a 'state ext=none/none legacy=none/none'
ask a set ext sel a6 must-not-land
expect "A set is refused while the session is locked" 'cancelled ext a6'
ask granted receive legacy sel
expect "the granted client still reads the clipboard while locked" 'received legacy sel len=7 data=after-n'

printf '\n' >&"$lock_fd"
await_lines "$LOCK_LOG" 'unlocked$' 1
await_state a 'state ext=offer/offer legacy=offer/offer'
expect_quiet "lock and unlock" granted b n

# --- With a shell, a refused copy waits for the user's answer; the focus is on A ------------------------------------
cp "$GATE_CLIENT" "$ANDROMEDA_RUNTIME_DIR/andromeda-shell"
start_reader shell "" "$ANDROMEDA_RUNTIME_DIR/andromeda-shell"
# Trusted, so it may bind the shell's protocol, but not the session's shell.
cp "$GATE_CLIENT" "$ANDROMEDA_RUNTIME_DIR/other-shell"
start_reader other "" "$ANDROMEDA_RUNTIME_DIR/other-shell"
# await_log NAME LINE: the line reaches the client's log.
await_log() { await_lines "${READER_LOG[$1]}" "$2\$" 1; }

ask b set ext sel b10 held-1
refuse "a copy that waits" '^cancelled ext b10'
await_log shell 'blocked 1 app=dev.andromeda.GateB'
ask granted receive ext sel
expect "a waiting copy has not reached the clipboard" 'received ext sel len=7 data=after-n'

ask other answer 1 1
refuse "an answer of another program" 'error'
ask shell answer 9 1
ask granted receive ext sel
expect "only the shell's answer to the waiting copy counts" 'received ext sel len=7 data=after-n'
ask shell answer 1 1
ask granted receive ext sel
expect "the allowed copy reaches the clipboard" 'received ext sel len=6 data=held-1'
ask b state
expect "the allowed app still sees nothing" 'state ext=none/none legacy=none/none'

ask b set legacy sel b11 held-2
await_log shell 'blocked 2 app=dev.andromeda.GateB'
ask n set ext sel n11 must-not-land
expect "another program's copy does not take over the question" 'cancelled ext n11'
ask b set ext sel b16 held-3
await_log shell 'blocked 3 app=dev.andromeda.GateB'
await_log b 'cancelled legacy b11'
ask shell answer 2 1
ask shell answer 3 0
await_log b 'cancelled ext b16'
ask granted receive ext sel
expect "a replaced and a refused copy never land" 'received ext sel len=6 data=held-1'
ask b set ext sel b17 must-not-land
expect "after a no, the app is not asked about again" 'cancelled ext b17'

ask b set ext pri b12 must-not-land
expect "a middle-click copy never waits" 'cancelled ext b12'

ask n set legacy sel n13 held-4
await_log shell 'blocked 4 app='
ask shell answer 4 0
await_log n 'cancelled legacy n13'
focus_window b
focus_window a
ask b set legacy sel b14 held-5
await_log shell 'blocked 5 app=dev.andromeda.GateB'
ask shell answer 5 1
ask granted receive legacy sel
expect "after its app had the focus a copy may wait again" 'received legacy sel len=6 data=held-5'

ask granted set ext sel g3 after-b
ask b set ext sel b15 held-6
await_log shell 'blocked 6 app=dev.andromeda.GateB'
printf 'quit\n' >&"${READER_FD[b]}"
await_log shell 'blocked-end 6'
ask shell answer 6 1
ask t state
expect "a program that quits takes its waiting copy along" 'state ext=offer/offer legacy=offer/offer'

focus_window b
ask t set ext sel t16 held-7
await_log shell 'blocked 7 app=dev.andromeda.GateA'
"$LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG.2" 2>&1 &
PIDS+=("$!")
await_lines "$LOCK_LOG.2" 'locked$' 1
await_log shell 'blocked-end 7'
await_log t 'cancelled ext t16'
printf '\n' >&"$lock_fd"
await_lines "$LOCK_LOG.2" 'unlocked$' 1

ask t set ext sel t17 held-8
await_log shell 'blocked 8 app=dev.andromeda.GateA'
printf 'quit\n' >&"${READER_FD[shell]}"
await_log t 'cancelled ext t17'

echo "data-control follows the focused app group, a tab program's through its terminal: A, then B, then a window without a group, then A again, then locked; with a shell, a refused copy waits for its answer"
