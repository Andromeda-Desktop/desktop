# Sourced by the E2E scripts: a contained headless Andromeda session with the Noctalia fork running inside it.
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P) # canonical: --trust-binary "$ROOT/" matches /proc/<pid>/exe
ANDROMEDA=${ANDROMEDA:-$ROOT/compositor/build-debug/andromeda}
# `just build shell` builds build-f7; build-debug is the CI container's build.
if [[ -z ${NOCTALIA:-} ]]; then
  NOCTALIA=$ROOT/shell/build-f7/andromeda-shell
  [[ -x $NOCTALIA ]] || NOCTALIA=$ROOT/shell/build-debug/andromeda-shell
fi
DESKTOP_CLIENT=${DESKTOP_CLIENT:-$ROOT/compositor/build-debug/tests/desktop-client}
# Files' own preview helper, never the installed one, so a test runs the helper its Files build speaks to.
export ANDROMEDA_PREVIEW_HELPER=${ANDROMEDA_PREVIEW_HELPER:-$ROOT/apps/files/build/subprojects/andromeda-preview/andromeda-preview-helper}
# tesseract's threads wait for each other in busy loops: on a loaded machine with four CPUs a screenshot took it over
# 100 seconds, and half a second with one thread.
export OMP_THREAD_LIMIT=1
# A runner without a language reads text as ASCII, and wtype refuses to type anything else.
[[ $(locale charmap 2> /dev/null) == UTF-8 ]] || export LC_ALL=C.UTF-8
RUNTIME=$(mktemp -d /tmp/dsk.XXXX)
source "$ROOT/tests/headless.sh"
trap rm_runtime EXIT

# boot_headless OUTPUTS [layered]: start Andromeda with that many headless outputs; its log goes to $OUT/andromeda.log. The private
# bus is its session and system bus, so the host's power profile, keymap and logind never reach a test.
# SLEEP_ON_TEST_BUS=1: the compositor holds the logind sleep it follows on the private bus.
boot_headless() {
  # A subshell drops the EXIT trap and owns its own jobs: stop them when it exits, or they outlive the test.
  [[ $BASHPID == "$$" ]] || trap 'kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null' EXIT
  mkdir -p "$OUT" "$RUNTIME/home/.config/andromeda/shell"
  # No first-run wizard: it takes the keyboard from the window under test. No greeter sync: it runs pkexec and
  # writes the test's look into the real greeter of this machine.
  printf '[plugins]\nauto_update = "none"\n\n[shell]\nsetup_wizard_enabled = false\n\n[shell.greeter_sync]\nauto_sync = false\n' \
    > "$RUNTIME/home/.config/andromeda/shell/config.toml"
  # AUTOSTART: TOML string items, for a test that needs a client the compositor spawns itself.
  printf '[general]\nautostart = [%s]\n' "${AUTOSTART:-}" > "$RUNTIME/andromeda.toml"
  # One private bus for the whole session: apps the compositor spawns reach the shell on it, as in a real session.
  dbus-daemon --config-file="${PRIVATE_BUS_CONFIG:-$ROOT/tests/e2e/private-bus.conf}" --nofork --print-address=3 3> "$RUNTIME/bus.address" &
  poll_for 5 test -s "$RUNTIME/bus.address" || { echo "dbus-daemon did not start" >&2; exit 1; }
  BUS_ADDRESS=$(head -n 1 "$RUNTIME/bus.address")
  # NESTED_PARENT (a parent Wayland socket path): one output as a window on that session, with its GPU and vsync.
  local nested=() session_bus=$BUS_ADDRESS
  [[ -n ${NESTED_PARENT:-} ]] && nested=(WLR_BACKENDS=wayland "WAYLAND_DISPLAY=$NESTED_PARENT")
  local config="$RUNTIME/andromeda.toml" config_env=()
  if [[ ${2:-} == layered ]]; then
    # Without -c the compositor reads the packaged shortcuts and the private XDG root.
    ln "$config" "$RUNTIME/home/.config/andromeda/config.toml"
    config=""
    config_env=("XDG_CONFIG_HOME=$RUNTIME/home/.config")
  fi
  # A test that links $RUNTIME/bus to the real user bus gives the compositor the real systemd user manager.
  [[ -S $RUNTIME/bus ]] && session_bus=unix:path=$RUNTIME/bus
  headless_compositor "$RUNTIME" "$1" "$config" "${config_env[@]}" DBUS_SESSION_BUS_ADDRESS="$session_bus" \
    DBUS_SYSTEM_BUS_ADDRESS="$BUS_ADDRESS" XDG_STATE_HOME="$RUNTIME/home/.local/state" \
    ${SLEEP_ON_TEST_BUS:+ANDROMEDA_TEST_SLEEP_HOLD=1} "${nested[@]}" > "$OUT/andromeda.log" 2>&1 &
  # The IPC socket comes after the Wayland socket (server.cpp creates Ipc later); `msg` needs it.
  wait_compositor $! "$RUNTIME/andromeda-wayland-0.sock" 5 ||
    { echo "andromeda did not start" >&2; tail -n 20 "$OUT/andromeda.log" >&2; exit 1; }
}

