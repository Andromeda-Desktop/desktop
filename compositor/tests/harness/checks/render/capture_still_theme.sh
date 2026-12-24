#!/usr/bin/env bash
# A theme switch and a still share one freeze: a freeze during a still is answered only after it, and a still asked for
# during a switch waits for the fade, so it shows the new look.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-theme"
readonly LOG="$DIR/still.log"
readonly SHELL_LOG="$DIR/shell.log"
mkdir -p "$DIR"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[colors]
backdrop = "#00FF00FF"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null
backdrop() {
  sed -i "s/^backdrop = .*/backdrop = \"#$1\"/" "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" settle > /dev/null
}
# The colour of one pixel of a PNG, or of the screen.
pixel() { magick "$1" -crop 1x1+40+40 +repage -format '%[hex:u.p{0,0}]' info:; }
screen() {
  grim -o HEADLESS-1 "$DIR/screen.png"
  pixel "$DIR/screen.png"
}
shows() { [[ $(screen) == "$1"* ]]; }

mkfifo "$DIR/shell.fifo" "$DIR/control"
exec {shell}<> "$DIR/shell.fifo"
exec {control}<> "$DIR/control"
DESKTOP_CLIENT_SHELL_VERSION=7 "$ANDROMEDA_DESKTOP_CLIENT" shell-events <&"$shell" > "$SHELL_LOG" 2>&1 &
pids+=($!)
await_lines "$SHELL_LOG" ready 1
STILL_DIR="$DIR" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$LOG" 2>&1 &
pids+=($!)
await_lines "$LOG" 'ready' 1
say() { printf '%s\n' "$*" >&"$control"; }

# A theme switch during a still: the shell's freeze is answered after the still, and holds the screen as it then is.
say still
say "overlay HEADLESS-1"
await_lines "$LOG" 'still 1 done' 1
backdrop 0000FFFF
shows 00FF00 || fail "the still did not hold over a look change: $(screen)"
echo "freeze 1" >&"$shell"
"$ANDROMEDA" settle > /dev/null
grep -q '^frozen 1' "$SHELL_LOG" && fail "a freeze was answered while a still holds the screen"
say destroy
await_lines "$SHELL_LOG" 'frozen 1' 1
backdrop FF0000FF
shows 0000FF || fail "the theme freeze after the still holds $(screen), want the look under the still"
say unoverlay

# A still during a theme switch: nothing until the thaw, then the new look.
echo "freeze 1" >&"$shell"
await_lines "$SHELL_LOG" 'frozen 1' 2
say still
"$ANDROMEDA" settle > /dev/null
grep -q '^still 2 ' "$LOG" && fail "a still was taken during a theme freeze: $(grep '^still 2 ' "$LOG")"
echo "thaw 1" >&"$shell"
await_lines "$LOG" 'still 2 done' 1
held=$(pixel "$DIR/frame-HEADLESS-1.png")
[[ $held == FF0000* ]] || fail "the still after a theme switch holds $held, want the new look"
say destroy
await_lines "$LOG" 'released' 2
await_until 40 0.05 shows FF0000 || fail "the screen did not settle on the new look: $(screen)"
echo "a theme freeze waits for a still, and a still for the theme fade"
