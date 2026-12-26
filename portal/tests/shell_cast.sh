#!/usr/bin/env bash
# Who may ask this portal for a screen cast: the shell gets the screen or window it names, without the picker, and
# nothing else from the portal; every other caller must be the frontend, also a program that took the shell's bus name;
# a cast ends with its window and its shell.
set -euo pipefail
umask 077

readonly BUILD=$(realpath "${1:?usage: shell_cast.sh ANDROMEDA_BUILD PORTAL_BUILD}")
readonly PORTAL_BUILD=$(realpath "${2:?portal build directory required}")
readonly ANDROMEDA=$BUILD/andromeda
readonly PORTAL=$PORTAL_BUILD/xdg-desktop-portal-andromeda
readonly HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
readonly WAIT=$HERE/../../tools/wait.sh
readonly RUNTIME=$(mktemp -d "${TMPDIR:-/tmp}/andromeda-shell-cast.XXXXXXXX")
PIDS=()
SUCCESS=0
cleanup() {
  local pid
  for pid in "${PIDS[@]}"; do kill "$pid" 2> /dev/null || true; done
  for pid in "${PIDS[@]}"; do wait "$pid" 2> /dev/null || true; done
  if ((SUCCESS)); then rm -rf "$RUNTIME"; else echo "Shell cast logs retained in $RUNTIME"; fi
}
trap cleanup EXIT

for executable in "$ANDROMEDA" "$PORTAL" "$BUILD/tests/unmap-client"; do
  [[ -x $executable ]] || { echo "Missing executable: $executable"; exit 2; }
done
for command in dbus-daemon pipewire jq; do
  command -v "$command" > /dev/null || { echo "Missing test command: $command"; exit 2; }
done

export XDG_RUNTIME_DIR=$RUNTIME XDG_CONFIG_HOME=$RUNTIME/config XDG_DATA_HOME=$RUNTIME/data-home
export XDG_CACHE_HOME=$RUNTIME/cache XDG_STATE_HOME=$RUNTIME/state XDG_DATA_DIRS=$RUNTIME/data
export DBUS_SESSION_BUS_ADDRESS=unix:path=$RUNTIME/bus DBUS_SYSTEM_BUS_ADDRESS=unix:path=$RUNTIME/no-system-bus
export XDG_SESSION_TYPE=wayland PIPEWIRE_RUNTIME_DIR=$RUNTIME PIPEWIRE_REMOTE=pipewire-0
unset DISPLAY WAYLAND_SOCKET NOTIFY_SOCKET SYSTEMD_EXEC_PID PIPEWIRE_CONFIG_DIR PIPEWIRE_CONFIG_NAME
mkdir -p "$XDG_CONFIG_HOME/xdg-desktop-portal-andromeda" "$XDG_DATA_HOME" "$XDG_STATE_HOME"

# The picker counts its runs, so the shell's casts can prove they skipped it.
cat > "$RUNTIME/choose" << CHOOSER
#!/usr/bin/env bash
cat > /dev/null
echo run >> "$RUNTIME/chooser.runs"
printf '%s\n' '{"selections":[{"kind":"monitor","output":"HEADLESS-1"}]}'
CHOOSER
chmod +x "$RUNTIME/choose"
printf '[screencast]\nchooser_cmd = "%s"\n' "$RUNTIME/choose" > "$XDG_CONFIG_HOME/xdg-desktop-portal-andromeda/config.toml"
cat > "$RUNTIME/config.toml" << 'CONFIG'
[general]
xwayland = false
autostart = []
[animation]
enabled = false
[output.HEADLESS-1]
mode = "640x360"
scale = 1
hdr = "off"
CONFIG

# The fake inherited display also prevents global activation-environment updates.
WAYLAND_DISPLAY=shell-cast-isolated-parent WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 \
  "$ANDROMEDA" -c "$RUNTIME/config.toml" --trust-binary "$BUILD/" --trust-binary "$PORTAL_BUILD/" \
  > "$RUNTIME/compositor.log" 2>&1 &
PIDS+=("$!")
export WAYLAND_DISPLAY=wayland-0 ANDROMEDA_SOCKET=$RUNTIME/andromeda-wayland-0.sock
for _ in $(seq 200); do [[ -S $ANDROMEDA_SOCKET ]] && break; sleep 0.025; done
[[ -S $ANDROMEDA_SOCKET ]] || { cat "$RUNTIME/compositor.log"; exit 1; }

"$BUILD/tests/unmap-client" shell-cast 80 80 > "$RUNTIME/window.log" 2>&1 < /dev/null &
readonly WINDOW_PID=$!
PIDS+=("$WINDOW_PID")
"$WAIT" --log "$RUNTIME/window.log" --match mapped --timeout 10 > /dev/null
WINDOW=$("$ANDROMEDA" windows --json | jq -er '.[] | select(.title == "shell-cast") | .id')

dbus-daemon --session --nofork --address="$DBUS_SESSION_BUS_ADDRESS" > "$RUNTIME/bus.log" 2>&1 &
PIDS+=("$!")
pipewire > "$RUNTIME/pipewire.log" 2>&1 &
PIDS+=("$!")
for _ in $(seq 200); do [[ -S $RUNTIME/bus && -S $RUNTIME/pipewire-0 ]] && break; sleep 0.025; done
# The client plays the shell, so its program counts as the shell; a copy of it does not.
PYTHON=$(python3 -c "import os; print(os.path.realpath('/proc/self/exe'))")
readonly PYTHON
cp "$PYTHON" "$RUNTIME/impostor"
"$PORTAL" --trust-shell "$PYTHON" > "$RUNTIME/portal.log" 2>&1 &
PIDS+=("$!")
"$WAIT" --dbus org.freedesktop.impl.portal.desktop.andromeda --timeout 10 > /dev/null ||
  { cat "$RUNTIME/portal.log"; exit 1; }

"$RUNTIME/impostor" -I "$HERE/shell_cast_client.py" impostor
grep -q "refused $RUNTIME/impostor" "$RUNTIME/portal.log" || { echo "FAIL: the refusal is not in the log"; exit 1; }
"$PYTHON" -I "$HERE/shell_cast_client.py" HEADLESS-1 "$RUNTIME/chooser.runs" "$WINDOW" "kill $WINDOW_PID"
SUCCESS=1
