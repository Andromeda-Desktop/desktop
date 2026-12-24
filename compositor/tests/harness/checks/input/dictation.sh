#!/usr/bin/env bash
# dsk_shell_v1 voice typing: the words reach the focused text field and leave it with the focus, wait while the input
# method composes, stay out of password fields, reach a window without text input as keys, and Escape, the lock and a
# shell that goes away end the dictation with nothing left in the field.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_ESC=1 KEY_A=30 KEY_B=48
readonly INPUT_METHOD="${ANDROMEDA_INPUT_METHOD_CLIENT:-./build-debug/tests/input-method-client}"
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/dictation-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/dictation-shell-control"
readonly IM_LOG="$ANDROMEDA_RUNTIME_DIR/dictation-input-method.log"
readonly IM_FIFO="$ANDROMEDA_RUNTIME_DIR/dictation-input-method-control"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/dictation-lock.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/dictation-lock-control"

window_log() { echo "$ANDROMEDA_RUNTIME_DIR/dictation-$1.log"; }
# open_window NAME [VAR=VALUE...]: a window that takes the focus.
open_window() {
  local name=$1
  shift
  env "$@" "$OBSERVER" "dictation-$name" > "$(window_log "$name")" 2>&1 &
  await_active "dictation-$name"
}
shell() { echo "$1" >&"$shell_fd"; }
im() { echo "$1" >&"$im_fd"; }
last() { grep "^$2" "$1" | tail -n 1 || true; }
# await_last FILE PREFIX LINE LABEL: the newest line with PREFIX is LINE.
await_last() {
  local got=
  for _ in $(seq 100); do
    got=$(last "$1" "$2")
    [[ $got == "$3" ]] && return 0
    sleep 0.05
  done
  echo "$4: the last '$2' is '$got', expected '$3'"
  exit 1
}
await_state() { await_last "$SHELL_LOG" dictation-state "dictation-state $1" "$2"; }
await_preedit() { await_last "$(window_log "$1")" text-input-preedit "text-input-preedit '$2'" "$3"; }
commits() { grep '^text-input-commit-string' "$(window_log "$1")" | tr '\n' ' ' || true; }
# The preedit was removed while the field still had the focus.
removed_before_leave() {
  awk '/^text-input-preedit/ { shown = $0 } /^text-input-leave/ { left = shown; exit }
    END { exit left != "text-input-preedit \047\047" }' "$(window_log "$1")"
}

mkfifo "$SHELL_FIFO" "$IM_FIFO" "$LOCK_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=14 "$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
shell_pid=$!
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

# No input method: the dictation itself enters the text input.
open_window first ENABLE_TEXT_INPUT=1
shell dictate-start
await_state 1 "started on a text field"
shell "dictate-preedit hel"
await_preedit first hel "the running words"
shell "dictate-commit hello"
await_lines "$(window_log first)" "text-input-commit-string 'hello'" 1
await_preedit first "" "after the final words"
shell "dictate-preedit wor"
await_preedit first wor "the next running words"
shell dictate-start
await_preedit first "" "a second start"
await_lines "$SHELL_LOG" "dictation-state 1" 2

shell "dictate-preedit wor"
await_preedit first wor "before the focus moves"
open_window second ENABLE_TEXT_INPUT=1
await_lines "$(window_log first)" text-input-leave 1
if ! removed_before_leave first; then
  echo "the preedit stayed in the window that lost the focus: $(tr '\n' '|' < "$(window_log first)")"
  exit 1
fi
# Ready for the third time: the start, the second start and now the new field.
await_lines "$SHELL_LOG" "dictation-state 1" 3
shell "dictate-preedit world"
await_preedit second world "the new field"

"$ANDROMEDA" seat-key-test tap "$KEY_ESC" > /dev/null
await_state 0 "after Escape"
await_preedit second "" "after Escape"
if grep -q "^keyboard-key code=$KEY_ESC " "$(window_log second)"; then
  echo "the window got the Escape that ended the dictation"
  exit 1
