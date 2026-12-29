#!/usr/bin/env bash
# input.accessibility.large_text: Super+Ctrl held over a resting pointer asks the shell for the text there; declined or
# unanswered, the picture is magnified. A Super+Ctrl shortcut still runs, the launcher stays shut, and a focused
# password field, the magnifier and the setting off leave the picture alone.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_T=20 KEY_LEFTCTRL=29 KEY_LEFTMETA=125
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/large-text-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/large-text-shell-control"
readonly MARK="$ANDROMEDA_RUNTIME_DIR/large-text-binds"
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

: > "$MARK"
cat >> "$ANDROMEDA_CONFIG" <<EOF

[animation]
enabled = false

[keybinds]
"Super" = "spawn:echo tap >> $MARK"
"Mod+Ctrl+T" = "spawn:echo chord >> $MARK"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

key() { "$ANDROMEDA" seat-key-test "$1" "$2" > /dev/null; }
hold() {
  key press "$KEY_LEFTMETA"
  key press "$KEY_LEFTCTRL"
}
release() {
  key release "$KEY_LEFTCTRL"
  key release "$KEY_LEFTMETA"
}
shell() { echo "$1" >&"$shell_fd"; }
asks() { grep -c '^large-text serial=' "$SHELL_LOG" || true; }
last_ask() { grep '^large-text serial=' "$SHELL_LOG" | tail -n 1; }
answer() {
  local serial
  serial=$(last_ask | sed 's/.*serial=\([0-9]*\) .*/\1/')
  shell "large-text-answer $serial $1"
}
zoom_is() { "$ANDROMEDA" zoom --json | jq -e ".[0] | $1" > /dev/null; }
await_zoom() {
  for _ in $(seq 60); do
    zoom_is "$1" && return 0
    sleep 0.05
  done
  echo "$2: $("$ANDROMEDA" zoom --json)"
  exit 1
}
readonly LENS='.factor == 2.5 and .lens != null' PLAIN='.factor == 1'
setting() {
  "$DESKTOP" settings-set "input.accessibility.$1" "$2"
  for _ in $(seq 60); do
    "$DESKTOP" settings-state | grep "^input\.accessibility\.$1=$2" > /dev/null && return 0
    sleep 0.05
  done
  echo "input.accessibility.$1 never became $2"
  exit 1
}
origin() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | "\(.x) \(.y)"'; }
# Point 100,80 of the window with this title.
point_at() {
  local x y
  read -r x y < <(origin "$1")
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 move $((x + 100)) $((y + 80)) > /dev/null
}

mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=17 "$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
setting large_text true
ENABLE_TEXT_INPUT=1 "$OBSERVER" large-text-window > "$ANDROMEDA_RUNTIME_DIR/large-text-window.log" 2>&1 &
await_active large-text-window
point_at large-text-window

hold
await_lines "$SHELL_LOG" "large-text serial=" 1
if [[ $(last_ask) != *" title=large-text-window at=100,80 "* ]]; then
  echo "the shell was asked about the wrong place: $(last_ask)"
  exit 1
fi
answer 0
await_zoom "$LENS" "the shell had no text"
release
await_lines "$SHELL_LOG" large-text-end 1
await_zoom "$PLAIN" "the keys were released"

hold
await_lines "$SHELL_LOG" "large-text serial=" 2
await_zoom "$LENS" "no answer"
answer 1
await_zoom "$PLAIN" "the late answer showed the text"
release

hold
await_lines "$SHELL_LOG" "large-text serial=" 3
await_zoom "$LENS" "before the shortcut"
key press "$KEY_T"
await_log_count "$MARK" chord 1
await_zoom "$PLAIN" "another key"
key release "$KEY_T"
release
if grep -q tap "$MARK"; then
  echo "releasing Super ran its tap bind"
  exit 1
fi

ENABLE_TEXT_INPUT=1 TEXT_INPUT_PURPOSE=8 "$OBSERVER" large-text-password \
  > "$ANDROMEDA_RUNTIME_DIR/large-text-password.log" 2>&1 &
await_active large-text-password
await_lines "$ANDROMEDA_RUNTIME_DIR/large-text-password.log" text-input-enter 1
point_at large-text-password
before=$(asks)
hold
await_lines "$SHELL_LOG" "large-text serial=" $((before + 1))
sleep 0.3 # real time: past the answer timeout, so a lens would show
if ! zoom_is "$PLAIN"; then
  echo "magnified with a password field focused and no answer: $("$ANDROMEDA" zoom --json)"
  exit 1
fi
answer 0
if ! zoom_is "$PLAIN"; then
  echo "magnified with a password field focused after a declined question: $("$ANDROMEDA" zoom --json)"
  exit 1
fi
release

"$OBSERVER" large-text-plain > "$ANDROMEDA_RUNTIME_DIR/large-text-plain.log" 2>&1 &
await_active large-text-plain
point_at large-text-plain
"$ANDROMEDA" msg zoom-toggle > /dev/null
await_zoom '.factor == 2 and .lens == null' "the magnifier"
before=$(asks)
hold
await_lines "$SHELL_LOG" "large-text serial=" $((before + 1))
answer 0
sleep 0.3 # real time: past the answer timeout, so a lens added to the magnifier would show
if ! zoom_is '.factor == 2 and .lens == null'; then
  echo "the large text changed the magnifier: $("$ANDROMEDA" zoom --json)"
  exit 1
fi
release
"$ANDROMEDA" msg zoom-toggle > /dev/null
await_zoom "$PLAIN" "the magnifier off again"

# Hover click would click with Super and Ctrl held: it waits, and counts again once they are up.
readonly HOVER_LOG="$ANDROMEDA_RUNTIME_DIR/large-text-hover.log"
LOG_POINTER_INPUT=1 "$OBSERVER" large-text-hover > "$HOVER_LOG" 2>&1 &
await_active large-text-hover
read -r x y < <(origin large-text-hover)
setting hover_click_delay 400
setting hover_click true
hold
pointer_hold 1280 720 move $((x + 100)) $((y + 80)) -- move $((x + 200)) $((y + 80)) mark free hold
sleep 0.8 # real time: longer than the click delay, and nothing marks a click that does not come
if grep -q '^pointer-button' "$HOVER_LOG"; then
  echo "hover click clicked while Super and Ctrl were held: $(grep '^pointer-button' "$HOVER_LOG" | tr '\n' '|')"
  exit 1
fi
release
pointer_step free
await_lines "$HOVER_LOG" "pointer-button code=272 state=released" 1
pointer_release
setting hover_click false

setting large_text false
before=$(asks)
hold
sleep 0.5 # real time: the hold timer, were it armed, would have asked by now
if [[ $(asks) != "$before" ]] || ! zoom_is "$PLAIN"; then
  echo "asked with large text off: $(last_ask)"
  exit 1
fi
release
echo "large text asks at each resting place, magnifies when it gets no text, and stays away where it must"
