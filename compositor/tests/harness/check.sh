#!/usr/bin/env bash
# How to write a check (waits, the animation clock, pixel analysis, stress runs) is in CONTRIBUTING.md, "Tests".
# Boots one contained headless Andromeda per check in checks/, runs the check, kills everything it spawned, and asserts
# that instance exited cleanly. One instance per check is what makes a failure local: a check starts from the default
# config with no windows, no overview, and workspace 1 focused, so it asserts behaviour instead of maintaining hygiene
# for whatever runs next.
# Containment matters. A stock Andromeda start runs its built-in autostarts, and
# `dbus-update-activation-environment --systemd` would repoint the *caller's* session-wide WAYLAND_DISPLAY and
# ANDROMEDA_SOCKET at this throwaway instance. Unsetting DBUS_SESSION_BUS_ADDRESS makes both autostarts fail harmlessly.
# DBUS_SYSTEM_BUS_ADDRESS points at no bus, so the host's systemd-localed keymap never reaches an instance.
# Usage: check.sh <path-to-andromeda-binary> [name-fragment ...] [-j N|--jobs N] [--shard K/N] [-v|--verbose] [-l|--list]
# --shard K/N takes every Nth of the selected checks, from the Kth on, so N machines run each check once.
# A check's name is its path under checks/ without `.sh`, such as `overview/wheel`. Each name fragment selects every
# check whose name contains it, so `overview/` selects a topic and several fragments run several checks. Without a
# fragment the whole suite runs. A failing check keeps its runtime directory (compositor and client logs) and prints it.
# Checks are independent instances, so they run several at a time. `-j` or CHECK_JOBS sets how many; the default is
# the core count.
# Checks start slowest first, by the durations the previous run recorded next to the binary, so a long check does not
# begin last and stretch the suite. Reporting order stays the declaration order regardless of which check finishes first.

set -euo pipefail

BINARY=${1:?usage: check.sh <andromeda-binary> [name-fragment ...] [-v] [-l]}
shift

FILTERS=()
VERBOSE=${CHECK_VERBOSE:-0}
LIST_ONLY=0
JOBS=${CHECK_JOBS:-0}
SHARD=1/1
expect_jobs=0
expect_shard=0
for arg in "$@"; do
  if ((expect_jobs)); then
    JOBS=$arg
    expect_jobs=0
    continue
  fi
  if ((expect_shard)); then
    SHARD=$arg
    expect_shard=0
    continue
  fi
  case $arg in
    -v | --verbose) VERBOSE=1 ;;
    -l | --list) LIST_ONLY=1 ;;
    -j | --jobs) expect_jobs=1 ;;
    -j*) JOBS=${arg#-j} ;;
    --jobs=*) JOBS=${arg#--jobs=} ;;
    --shard) expect_shard=1 ;;
    --shard=*) SHARD=${arg#--shard=} ;;
    # An empty argument is no fragment at all, not a fragment that matches everything.
    '') ;;
    -*)
      echo "check: unknown option '$arg'" >&2
      exit 2
      ;;
    *) FILTERS+=("$arg") ;;
  esac
done
if ((expect_jobs)); then
  echo "check: -j needs a worker count" >&2
  exit 2
fi
if [[ ! $JOBS =~ ^[0-9]+$ ]]; then
  echo "check: worker count must be a non-negative integer, got '$JOBS'" >&2
  exit 2
fi
if ((expect_shard)) || [[ ! $SHARD =~ ^([1-9][0-9]*)/([1-9][0-9]*)$ ]] || ((BASH_REMATCH[1] > BASH_REMATCH[2])); then
  echo "check: --shard needs K/N with 1 <= K <= N, got '$SHARD'" >&2
  exit 2
fi
readonly SHARD_INDEX=$((BASH_REMATCH[1] - 1)) SHARD_COUNT=${BASH_REMATCH[2]}
if ((JOBS == 0)); then
  JOBS=$(nproc 2>/dev/null || echo 1)
fi

HARNESS_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# CHECK_DIR substitutes another directory of checks. Checks reach repository files through ANDROMEDA_REPO.
CHECKS_DIR=${CHECK_DIR:-$HARNESS_DIR/checks}
export ANDROMEDA_REPO
ANDROMEDA_REPO=$(cd "$HARNESS_DIR/../.." && pwd)
source "$ANDROMEDA_REPO/../tests/headless.sh"

# A check that never returns would otherwise hang the suite with no output. The
# cap is per check and generous: the slowest checks drive two-second animations.
CHECK_TIMEOUT=${CHECK_TIMEOUT:-120}

# Colour only for a terminal, so piped output and CI logs stay plain text.
if [[ -t 1 && -z ${NO_COLOR:-} && ${TERM:-dumb} != dumb ]]; then
  TTY=1
  C_OFF=$'\e[0m'
  C_DIM=$'\e[2m'
  C_BOLD=$'\e[1m'
  C_PASS=$'\e[32m'
  C_FAIL=$'\e[31m'
  C_RUN=$'\e[33m'
else
  TTY=0
  C_OFF='' C_DIM='' C_BOLD='' C_PASS='' C_FAIL='' C_RUN=''
fi
readonly NAME_WIDTH=40
COLUMNS_MAX=${COLUMNS:-100}
[[ $COLUMNS_MAX -lt 60 ]] && COLUMNS_MAX=60