fi

"$INPUT_METHOD" scripted < "$IM_FIFO" > "$IM_LOG" 2>&1 &
exec {im_fd}> "$IM_FIFO"
shell dictate-start
await_state 1 "beside the input method"
await_lines "$IM_LOG" activated 1
im "preedit ni"
await_state 4 "while the input method composes"
await_preedit second ni "the input method's preedit"
shell "dictate-commit dropped"
# The shell's own insert_text shows the compositor has read the request above before the input method commits.
shell "insert read"
await_lines "$(window_log second)" "text-input-commit-string 'read'" 1
im "commit NI"
await_state 1 "after composing"
await_lines "$(window_log second)" "text-input-commit-string 'NI'" 1
shell "dictate-commit after"
await_lines "$(window_log second)" "text-input-commit-string 'after'" 1
if [[ $(commits second) != "text-input-commit-string 'read' text-input-commit-string 'NI' text-input-commit-string 'after' " ]]; then
  echo "words sent while composing arrived: $(commits second)"
  exit 1
fi

open_window password ENABLE_TEXT_INPUT=1 TEXT_INPUT_PURPOSE=8
await_state 3 "in a password field"
shell "dictate-preedit secret"
shell "dictate-commit secret"
shell dictate-end
await_state 0 "after dictate_end"
shell "insert marker"
await_lines "$(window_log password)" "text-input-commit-string 'marker'" 1
if [[ $(commits password) != "text-input-commit-string 'marker' " ]] || grep -q secret "$(window_log password)"; then
  echo "a password field got dictated words: $(tr '\n' '|' < "$(window_log password)")"
  exit 1
fi

open_window keys
shell dictate-start
await_state 5 "on a window without text input"
shell "dictate-preedit x"
shell "dictate-commit ab"
await_lines "$(window_log keys)" "keyboard-key code=$KEY_B state=released" 1
if [[ $(grep -c "^keyboard-key code=$KEY_A state=pressed" "$(window_log keys)") != 1 ]]; then
  echo "the final words did not arrive as keys: $(tr '\n' '|' < "$(window_log keys)")"
  exit 1
fi

# Another window of the same kind is a new target: the state is sent again.
keys_states=$(grep -c '^dictation-state 5$' "$SHELL_LOG")
open_window more-keys
await_lines "$SHELL_LOG" "dictation-state 5" $((keys_states + 1))

"$ANDROMEDA_LOCK_CLIENT" < "$LOCK_FIFO" > "$LOCK_LOG" 2>&1 &
lock_pid=$!
exec {lock_fd}> "$LOCK_FIFO"
await_events "$LOCK_LOG" locked 1 "the lock"
await_state 0 "locked"
states=$(grep -c '^dictation-state' "$SHELL_LOG")
shell dictate-start
await_lines "$SHELL_LOG" dictation-state $((states + 1))
await_state 0 "started on the lock screen"
echo unlock >&"$lock_fd"
wait "$lock_pid"

open_window last ENABLE_TEXT_INPUT=1
shell dictate-start
await_state 1 "after the lock"
# The recognizer starts each text with a space (the second one here): the first words into a field that shows nothing
# before the cursor lose it, later ones keep it, and words after other text keep it from the first.
shell "dictate-preedit  bye"
await_preedit last bye "the first words of a run"
shell "dictate-commit  bye"
await_lines "$(window_log last)" "text-input-commit-string 'bye'" 1
shell "dictate-preedit  now"
await_preedit last " now" "the words after them"
ready=$(grep -c '^dictation-state 1$' "$SHELL_LOG")
open_window written ENABLE_TEXT_INPUT=1 TEXT_INPUT_LATE_STATE=1
await_lines "$SHELL_LOG" "dictation-state 1" $((ready + 1))
shell "dictate-preedit  more"
await_preedit written " more" "after the text before the cursor"
kill "$shell_pid"
await_preedit written "" "the shell went away"
echo "dictated words reach only the field that has the focus, and every end of a dictation leaves it clean"