# measured_at_scale_1: the shell's interface size a test's click positions were measured at, not the default one.
measured_at_scale_1() { printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"; }

# rm_runtime: deletes $RUNTIME in a cleanup trap. Helpers the private bus started (thumbnailers, previews) can
# outlive the kill by a moment and write into it, so a failed delete tries again for up to 2 s.
rm_runtime() {
  # A script that sets its own trap still stops the compositor and the clients it started.
  kill $(jobs -p) 2> /dev/null || true
  wait 2> /dev/null
  poll_for 2 rm -rf "$RUNTIME" 2> /dev/null || rm -rf "$RUNTIME"
}

# run CMD...: run inside the session. A private HOME keeps Noctalia's theme templates and gsettings writes out of the
# real user config.
run() { in_session command "$@"; }
# spawn CMD...: run CMD inside the session in the background, with $! the PID of CMD itself. A script forks for a
# backgrounded function, so after `run CMD &` the $! is a bash subshell and a kill of it leaves CMD running. CMD is
# then this shell's child: kill -0 and `wait.sh --pid` see it until `wait` reaps it.
spawn() { (in_session exec "$@") & }
in_session() { # command|exec CMD...
  "$1" env -u DISPLAY -u DBUS_SESSION_BUS_ADDRESS -u XDG_CONFIG_HOME -u XDG_DATA_HOME -u XDG_STATE_HOME -u XDG_CACHE_HOME HOME="$RUNTIME/home" \
    XDG_RUNTIME_DIR="$RUNTIME" WAYLAND_DISPLAY=wayland-0 ANDROMEDA_SOCKET="$RUNTIME/andromeda-wayland-0.sock" "${@:2}"
}

# same_shot A B: equal but for one step in a channel. A grab makes the compositor draw again, and glass can round
# differently in that frame.
same_shot() {
  cmp -s "$1" "$2" || python3 -I -c '
import sys
from PIL import Image, ImageChops
a, b = (Image.open(p).convert("RGB") for p in sys.argv[1:])
sys.exit(a.size != b.size or max(hi for _, hi in ImageChops.difference(a, b).getextrema()) > 1)' "$1" "$2"
}
export -f same_shot

# stable_grim [-g GEOMETRY] FILE: shoot once two grabs 0.2 to 0.7 s apart are the same (fades settle). The pause grows
# from try to try: with one length, a slow computer's grabs can fall in step with a blinking caret and always differ.
# Exported into with_noctalia.
stable_grim() {
  local g=() try
  [[ $1 == -g ]] && { g=(-g "$2"); shift 2; }
  for try in {0..24}; do
    grim "${g[@]}" "$1.prev"; sleep "0.$((2 + try % 6))"; grim "${g[@]}" "$1"
    same_shot "$1.prev" "$1" && { rm -f "$1.prev"; return 0; }
  done
  echo "FAIL: the screen did not settle for $1"
  exit 1
}
export -f stable_grim

# settle_shell: the shell has handled every earlier request and the compositor has drawn its frames.
settle_shell() { "$NOCTALIA" msg status > /dev/null; "$ANDROMEDA" settle > /dev/null; }
export -f settle_shell

# open_launcher [TEXT]: a fresh launcher with TEXT in its field, drawn and ready for keys. An open first asks which
# output has the focus, so a key sent right after `panel-open` can come before the launcher is there.
open_launcher() {
  no_panel() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select(.namespace? == \"andromeda-panel\" and .mapped == true)] | length == 0" > /dev/null; }
  drawn() { (($(grep -c "panel \"launcher\" open to first frame" "$OUT/noctalia.log") > $1)); }
  local before
  "$NOCTALIA" msg panel-close > /dev/null 2>&1 || true
  wait_for "the last panel did not close" no_panel
  before=$(grep -c "panel \"launcher\" open to first frame" "$OUT/noctalia.log" || true)
  "$NOCTALIA" msg panel-open launcher "${1:-}" > /dev/null
  wait_for "the launcher did not draw" drawn "$before"
  settle_shell
}
export -f open_launcher

# Shelf's test instrumentation projects control hits through a nominal card origin. A compositor-assigned
# backing slot can shift the actual layer due to reserved edges, so replay input in mapped coordinates.
shelf_mapped_point() {
  local log=$1 x=$2 y=$3 nx ny lx ly surface sx sy
  read -r nx ny lx ly <<< "$(awk '$1 == "shelf" && $2 == "origin" {print $3, $4, $5, $6}' "$log" | tail -1)"
  [[ -n $ly ]] || return 1
  surface=$("$ANDROMEDA" layers --json | jq -cer '[.[] | select(.mapped and .namespace == "andromeda-panel")] | last // empty') || return 1
  read -r sx sy <<< "$(jq -r '[.x, .y] | @tsv' <<< "$surface")"
  printf '%d %d\n' "$((x+sx+lx-nx))" "$((y+sy+ly-ny))"
}
export -f shelf_mapped_point

# settle: what slides in an app moves on after the compositor has drawn everything it got: the app's log has to be still
# too. The script's mark prints that log's length.
log_still() { local n; n=$(mark); sleep 0.2; [[ $(mark) -eq $n ]]; }
settle() { run "$ANDROMEDA" settle > /dev/null; poll_for 5 log_still || fail "the app does not come to rest"; }

# shot NAME: save $OUT/NAME.png once the compositor has settled.
shot() { run "$ANDROMEDA" settle > /dev/null; run grim "$OUT/$1.png"; }

# start_andromeda_system: start andromeda-system on the private system bus (sets $system). Exported into with_noctalia.
export ANDROMEDA_SYSTEM=${ANDROMEDA_SYSTEM:-$ROOT/system/target/debug/andromeda-system}
start_andromeda_system() {
  ANDROMEDA_SYSTEM_TEST=1 "$ANDROMEDA_SYSTEM" > "$OUT/system.log" 2>&1 &
  system=$!
  poll_for 10 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.andromeda.System1 > /dev/null 2>&1 && return 0
  echo "FAIL: andromeda-system did not own org.andromeda.System1: $(cat "$OUT/system.log")"
  exit 1
}
export -f start_andromeda_system

# start_a11y_bus: assistive technology is on, so press works. Call it in $BEFORE_NOCTALIA. The private bus has no
# service files, and at-spi-bus-launcher needs systemd socket activation: this starts an accessibility bus (it activates
# at-spi2-registryd) and a stand-in org.a11y.Bus.
export A11Y_DIR=$ROOT/tests/e2e
start_a11y_bus() {
  dbus-daemon --config-file=/usr/share/defaults/at-spi2/accessibility.conf --nofork --print-address=3 \
    3> "$RUNTIME/a11y-address" > "$OUT/at-spi.log" 2>&1 &
  poll_for 5 test -s "$RUNTIME/a11y-address" || true
  python3 -I "$A11Y_DIR/a11y_bus_mock.py" "$(head -n1 "$RUNTIME/a11y-address")" >> "$OUT/at-spi.log" 2>&1 &
  poll_for 5 gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress > /dev/null 2>&1 || true
}
# press NAME: does what the control called NAME does, wherever the layout has it. Waits up to 10 s for it to show.
press() { python3 -I "$A11Y_DIR/a11y_press.py" "$1" "$OUT/tree.txt" || exit 1; settle_shell; }
export -f start_a11y_bus press

source "$ROOT/tests/e2e/wait.sh"

# Skips where every CPU has the same top speed. It reads the hardware, not the compositor's answer, so that a broken
# detection still fails.
require_efficiency_cores() {
  local speeds
  speeds=$(cat /sys/devices/system/cpu/cpu[0-9]*/cpufreq/cpuinfo_max_freq 2> /dev/null | sort -u | wc -l) || true
  ((speeds > 1)) || { echo "SKIP: this processor has no efficiency cores"; exit 77; }
}

require_user_manager() {
  env -u DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR="$1" systemctl --user show-environment > /dev/null 2>&1 && return 0
  echo "SKIP: no systemd user manager answers in $1 (real transient cgroups required)"
  exit 77
}

# install_wallpaper_app: the shell opens Wallpaper, a process of its own, through its desktop entry; this one starts
# this tree's build. Call after boot_headless and before the shell starts.
install_wallpaper_app() {
  local app=${WALLPAPER:-$ROOT/apps/wallpaper/build/andromeda-wallpaper}
  [[ -x $app ]] || { echo "build the Wallpaper app first: just build wallpaper" >&2; exit 1; }
  mkdir -p "$RUNTIME/home/.local/share/applications"
  sed "s|^Exec=.*|Exec=$app|" "$ROOT/apps/wallpaper/data/dev.andromeda.Wallpaper.desktop" \
    > "$RUNTIME/home/.local/share/applications/dev.andromeda.Wallpaper.desktop"
}

# settle_wallpaper: the app has handled what reached it before (a ping is answered in order), then as settle_shell.
settle_wallpaper() {
  settle_shell
  busctl --address="$DBUS_SESSION_BUS_ADDRESS" call dev.andromeda.Wallpaper /dev/andromeda/Wallpaper \
    org.freedesktop.DBus.Peer Ping > /dev/null 2>&1 || true
  settle_shell
}
# wallpaper_exited: the app's process has left the bus, so the next open starts a new one.
wallpaper_exited() { ! busctl --address="$DBUS_SESSION_BUS_ADDRESS" status dev.andromeda.Wallpaper > /dev/null 2>&1; }
export -f settle_wallpaper wallpaper_exited

# with_noctalia SCRIPT: run a bash script while Noctalia runs on the session's private bus, used as both session and
# system bus so the test shell never reaches the real BlueZ, NetworkManager, or logind. The script sees $NOCTALIA, $OUT,
# $ANDROMEDA, $DESKTOP_CLIENT, and $RUNTIME, and Noctalia is answering IPC when it starts. $BEFORE_NOCTALIA runs on
# that bus before Noctalia starts (for a mock service the shell must find at startup). A control that shows and has no
# name or role for assistive technology fails the script.
with_noctalia() {
  run env DESK_A11Y_STRICT=1 NOCTALIA="$NOCTALIA" OUT="$OUT" BEFORE_NOCTALIA="${BEFORE_NOCTALIA:-}" ANDROMEDA="$ANDROMEDA" DESKTOP_CLIENT="$DESKTOP_CLIENT" RUNTIME="$RUNTIME" \
    DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" bash -c '
      set -euo pipefail
      export DBUS_SYSTEM_BUS_ADDRESS=$DBUS_SESSION_BUS_ADDRESS
      trap '"'"'kill $(jobs -p) 2>/dev/null || true; wait'"'"' EXIT
      eval "${BEFORE_NOCTALIA:-}"
      "$NOCTALIA" > "$OUT/noctalia.log" 2>&1 &
      poll_for 10 "$NOCTALIA" msg settings-close > /dev/null 2>&1 || true
      # The bar reserves its edge when it maps and moves windows aside: a window position read before then is stale.
      bar_mapped() { "$ANDROMEDA" layers --json 2> /dev/null | jq -e "[.. | objects | select((.namespace? // \"\") | startswith(\"andromeda-bar\")) | select(.mapped == true)] | length > 0" > /dev/null; }
      poll_for 5 bar_mapped || true
      # Without a GPU the first frames compile their shaders for seconds, and no other request is answered meanwhile.
      "$ANDROMEDA" settle > /dev/null 2>&1 || true
      eval "$1"
    ' _ "$1"
  # DESK_LAYOUT_STRICT=1, set by the script: the shell looks for these.
  if [[ -n ${DESK_LAYOUT_STRICT:-} ]] && grep -h "layout strict:" "$OUT/noctalia.log"; then
    echo "FAIL: these are cut off or lie over each other (cutContent in render/scene/cut_content.h)" >&2
    return 1
  fi
  if grep -h "a11y strict:" "$OUT/noctalia.log"; then
    echo "FAIL: a screen reader cannot tell these controls (accessibleGaps in render/scene/accessible.h)" >&2
    return 1
  fi
}
