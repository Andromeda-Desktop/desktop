# Shared fixture for the hover to click checks: a window that logs its buttons and a shell stand-in that hears the
# state and picks the next click.
source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_LEFT=272 BTN_RIGHT=273
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly LOG="$ANDROMEDA_RUNTIME_DIR/hover-window.log"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/hover-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/hover-shell-control"
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

setting() {
  "$DESKTOP" settings-set "input.accessibility.$1" "$2"
  for _ in $(seq 60); do
    [[ $("$DESKTOP" settings-state | sed -n "s/^input\.accessibility\.$1=\([^ ]*\).*/\1/p") == "$2" ]] && return 0
    sleep 0.05
  done
  echo "input.accessibility.$1 never became $2"
  return 1
}
shell() { echo "$1" >&"$shell_fd"; }
# The state line the shell got last.
await_state() {
  local want="hover-click enabled=$1 action=$2 sticky=$3 paused=$4" got=
  for _ in $(seq 60); do
    got=$(grep '^hover-click' "$SHELL_LOG" | tail -n 1) || true
    [[ $got == "$want" ]] && return 0
    sleep 0.05
  done
  echo "$5: the shell heard '$got', expected '$want'"
  exit 1
}
buttons() { grep '^pointer-button' "$1" | sed 's/^pointer-button code=\([0-9]*\) state=\(.\).*/\1\2/' | tr '\n' ' '; }
# Every button the window has seen, as "272p 272r ".
seen=
await_buttons() {
  seen+=$1
  for _ in $(seq 100); do
    [[ $(buttons "$LOG") == "$seen" ]] && return 0
    sleep 0.05
  done
  echo "$2: the window saw '$(buttons "$LOG")', expected '$seen'"
  exit 1
}
# Longer than the delay of 400 ms: nothing may be sent meanwhile.
still_nothing() {
  sleep 0.8 # real time: the click timer runs on the monotonic clock, and nothing marks a click that does not come
  await_buttons "" "$1"
}

LOG_POINTER_INPUT=1 "$OBSERVER" hover-window > "$LOG" 2>&1 &
await_active hover-window
mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=14 "$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
await_state 0 0 0 0 "on bind"