all_checks() {
  local check
  while IFS= read -r check; do
    check=${check#"$CHECKS_DIR"/}
    echo "${check%.sh}"
  done < <(find "$CHECKS_DIR" -name '*.sh' -type f | LC_ALL=C sort)
}

selects() {
  local name=$1 filter
  ((${#FILTERS[@]} == 0)) && return 0
  for filter in "${FILTERS[@]}"; do
    [[ $name == *"$filter"* ]] && return 0
  done
  return 1
}

# The checks this run takes: every selected one, or this shard's share of them.
selected_checks() {
  local name position=0
  while read -r name; do
    selects "$name" || continue
    ((position % SHARD_COUNT == SHARD_INDEX)) && echo "$name"
    position=$((position + 1))
  done <<< "$(all_checks)"
  return 0
}

if ((LIST_ONLY)); then
  selected_checks
  exit 0
fi

# Select before booting anything: an unmatched fragment is a typo, and reporting
# it costs nothing when no compositor is running yet.
mapfile -t SELECTED < <(selected_checks)
TOTAL=$(all_checks | wc -l)
if ((${#SELECTED[@]} == 0)); then
  # A selection smaller than the number of shards leaves some without a check.
  if ((SHARD_INDEX > 0)); then
    echo "check: nothing to run in shard $SHARD"
    exit 0
  fi
  echo "check: no checks matched ${FILTERS[*]}" >&2
  echo "check: available checks:" >&2
  all_checks | sed 's/^/  /' >&2
  exit 1
fi

# A fixed sleep ties a check to machine load. Animation timing belongs on `andromeda clock-freeze`/`clock-advance`, end
# states on `andromeda settle`, and client state on a poll; a sleep that is genuinely about real time says why.
sleep_violations=$(
  for name in "${SELECTED[@]}"; do
    printf '%s\n' "$CHECKS_DIR/$name.sh"
  done | xargs awk -f "$HARNESS_DIR/sleep-lint.awk"
)
if [[ -n $sleep_violations ]]; then
  echo "check: fixed sleeps outside polling loops; use the animation clock, settle, or a poll, or end the line with" >&2
  echo "check: '# real time: <reason>':" >&2
  printf '%s\n' "$sleep_violations" | sed 's/^/  /' >&2
  exit 1
fi

if [[ ! -x $BINARY ]]; then
  echo "check: '$BINARY' is not executable" >&2
  exit 1
fi
BINARY=$(realpath "$BINARY")
BINARY_DIR=$(dirname "$BINARY")

# Checks drive harness-only IPC commands, which only a build with the test_ipc option has.
# grep without -q reads the whole help: an early exit makes the binary's second write fail under pipefail.
if ! "$BINARY" --help 2>/dev/null | grep -w settle > /dev/null; then
  echo "check: '$BINARY' lacks the harness IPC commands; configure it with -Dtest_ipc=enabled" >&2
  exit 1
fi

# Checks use helper clients built alongside the selected compositor. They land in
# the build directory's `tests` subdir, where their Meson definitions live.
# Keeping this resolution here makes every build mode consistent without each
# recipe having to export a matching set of paths.
CLIENT_DIR=$BINARY_DIR/tests
export ANDROMEDA_POINTER_CLIENT="$CLIENT_DIR/pointer-client"
export ANDROMEDA_POINTER_MODIFIERS_CLIENT="$CLIENT_DIR/pointer-modifiers-client"
export ANDROMEDA_KEYBOARD_KEYMAP_CLIENT="$CLIENT_DIR/keyboard-keymap-client"
export ANDROMEDA_INPUT_METHOD_CLIENT="$CLIENT_DIR/input-method-client"
export ANDROMEDA_DRAG_CLIENT="$CLIENT_DIR/drag-client"
export ANDROMEDA_LAYER_CLIENT="$CLIENT_DIR/layer-client"
export ANDROMEDA_GLOBAL_CLIENT="$CLIENT_DIR/global-client"
export ANDROMEDA_DATA_CONTROL_CLIENT="$CLIENT_DIR/data-control-client"
export ANDROMEDA_WORKSPACE_CLIENT="$CLIENT_DIR/workspace-client"
export ANDROMEDA_FOREIGN_TOPLEVEL_CLIENT="$CLIENT_DIR/foreign-toplevel-client"
export ANDROMEDA_UNMAP_CLIENT="$CLIENT_DIR/unmap-client"
export ANDROMEDA_ACTIVATION_TOKEN_CLIENT="$CLIENT_DIR/activation-token-client"
export ANDROMEDA_POPUP_CLIENT="$CLIENT_DIR/popup-client"
export ANDROMEDA_POPUP_PARENT_CLIENT="$CLIENT_DIR/popup-parent-client"
export ANDROMEDA_IDLE_INHIBIT_CLIENT="$CLIENT_DIR/idle-inhibit-client"
export ANDROMEDA_LOCK_CLIENT="$CLIENT_DIR/lock-client"
export ANDROMEDA_SUBSURFACE_CLIENT="$CLIENT_DIR/subsurface-client"
export ANDROMEDA_SYNC_SUBSURFACE_CLIENT="$CLIENT_DIR/sync-subsurface-client"
export ANDROMEDA_FRACTIONAL_CLIENT="$CLIENT_DIR/fractional-client"
export ANDROMEDA_STILL_CLIENT="$CLIENT_DIR/still-client"
export ANDROMEDA_SYNCOBJ_CLIENT="$CLIENT_DIR/syncobj-client"
export ANDROMEDA_SECURITY_CONTEXT_CLIENT="$CLIENT_DIR/security-context-client"
export ANDROMEDA_SEAT_LOG_CLIENT="$CLIENT_DIR/seat-log-client"
export ANDROMEDA_CHROMIUM_LOG_CLIENT="$CLIENT_DIR/chromium-log-client"
export ANDROMEDA_COLOR_FEEDBACK_CLIENT="$CLIENT_DIR/color-feedback-client"
export ANDROMEDA_XWAYLAND_FOCUS_CLIENT="$CLIENT_DIR/xwayland-focus-client"
export ANDROMEDA_XWAYLAND_ASSOCIATION_CLIENT="$CLIENT_DIR/xwayland-association-client"
export ANDROMEDA_XWAYLAND_DIALOG_CLIENT="$CLIENT_DIR/xwayland-dialog-client"
export ANDROMEDA_XWAYLAND_POPUP_CLIENT="$CLIENT_DIR/xwayland-popup-client"
export ANDROMEDA_XWAYLAND_INPUT_CLIENT="$CLIENT_DIR/xwayland-input-client"
export ANDROMEDA_EI_PEER_CLIENT="$CLIENT_DIR/ei-peer-client"
export ANDROMEDA_XWAYLAND_SELECTION_CLIENT="$CLIENT_DIR/xwayland-selection-client"
export ANDROMEDA_XWAYLAND_SHAPE_CLIENT="$CLIENT_DIR/xwayland-shape-client"
export ANDROMEDA_XWAYLAND_CURSOR_CLIENT="$CLIENT_DIR/xwayland-cursor-client"
export ANDROMEDA_XSETTINGS_CLIENT="$CLIENT_DIR/xsettings-client"
export ANDROMEDA_WAYLAND_CURSOR_CLIENT="$CLIENT_DIR/wayland-cursor-client"
export ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT="$CLIENT_DIR/output-management-client"
export ANDROMEDA_DESKTOP_CLIENT="$CLIENT_DIR/desktop-client"
export ANDROMEDA_SURFACE_PROTOCOLS_CLIENT="$CLIENT_DIR/surface-protocols-client"
export ANDROMEDA_PIXEL_PROBE="$CLIENT_DIR/pixel-probe"
export ANDROMEDA_CAPTURE_CLIENT="$CLIENT_DIR/capture-client"
export ANDROMEDA_HARNESS_LIB="$HARNESS_DIR/lib.sh"
export ANDROMEDA=$BINARY

# Live instance state. The EXIT trap reaches for these, so they stay declared
# even before the first check boots.
RUNTIME_DIR=
SERVER_PID=
INSTANCE_PGID=
CHECK_PGID=
IPC_CLIENT_PID=
KEYBOARD_PID=
KEPT_DIRS=()

now_us() {
  # EPOCHREALTIME is "seconds.microseconds" with a locale-dependent radix, so
  # dropping the separator yields plain microseconds without spawning a process.
  local stamp=${EPOCHREALTIME:-}
  if [[ -z $stamp ]]; then
    date +%s%6N
    return
  fi
  echo "${stamp/[.,]/}"
}

elapsed() {
  local us=$(($(now_us) - $1))
  printf '%d.%02ds' "$((us / 1000000))" "$((us % 1000000 / 10000))"
}

# The harness's own process group. Signalling it would take the suite down, and
# with several workers in flight it would take their instances with it, so it is
# the one group id that is never a valid answer below.
OWN_PGID=$(ps -o pgid= -p $$ 2>/dev/null | tr -d ' ' || true)

# The group id a setsid'd child reports for itself, or empty when it never got
# far enough to have one. Asking `ps` for the child's group instead loses a race
# it cannot win: until setsid() takes effect the child is still in the harness's
# group, and a kill aimed at that answer is a suicide.
child_pgid() {
  local file=$1 pid=$2 waited=0 value=
  while ((waited < 500)); do
    if [[ -s $file ]]; then
      value=$(< "$file")
      break
    fi
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.002
    waited=$((waited + 1))
  done
  if [[ -z $value || $value == "$OWN_PGID" ]] || ((value <= 1)); then
    return 0
  fi
  printf '%s\n' "$value"
}

# Everything a check spawns lives in the check's own process group, so one
# signal reaches clients the check lost track of. Capturing `$!` from a shell
# function yields the forked subshell, not the client, so checks kill by group
# instead of tracking pids.
kill_check_group() {
  [[ -z $CHECK_PGID ]] && return 0
  if [[ $CHECK_PGID != "$OWN_PGID" ]] && ((CHECK_PGID > 1)); then
    kill -TERM -- "-$CHECK_PGID" 2>/dev/null || true
    kill -KILL -- "-$CHECK_PGID" 2>/dev/null || true
  fi
  CHECK_PGID=
}

# Kills the instance and everything it forked. The compositor runs in its own
# session, so processes it spawned itself (autostarts, `msg spawn:`) sit in the
# instance's process group rather than the check's, and reaping that group is
# the only way they do not outlive the run.
kill_instance() {
  stop_keyboard
  stop_notify_listener
  if [[ -n $IPC_CLIENT_PID ]] && kill -0 "$IPC_CLIENT_PID" 2>/dev/null; then
    kill -KILL "$IPC_CLIENT_PID" 2>/dev/null || true
    wait "$IPC_CLIENT_PID" 2>/dev/null || true
  fi
  IPC_CLIENT_PID=
  if [[ -n $SERVER_PID ]] && kill -0 "$SERVER_PID" 2>/dev/null; then
    kill -KILL "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
  fi
  SERVER_PID=
  reap_instance_group
}

reap_instance_group() {
  [[ -z $INSTANCE_PGID ]] && return 0
  if [[ $INSTANCE_PGID != "$OWN_PGID" ]] && ((INSTANCE_PGID > 1)); then
    kill -KILL -- "-$INSTANCE_PGID" 2>/dev/null || true
  fi
  INSTANCE_PGID=
}

cleanup() {
  kill_check_group
  kill_instance
  # A failed check is worth debugging, and its evidence (compositor log,
  # per-client logs, config) lives in its runtime directory. The summary keeps
  # those and points at them; anything still live here is from an aborted run.
  [[ -n $RUNTIME_DIR && -d $RUNTIME_DIR ]] && rm -rf "$RUNTIME_DIR"
  RUNTIME_DIR=
}

header() {
  printf '%s\n' "${C_BOLD}check${C_OFF} ${C_DIM}·${C_OFF} $BINARY"
  local scope="${#SELECTED[@]} of $TOTAL checks"
  ((${#FILTERS[@]} > 0)) && scope+=" (filter: ${FILTERS[*]})"
  local pool="one compositor instance each"
  ((JOBS > 1)) && pool+=", $JOBS at a time"
  printf '%s\n' "       ${C_DIM}·${C_OFF} $scope, $pool"
  printf '\n'
}

start_row() {
  ((TTY)) || return 0
  printf '  %sRUN %s %s%s%s' "$C_RUN" "$C_OFF" "$C_DIM" "$1" "$C_OFF"
}

# Pass detail is context, not a finding: one dimmed line, elided to the terminal
# width. Failure detail is the finding itself and is never trimmed.
detail() {
  local status=$1 text=$2
  [[ -z $text ]] && return 0
  if [[ $status == PASS ]] && ((!VERBOSE)); then
    local first=${text%%$'\n'*}
    local room=$((COLUMNS_MAX - 7))
    if [[ ${#first} -gt $room || $first != "$text" ]]; then
      first=${first:0:room}…
    fi
    printf '%s\n' "       ${C_DIM}${first}${C_OFF}"
    return 0
  fi
  local marker="${C_DIM}│${C_OFF}"
  [[ $status == FAIL ]] && marker="${C_FAIL}│${C_OFF}"
  while IFS= read -r line; do
    printf '%s\n' "     $marker $line"
  done <<< "$text"
}

row() {
  local status=$1 name=$2 duration=$3 text=${4:-}
  local colour=$C_PASS
  [[ $status == FAIL ]] && colour="${C_FAIL}${C_BOLD}"
  ((TTY)) && printf '\r\e[2K'
  printf '  %s%s%s %-*s %s%7s%s\n' "$colour" "$status" "$C_OFF" "$NAME_WIDTH" "$name" "$C_DIM" "$duration" "$C_OFF"
  detail "$status" "$text"
}

# No autostart, no Xwayland: a check wants a bare compositor, and
# each of those would spawn processes outside the container. A check that needs
# X11 opts in with `# harness: xwayland=true` in its header, or with
# `# harness: xwayland=native` for xwayland_native_resolution, which needs a restart.
write_default_config() {
  local xwayland=$2 cursor_theme=$3
  cat > "$1" << EOF
[general]
xwayland = $([[ $xwayland == false ]] && echo false || echo true)
xwayland_native_resolution = $([[ $xwayland == native ]] && echo true || echo false)
autostart = []
EOF
  if [[ -n $cursor_theme ]]; then
    cat >> "$1" << EOF

[input.cursor]
theme = "$cursor_theme"
size = 24
EOF
  fi
}

# A check that needs a second monitor declares it in its header and the harness boots that instance accordingly.
# Everything else gets one output, which is what most geometry assertions are written against. A check that needs
# monitors to come and go uses `andromeda output-create` and `andromeda output-destroy` on top of what it declares here.
# A real session has a keyboard from the start, and a headless one has none until a virtual keyboard arrives; without
# one the seat's keyboard capability also drops between helper runs, so clients bind wl_keyboard late and miss keys.
# Each instance therefore gets a keyboard-only helper before its check runs, which stays connected through teardown. A
# check about keyboard arrival itself opts out with `# harness: keyboard=none` in its header.
check_keyboard() {
  if sed -n '2,12p' "$CHECKS_DIR/$1.sh" | grep -q '^# harness: keyboard=none'; then
    echo none
  else
    echo virtual
  fi
}

check_xwayland() {
  local declared
  declared=$(sed -n '2,12p' "$CHECKS_DIR/$1.sh" | sed -n 's/^# harness: xwayland=\(true\|native\)$/\1/p' | head -1)
  echo "${declared:-false}"
}

check_xwayland_proxy() {
  sed -n '2,12p' "$CHECKS_DIR/$1.sh" | sed -n 's/^# harness: xwayland_proxy=\(association\)$/\1/p' | head -1
}

# `# harness: watchdog` boots the instance as its own systemd service: NOTIFY_SOCKET is a datagram socket the harness
# reads into $ANDROMEDA_RUNTIME_DIR/notify.log (one "<ms since epoch> <payload>" line per datagram), WATCHDOG_USEC 2 s.
check_watchdog() {
  sed -n '2,12p' "$CHECKS_DIR/$1.sh" | grep -qx '# harness: watchdog' && echo 1 || true
}

# `# harness: frame-log` turns the ANDROMEDA_FRAME_LOG frame log on for the instance, as the bench path does for all.
check_frame_log() {
  sed -n '2,12p' "$CHECKS_DIR/$1.sh" | grep -qx '# harness: frame-log' && echo 1 || true
}

# `# harness: lock-surface-ms=N` gives a lock client N ms to map its surfaces, for a check that looks into that wait.
check_lock_surface_ms() {
  sed -n '2,12p' "$CHECKS_DIR/$1.sh" | sed -n 's/^# harness: lock-surface-ms=\([0-9][0-9]*\)$/\1/p' | head -1
}

stop_notify_listener() {
  [[ -z ${NOTIFY_LISTENER_PID:-} ]] && return 0
  kill "$NOTIFY_LISTENER_PID" 2>/dev/null || true
  wait "$NOTIFY_LISTENER_PID" 2>/dev/null || true
  NOTIFY_LISTENER_PID=
}

# The compositor fails its boot when READY=1 cannot be sent, so the socket exists before the instance starts.
start_notify_listener() {
  python3 - "$1" "$2" > /dev/null 2>&1 << 'PY2' &
import socket, sys, time
sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
sock.bind(sys.argv[1])
with open(sys.argv[2], "a", buffering=1) as log:
    while True:
        message = sock.recv(4096).decode(errors="replace")
        log.write(f"{time.time_ns() // 1000000} {message}\n")
PY2
  NOTIFY_LISTENER_PID=$!
  local waited_ms=0
  while [[ ! -S $1 ]]; do
    kill -0 "$NOTIFY_LISTENER_PID" 2>/dev/null && ((waited_ms < 5000)) || return 1
    sleep 0.005
    waited_ms=$((waited_ms + 5))
  done
}

check_xcursor_theme() {
  if sed -n '2,12p' "$CHECKS_DIR/$1.sh" | grep -q '^# harness: xcursor-theme=true'; then
    echo andromeda-harness
  fi
}

# Writes a minimal Xcursor theme with distinct images for nominal sizes 24 and
# 48. Checks that opt in can therefore assert scale selection without relying
# on whichever cursor theme the host happens to provide.
write_xcursor_theme() {
  local root=$1 theme=$2
  python3 - "$root" "$theme" <<'PY'
import pathlib
import struct
import sys

root = pathlib.Path(sys.argv[1])
theme = sys.argv[2]
target = root / theme / "cursors" / "default"
target.parent.mkdir(parents=True)

transparent = 0x00000000
white = 0xFFFFFFFF
dark = 0xFF202020
scale_one = [
    white, transparent, transparent,
    white, dark, transparent,
    white, white, white,
]
scale_two = [
    white, white, transparent, transparent, transparent, transparent,
    white, white, transparent, transparent, transparent, transparent,
    white, white, dark, dark, transparent, transparent,
    white, white, dark, dark, transparent, transparent,
    white, white, white, white, white, white,
    white, white, white, white, white, white,
]
images = [
    (24, 3, 3, 1, 1, scale_one),
    (48, 6, 6, 2, 2, scale_two),
]

image_type = 0xFFFD0002
file_header_size = 16
toc_size = 12 * len(images)
position = file_header_size + toc_size
tocs = []
chunks = []
for nominal_size, width, height, hotspot_x, hotspot_y, pixels in images:
    chunk = struct.pack(
        "<9I",
        36,
        image_type,
        nominal_size,
        1,
        width,
        height,
        hotspot_x,
        hotspot_y,
        0,
    ) + struct.pack(f"<{len(pixels)}I", *pixels)
    tocs.append(struct.pack("<3I", image_type, nominal_size, position))
    chunks.append(chunk)
    position += len(chunk)

header = struct.pack("<4I", 0x72756358, file_header_size, 0x00010000, len(images))
target.write_bytes(header + b"".join(tocs) + b"".join(chunks))
PY
}

start_keyboard() {
  local log=$RUNTIME_DIR/keyboard.log
  XDG_RUNTIME_DIR="$RUNTIME_DIR" WAYLAND_DISPLAY=wayland-0 \
    "$ANDROMEDA_POINTER_CLIENT" 1 1 keyboard-only mod none mark ready pause 86400000 > "$log" 2>&1 &
  KEYBOARD_PID=$!
  local waited=0
  until grep -q '^ready$' "$log" 2>/dev/null; do
    if ! kill -0 "$KEYBOARD_PID" 2>/dev/null || ((waited >= 400)); then
      BOOT_ERROR="the harness keyboard never attached"$'\n'"$(< "$log")"
      return 1
    fi
    sleep 0.005
    waited=$((waited + 1))
  done
}

stop_keyboard() {
  if [[ -n $KEYBOARD_PID ]] && kill -0 "$KEYBOARD_PID" 2>/dev/null; then
    kill -KILL "$KEYBOARD_PID" 2>/dev/null || true
    wait "$KEYBOARD_PID" 2>/dev/null || true
  fi
  KEYBOARD_PID=
}

check_outputs() {
  local declared
  declared=$(sed -n '2,12p' "$CHECKS_DIR/$1.sh" |
    sed -n 's/^# harness: outputs=\([0-9][0-9]*\).*/\1/p' | head -1)
  [[ -z $declared ]] && declared=1
  echo "$declared"
}

# Boots an instance and exports the environment a check runs against. On failure
# it sets BOOT_ERROR and leaves the runtime directory for the caller to keep.
start_instance() {
  local outputs=$1
  local xwayland=$2
  local cursor_theme=$3
  local xwayland_proxy=$4
  local watchdog=$5
  local frame_log=${6:-}
  local lock_surface_ms=${7:-}
  # sockaddr_un caps paths at 108 bytes and the compositor appends
  # "/andromeda-wayland-0.sock" (23) to XDG_RUNTIME_DIR, so keep the root short. A
  # long path makes wl_display_add_socket fail and the boot abort.
  RUNTIME_DIR=$(mktemp -d /tmp/umv.XXXXXXXX)
  local log=$RUNTIME_DIR/compositor.log
  local config=$RUNTIME_DIR/config.toml
  local socket=$RUNTIME_DIR/andromeda-wayland-0.sock
  # Parallel instances all name their output HEADLESS-1, so one shared frame log mixes their frames.
  [[ -z ${ANDROMEDA_FRAME_LOG:-}${frame_log} ]] || export ANDROMEDA_FRAME_LOG=$RUNTIME_DIR/frames.log
  if [[ -n $cursor_theme ]]; then
    export XCURSOR_PATH="$RUNTIME_DIR/icons"
    export XCURSOR_THEME=$cursor_theme
    if ! write_xcursor_theme "$XCURSOR_PATH" "$cursor_theme"; then
      BOOT_ERROR="could not create the harness Xcursor theme"
      return 1
    fi
  fi
  write_default_config "$config" "$xwayland" "$cursor_theme"
  local xwayland_environment=()
  if [[ $xwayland_proxy == association ]]; then
    local real_xwayland
    if ! real_xwayland=$(command -v "${WLR_XWAYLAND:-Xwayland}"); then
      BOOT_ERROR="Xwayland is required for the association check"
      return 1
    fi
    mkfifo "$RUNTIME_DIR/xwayland-association.control"
    export ANDROMEDA_XWAYLAND_ASSOCIATION_LOG="$RUNTIME_DIR/xwayland-association.log"
    export ANDROMEDA_XWAYLAND_ASSOCIATION_CONTROL="$RUNTIME_DIR/xwayland-association.control"
    xwayland_environment=(
      "WLR_XWAYLAND=$HARNESS_DIR/clients/xwayland_association_proxy.py"
      "ANDROMEDA_XWAYLAND_REAL_BINARY=$real_xwayland"
      "ANDROMEDA_WLR_DEBUG=1"
    )
  fi

  # setsid puts the compositor in a session of its own, so anything it forks
  # (an autostart, a keybind `spawn:`) is reachable as one process group at
  # teardown instead of joining the harness's own group where it cannot be
  # signalled. The wrapper reports the group id it leads and then execs the
  # compositor in place, so SERVER_PID stays the compositor.
  local pgid_file=$RUNTIME_DIR/instance.pgid
  local lock_environment=()
  [[ -z $lock_surface_ms ]] || lock_environment=("ANDROMEDA_LOCK_SURFACE_MS=$lock_surface_ms")
  local notify_environment=()
  if [[ -n $watchdog ]]; then
    start_notify_listener "$RUNTIME_DIR/notify.sock" "$RUNTIME_DIR/notify.log" || {
      BOOT_ERROR="the notify socket listener did not start"
      return 1
    }
    notify_environment=("NOTIFY_SOCKET=$RUNTIME_DIR/notify.sock" WATCHDOG_USEC=2000000 HARNESS_SYSTEMD_SERVICE=1)
  fi
  ANDROMEDA=$BINARY headless_compositor "$RUNTIME_DIR" "$outputs" "$config" \
    -uDBUS_SESSION_BUS_ADDRESS -uNOTIFY_SOCKET -uWATCHDOG_USEC -uWATCHDOG_PID -uANDROMEDA_RENDER_THREAD -uANDROMEDA_LOCK_SURFACE_MS \
    "${xwayland_environment[@]}" \
    "${notify_environment[@]}" \
    "${lock_environment[@]}" \
    DBUS_SYSTEM_BUS_ADDRESS="unix:path=$RUNTIME_DIR/no-system-bus" \
    XDG_DATA_HOME="$RUNTIME_DIR/xdg-data" \
    XDG_STATE_HOME="$RUNTIME_DIR/xdg-state" \
    -- setsid bash -c 'echo $$ > "$1"; shift; [[ -z ${HARNESS_SYSTEMD_SERVICE:-} ]] || export SYSTEMD_EXEC_PID=$$; exec "$@"' _ "$pgid_file" \
    > "$log" 2>&1 &
  SERVER_PID=$!
  export ANDROMEDA_SERVER_PID=$SERVER_PID
  INSTANCE_PGID=$(child_pgid "$pgid_file" "$SERVER_PID")

  local waited=0
  wait_compositor "$SERVER_PID" "$socket" 10 || waited=$?
  if ((waited == 1)); then
    wait "$SERVER_PID" 2>/dev/null || true
    SERVER_PID=
    BOOT_ERROR="compositor died during boot"$'\n'"$(< "$log")"
    return 1
  elif ((waited)); then
    BOOT_ERROR="IPC socket never appeared within 10s"$'\n'"$(< "$log")"
    return 1
  fi

  export ANDROMEDA_SOCKET=$socket
  export ANDROMEDA_RUNTIME_DIR=$RUNTIME_DIR
  export ANDROMEDA_LOG=$log
  export ANDROMEDA_CONFIG=$config
  # Clients such as foot must not read the user's config: a black background reads as an empty screen.
  export XDG_CONFIG_HOME=$RUNTIME_DIR/xdg-config
  # foot stands for a plain window, so it asks for no title bar: the checks count with the whole tile.
  mkdir -p "$XDG_CONFIG_HOME/foot"
  printf '[csd]\npreferred=none\n' > "$XDG_CONFIG_HOME/foot/foot.ini"
  ANDROMEDA_HARNESS_DISPLAY=
  if [[ $xwayland != false ]]; then
    local display_waited_ms=0
    while [[ -z $ANDROMEDA_HARNESS_DISPLAY ]]; do
      ANDROMEDA_HARNESS_DISPLAY=$(sed -n 's/.*Xwayland listening on DISPLAY=\([^ ]*\).*/\1/p' "$log" | tail -1)
      [[ -n $ANDROMEDA_HARNESS_DISPLAY ]] && break
      if ! kill -0 "$SERVER_PID" 2>/dev/null || ((display_waited_ms >= 10000)); then
        BOOT_ERROR="Xwayland display was not published during boot"$'\n'"$(< "$log")"
        return 1
      fi
      sleep 0.005
      display_waited_ms=$((display_waited_ms + 5))
    done
  fi
  export ANDROMEDA_HARNESS_DISPLAY
  # The socket is up before the outputs have their mode: the overview, say, has no output to open on until then.
  local settle_error
  settle_error=$("$BINARY" settle 2>&1) || {
    BOOT_ERROR="the instance did not settle during boot: $settle_error"$'\n'"$(< "$log")"
    return 1
  }
  return 0
}

# Clean shutdown is itself an assertion, and now every check makes it: a listener still attached to a wlroots object at teardown trips an assert and the process dies on SIGABRT (exit 134) after having already logged "shutting down". One incomplete IPC connection stays registered through teardown. Completed connections were exercised by the check itself; both lifecycle paths must leave no event source or descriptor behind.
attach_idle_ipc_client() {
  local ready=$RUNTIME_DIR/ipc-idle-ready
  # A refused connection is a legitimate outcome here (a check may have taken
  # its own instance down), so the client's traceback belongs in the runtime
  # directory next to the compositor log, not in the suite's output.
  python3 - "$ANDROMEDA_SOCKET" "$ready" > "$RUNTIME_DIR/ipc-idle.log" 2>&1 << 'PY' &
import pathlib
import socket
import sys
import time

client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
client.connect(sys.argv[1])
client.sendall(b"{")
pathlib.Path(sys.argv[2]).touch()
time.sleep(300)
PY
  IPC_CLIENT_PID=$!
  local waited=0
  while [[ ! -f $ready ]]; do
    # A refused connection ends the client immediately, and there is nothing to
    # wait for once it is gone.
    if ! kill -0 "$IPC_CLIENT_PID" 2>/dev/null; then
      return 1
    fi
    if ((waited >= 200)); then
      return 1
    fi
    sleep 0.01
    waited=$((waited + 1))
  done
  return 0
}

# Terminates the instance and reports whether it went down cleanly. Sets
# STOP_ERROR when it did not. The exit status is the stronger finding, so a
# failed idle-client attach is only reported when the compositor still managed
# to exit cleanly. A check that quits the compositor itself (session-quit) is
# expected: bash reaps a background child as soon as it dies, so the instance is
# simply gone by now and is judged by the status bash kept for it.
stop_instance() {
  STOP_ERROR=
  local attached=1
  if kill -0 "$SERVER_PID" 2>/dev/null; then
    attach_idle_ipc_client || attached=0
  fi

  local status=0
  kill -TERM "$SERVER_PID" 2>/dev/null || true
  # Bash announces an async job that died from a signal on its own stderr when
  # it reaps one, which is this harness's own report to make.
  { wait "$SERVER_PID" || status=$?; } 2>/dev/null
  SERVER_PID=
  if [[ -n $IPC_CLIENT_PID ]] && kill -0 "$IPC_CLIENT_PID" 2>/dev/null; then
    kill -KILL "$IPC_CLIENT_PID" 2>/dev/null || true
    wait "$IPC_CLIENT_PID" 2>/dev/null || true
  fi
  IPC_CLIENT_PID=
  stop_notify_listener
  stop_keyboard
  reap_instance_group

  if [[ $status -ne 0 ]]; then
    STOP_ERROR="compositor exited with status $status at teardown, expected 0"$'\n'"$(tail -5 "$ANDROMEDA_LOG")"
    return 1
  fi
  if ((!attached)); then
    STOP_ERROR="idle IPC client never connected, so teardown ran without one"
    return 1
  fi
  return 0
}

# Runs the check body in its own process group so the harness can reap whatever
# it spawned. Output goes to a file because a command substitution cannot own a
# background job.
# The body runs pointed at its own instance, not at the session that started the
# suite. This is not a convenience: only IPC subcommands honour ANDROMEDA_SOCKET,
# while every helper client is a Wayland client that resolves XDG_RUNTIME_DIR
# and WAYLAND_DISPLAY, so an inherited session environment silently points it
# at the developer's live compositor.
run_check_body() {
  local name=$1 output_file=$2
  local pgid_file=$RUNTIME_DIR/check.pgid
  local -a display_environment=()
  if [[ -n ${ANDROMEDA_HARNESS_DISPLAY:-} ]]; then
    display_environment+=("DISPLAY=$ANDROMEDA_HARNESS_DISPLAY")
  fi
  setsid env -u DISPLAY -u DBUS_SESSION_BUS_ADDRESS "${display_environment[@]}" \
    DBUS_SYSTEM_BUS_ADDRESS="unix:path=$RUNTIME_DIR/no-system-bus" \
    XDG_RUNTIME_DIR="$RUNTIME_DIR" \
    WAYLAND_DISPLAY=wayland-0 \
    bash -c 'echo $$ > "$1"; shift; [[ -z ${HARNESS_SYSTEMD_SERVICE:-} ]] || export SYSTEMD_EXEC_PID=$$; exec "$@"' _ "$pgid_file" \
    timeout -k 5 "$CHECK_TIMEOUT" bash "$CHECKS_DIR/$name.sh" > "$output_file" 2>&1 &
  local body_pid=$!
  CHECK_PGID=$(child_pgid "$pgid_file" "$body_pid")
  local status=0
  # An interrupted suite kills the body group, and bash would announce that
  # killed job on its own stderr in the middle of the report.
  { wait "$body_pid" || status=$?; } 2>/dev/null
  kill_check_group
  return "$status"
}

# One check, start to verdict: its own instance, its own process groups, its own
# runtime directory. This runs in a background subshell, so the instance state
# above is private to it and its own EXIT trap reaps the instance even when the
# pool kills the worker. The verdict travels back through files because a
# subshell cannot assign to its parent.
run_one() {
  local name=$1 prefix=$2
  trap 'cleanup; exit 143' TERM INT
  trap cleanup EXIT

  local check_start
  check_start=$(now_us)
  local cursor_theme
  cursor_theme=$(check_xcursor_theme "$name")

  BOOT_ERROR=
  if ! start_instance "$(check_outputs "$name")" "$(check_xwayland "$name")" "$cursor_theme" \
    "$(check_xwayland_proxy "$name")" "$(check_watchdog "$name")" "$(check_frame_log "$name")" \
    "$(check_lock_surface_ms "$name")"; then
    publish "$prefix" 1 "$check_start" "$BOOT_ERROR"
    return 0
  fi
  if [[ $(check_keyboard "$name") == virtual ]] && ! start_keyboard; then
    publish "$prefix" 1 "$check_start" "$BOOT_ERROR"
    return 0
  fi

  local body_status=0 output=
  run_check_body "$name" "$prefix.body" || body_status=$?
  output=$(< "$prefix.body")
  rm -f "$prefix.body"
  if ((body_status == 124 || body_status == 137)); then
    output="check exceeded ${CHECK_TIMEOUT}s and was killed"$'\n'"$output"
  fi

  local stop_status=0
  stop_instance || stop_status=$?
  if ((body_status == 0 && stop_status != 0)); then
    body_status=$stop_status
    output=${output:+$output$'\n'}$STOP_ERROR
  fi

  publish "$prefix" "$body_status" "$check_start" "$output"
  return 0
}

# Records a worker's verdict. The status file is written last: the pool treats
# its existence as the completion signal, so it must not appear before the
# detail and duration it describes. A failing check keeps its runtime directory
# as evidence, which means clearing RUNTIME_DIR so the EXIT trap spares it.
publish() {
  local prefix=$1 status=$2 start=$3 text=$4
  printf '%s' "$text" > "$prefix.out"
  elapsed "$start" > "$prefix.time"
  if [[ -n $RUNTIME_DIR ]]; then
    if ((status == 0)); then
      rm -rf "$RUNTIME_DIR"
    else
      printf '%s\n' "$RUNTIME_DIR" > "$prefix.dir"
    fi
    RUNTIME_DIR=
  fi
  printf '%s\n' "$status" > "$prefix.status"
}

report_one() {
  local name=$1 prefix=$RESULT_DIR/$name
  local status=1 text= duration=0.00s dir=
  [[ -f $prefix.status ]] && status=$(< "$prefix.status")
  [[ -f $prefix.out ]] && text=$(< "$prefix.out")
  [[ -f $prefix.time ]] && duration=$(< "$prefix.time")
  DURATION[$name]=${duration%s}
  if ((status == 0)); then
    row PASS "$name" "$duration" "$text"
    passed=$((passed + 1))
  else
    row FAIL "$name" "$duration" "$text"
    FAILED_NAMES+=("$name")
    [[ -f $prefix.dir ]] && dir=$(< "$prefix.dir")
    KEPT_DIRS+=("$dir")
  fi
  rm -f "$prefix.status" "$prefix.out" "$prefix.time" "$prefix.dir"
}

# `# harness: alone` runs a check after all others and by itself, for one that holds real time to an upper limit: beside
# other checks it would measure how busy the machine is.
declare -A ALONE=()
while read -r name; do
  ALONE[$name]=1
done < <(
  for name in "${SELECTED[@]}"; do
    printf '%s\n' "$CHECKS_DIR/$name.sh"
  done | xargs awk 'FNR <= 12 && $0 == "# harness: alone" { print FILENAME }' | sed "s|^$CHECKS_DIR/||; s|\.sh$||"
)

# Dispatched but without a verdict yet. This is what the pool bounds, and it
# counts finished-not-yet-reported workers as free: reporting is ordered by
# declaration so the output is stable, while execution is not.
running_count() {
  local name count=0
  for name in "${!WORKER_PID[@]}"; do
    [[ -f $RESULT_DIR/$name.status ]] || count=$((count + 1))
  done
  echo "$count"
}

# A worker that died without publishing (SIGKILL, or a bash failure inside
# run_one) would otherwise leave the pool waiting on a child that no longer
# exists, so give it a verdict of its own.
fail_unpublished() {
  local name
  for name in "${!WORKER_PID[@]}"; do
    [[ -f $RESULT_DIR/$name.status ]] && continue
    printf '%s' "worker exited without a verdict" > "$RESULT_DIR/$name.out"
    printf '0.00s' > "$RESULT_DIR/$name.time"
    printf '1\n' > "$RESULT_DIR/$name.status"
  done
}

terminate_workers() {
  local name
  for name in "${!WORKER_PID[@]}"; do
    kill -TERM "${WORKER_PID[$name]}" 2>/dev/null || true
  done
  for name in "${!WORKER_PID[@]}"; do
    wait "${WORKER_PID[$name]}" 2>/dev/null || true
  done
  WORKER_PID=()
}

suite_cleanup() {
  terminate_workers
  cleanup
  [[ -n $RESULT_DIR && -d $RESULT_DIR ]] && rm -rf "$RESULT_DIR"
  RESULT_DIR=
}
trap suite_cleanup EXIT

RESULT_DIR=$(mktemp -d /tmp/umv-results.XXXXXXXX)
for name in "${SELECTED[@]}"; do
  mkdir -p "$(dirname "$RESULT_DIR/$name")"
done
declare -A WORKER_PID=()
DISPATCHED=0
REPORTED=0

# Seconds per check from earlier runs, one "name seconds" line each. Checks this run did not select keep their entry;
# checks that no longer exist lose it.
DURATIONS_FILE=${CHECK_DURATIONS_FILE:-$BINARY_DIR/tests/check-durations}
declare -A DURATION=()
if [[ -r $DURATIONS_FILE ]]; then
  while read -r name seconds; do
    [[ -n $name && $seconds =~ ^[0-9]+(\.[0-9]+)?$ ]] && DURATION[$name]=$seconds
  done < "$DURATIONS_FILE"
fi
# A check with no recorded duration may be slow, so it starts with the slowest.
mapfile -t DISPATCH_ORDER < <(
  for name in "${SELECTED[@]}"; do
    printf '%s %s %s\n' "${ALONE[$name]:-0}" "${DURATION[$name]:-999999}" "$name"
  done | sort -s -k1,1n -k2,2gr | cut -d' ' -f3
)

save_durations() {
  local name
  for name in "${!DURATION[@]}"; do
    [[ -f $CHECKS_DIR/$name.sh ]] && printf '%s %s\n' "$name" "${DURATION[$name]}"
  done | sort > "$DURATIONS_FILE.tmp" 2>/dev/null && mv "$DURATIONS_FILE.tmp" "$DURATIONS_FILE" 2>/dev/null || true
}

# Seconds a check may take before the summary names it. A check over it is a candidate for the animation clock or a
# split, not a failure.
CHECK_BUDGET=${CHECK_BUDGET:-8}

print_over_budget() {
  local line
  line=$(
    for name in "${SELECTED[@]}"; do
      printf '%s %s\n' "${DURATION[$name]:-0}" "$name"
    done | sort -k1,1gr | awk -v budget="$CHECK_BUDGET" '$1 > budget { printf "%s%s %ss", (n++ ? " · " : ""), $2, $1 }'
  )
  [[ -z $line ]] && return 0
  printf '%s\n' "  ${C_RUN}over the ${CHECK_BUDGET}s budget: ${line}${C_OFF}"
}

# The slowest checks of this run, so growth shows up when it happens.
print_slowest() {
  ((${#SELECTED[@]} < 10)) && return 0
  local line
  line=$(
    for name in "${SELECTED[@]}"; do
      printf '%s %s\n' "${DURATION[$name]:-0}" "$name"
    done | sort -k1,1gr | awk 'NR <= 5 { printf "%s%s %ss", (NR > 1 ? " · " : ""), $2, $1 }'
  )
  printf '%s\n' "  ${C_DIM}slowest: ${line}${C_OFF}"
}

header
suite_start=$(now_us)
passed=0
FAILED_NAMES=()

while ((REPORTED < ${#SELECTED[@]})); do
  while ((DISPATCHED < ${#SELECTED[@]})); do
    name=${DISPATCH_ORDER[DISPATCHED]}
    (($(running_count) < (${ALONE[$name]:-0} ? 1 : JOBS))) || break
    # With one worker the live row is the progress indicator. With more it would
    # be a lie, because several checks are in flight at once.
    ((JOBS == 1)) && start_row "$name"
    run_one "$name" "$RESULT_DIR/$name" &
    WORKER_PID[$name]=$!
    DISPATCHED=$((DISPATCHED + 1))
  done

  while ((REPORTED < ${#SELECTED[@]})) && [[ -f $RESULT_DIR/${SELECTED[REPORTED]}.status ]]; do
    name=${SELECTED[REPORTED]}
    wait "${WORKER_PID[$name]}" 2>/dev/null || true
    unset "WORKER_PID[$name]"
    report_one "$name"
    REPORTED=$((REPORTED + 1))
  done
  ((REPORTED >= ${#SELECTED[@]})) && break

  # Nothing new to report: block until some worker exits rather than polling.
  # Each call reaps at most one child, so this always makes progress.
  wait_status=0
  wait -n 2>/dev/null || wait_status=$?
  ((wait_status == 127)) && fail_unpublished
done

failed=${#FAILED_NAMES[@]}
total_time=$(elapsed "$suite_start")
save_durations
printf '\n'
print_slowest
print_over_budget
if ((failed > 0)); then
  printf '%s\n' "  ${C_FAIL}${C_BOLD}${failed} failed${C_OFF} ${C_DIM}·${C_OFF} $passed passed ${C_DIM}·${C_OFF} ${C_DIM}${total_time}${C_OFF}"
  for index in "${!FAILED_NAMES[@]}"; do
    printf '%s\n' "    ${C_FAIL}·${C_OFF} ${FAILED_NAMES[index]} ${C_DIM}(${KEPT_DIRS[index]})${C_OFF}"
  done
  printf '%s\n' "  ${C_DIM}each directory holds that check's compositor.log, config, and client logs${C_OFF}"
  exit 1
fi
printf '%s\n' "  ${C_PASS}${C_BOLD}${passed} passed${C_OFF} ${C_DIM}·${C_OFF} ${C_DIM}${total_time}${C_OFF}"
