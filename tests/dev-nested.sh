#!/usr/bin/env bash
# A test desktop in a window: the compositor of `just dev-comp`, else of `just build`, else the installed one, and
# build/subprojects/shell with copies of the user's config, a private
# session bus (no clash with the main shell's bus names), the real system bus (Wi-Fi, Bluetooth, battery) and the real
# PipeWire (audio). No backlight control: the nested output is a window.
# Close the window or press Ctrl+C to end it; rerun after a compositor rebuild.
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT/tests/headless.sh"
for built in "$ROOT/compositor/build-live/andromeda" "$ROOT/compositor/build-debug/andromeda" "$(command -v andromeda || true)"; do
  [[ -n ${ANDROMEDA:-} || ! -x $built ]] || ANDROMEDA=$built
done
[[ -n ${ANDROMEDA:-} ]] || { echo "no compositor: run just build first" >&2; exit 1; }
source "$ROOT/tests/bins.sh"
[[ -x $NOCTALIA ]] || { echo "no shell: run just build shell first" >&2; exit 1; }
PARENT=${WAYLAND_DISPLAY:?run this inside a Wayland session}
[[ $PARENT == /* ]] || PARENT=$XDG_RUNTIME_DIR/$PARENT
RUNTIME=$(mktemp -d /tmp/dsk-nested.XXXX)
trap 'kill $(jobs -p) 2>/dev/null || true; wait 2>/dev/null; rm -rf "$RUNTIME"' EXIT

H=$RUNTIME/home
mkdir -p "$H/.config" "$H/.local/state"
mkdir -p "$H/.config/andromeda" "$H/.local/state/andromeda" && cp -r ~/.config/andromeda/shell "$H/.config/andromeda/" 2>/dev/null || true
cp -r ~/.local/state/andromeda/shell "$H/.local/state/andromeda/" 2>/dev/null || true
ln -s ~/Pictures "$H/Pictures"
# The user's settings (glass, dock pins) as a copy; their own apps and icons as links, so the dock and launcher match.
cp ~/.config/andromeda/settings.toml "$H/.config/andromeda/" 2>/dev/null || true
mkdir -p "$H/.local/share"
for dir in applications icons flatpak; do
  [[ -e ~/.local/share/$dir ]] && ln -s ~/.local/share/$dir "$H/.local/share/$dir"
done
# The terminal inside the nested desktop: the dev Andromeda Terminal when built (it is single-instance, so it must be the
# first one on the nested bus), else foot, else the installed Andromeda Terminal. NESTED_TERMINAL picks another.
TERMINAL=${NESTED_TERMINAL:-$([[ -x $TERMINAL_APP ]] && echo "$TERMINAL_APP" || command -v foot || command -v andromeda-terminal || true)}
[[ -n $TERMINAL ]] || { echo "no terminal to open inside the nested desktop (foot or andromeda-terminal)" >&2; exit 1; }
# This build's own launcher files and shell command, the old name included, come first: the installed ones can carry
# another app id or speak to another socket, and then the dock and the launcher open nothing.
mkdir -p "$RUNTIME/bin" "$RUNTIME/share/applications"
ln -s "$NOCTALIA" "$RUNTIME/bin/andromeda-shell"
ln -s "$NOCTALIA" "$RUNTIME/bin/noctalia"
ln -s "$ROOT"/andromeda-ui/assets/*.desktop "$RUNTIME/share/applications/"
# The user's compositor config without its autostart (the shell starts below). The compositor reads settings.toml
# beside its -c config, so the glass style and sliders need a copy there too.
# With no config of the user's, the packaged default (the one the session compositor falls back to).
USER_CONFIG=~/.config/andromeda/config.toml
[[ -f $USER_CONFIG ]] || USER_CONFIG=/usr/share/andromeda/config.toml
[[ -f $USER_CONFIG ]] || USER_CONFIG=$ROOT/compositor/examples/config.toml
sed -e '/^autostart *=/d' "$USER_CONFIG" > "$RUNTIME/andromeda.toml"
cp ~/.config/andromeda/settings.toml "$RUNTIME/" 2>/dev/null || true

headless_compositor "$RUNTIME" 1 "$RUNTIME/andromeda.toml" -uDBUS_SESSION_BUS_ADDRESS WAYLAND_DISPLAY="$PARENT" \
  WLR_BACKENDS=wayland > "$RUNTIME/andromeda.log" 2>&1 &
wait_compositor $! "$RUNTIME/wayland-0" 5 || { echo "andromeda did not start:" >&2; tail -n 20 "$RUNTIME/andromeda.log" >&2; exit 1; }

env -u DISPLAY -u XDG_CONFIG_HOME -u XDG_DATA_HOME -u XDG_STATE_HOME -u XDG_CACHE_HOME HOME="$H" \
  PATH="$RUNTIME/bin:$PATH" XDG_DATA_DIRS="$RUNTIME/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}" \
  XDG_RUNTIME_DIR="$RUNTIME" WAYLAND_DISPLAY=wayland-0 ANDROMEDA_SOCKET="$RUNTIME/andromeda-wayland-0.sock" \
  ANDROMEDA_DEV_TOKENS="$ROOT/protocol/design-tokens.toml" NOCTALIA="$NOCTALIA" LOG="$RUNTIME/noctalia.log" \
  PIPEWIRE_RUNTIME_DIR="$XDG_RUNTIME_DIR" PULSE_SERVER="unix:$XDG_RUNTIME_DIR/pulse/native" \
  TERMINAL="$TERMINAL" dbus-run-session -- bash -c '"$NOCTALIA" > "$LOG" 2>&1 & sleep 2; "$TERMINAL" & wait' &
echo "nested desktop: logs in $RUNTIME (andromeda.log); Ctrl+C ends it"
wait %1
