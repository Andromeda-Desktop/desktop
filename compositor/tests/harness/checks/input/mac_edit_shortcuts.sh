#!/usr/bin/env bash
# input.mac_edit_shortcuts: Super+C reaches a window as Ctrl+C and Super+Shift+Z as Ctrl+Shift+Z, a terminal gets
# Ctrl+Shift+C, and the window ends each chord with the real modifier state. Off, Super+C passes unchanged.
# harness: keyboard=none
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly KEY_C=46
readonly KEY_Z=44
readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

setting_is() {
  for _ in $(seq 40); do
    [[ $("$DESKTOP" settings-state | grep "^$1=" | cut -d= -f2- | sed 's/ customized$//') == "$2" ]] && return 0
    sleep 0.1
  done
  echo "$1 never became $2: $("$DESKTOP" settings-state | grep "^$1=")"
  return 1
}

# Prints the modifier mask before the press of `code`, then the mask after its release: "<before> <after>".
chord_masks() {
  awk -v code="$2" '
    /^keyboard-modifiers/ { split($2, d, "="); mask = d[2]; if (seen) { print before, mask; exit } }
    $0 == "keyboard-key code=" code " state=pressed" { before = mask }
    $0 == "keyboard-key code=" code " state=released" { seen = 1 }
  ' "$1"
}

# Runs one chord against a fresh window with app id `$1`; sets LOG to the window log.
run_chord() {
  local app_id=$1 mods=$2 key=$3 log="$ANDROMEDA_RUNTIME_DIR/$1-$3-$4.log"
  LOG=$log
  SEAT_LOG_APP_ID="$app_id" LOG_MODIFIERS=1 "$OBSERVER" "$app_id-window" > "$log" 2>&1 &
  local pid=$!
  await_active "$app_id-window"
  "$POINTER" "$OUTPUT_W" "$OUTPUT_H" keyboard-only mod "$mods" tap "$key" mod none > /dev/null 2>&1
  for _ in $(seq 40); do
    [[ -n $(chord_masks "$log" "$key") ]] && break
    sleep 0.1
  done
  kill "$pid"
  wait "$pid" 2> /dev/null || true
}

expect() {
  local got
  got=$(chord_masks "$1" "$2")
  if [[ "$got" != "$3" ]]; then
    echo "$4: modifiers before and after the key were '$got', expected '$3'"
    exit 1
  fi
}

# Standard keymap masks: Shift 1, Control 4, Super 64.
"$DESKTOP" settings-set input.mac_edit_shortcuts true
setting_is input.mac_edit_shortcuts true
run_chord editor logo "$KEY_C" on
expect "$LOG" "$KEY_C" "4 64" "Super+C in a window"
run_chord editor logo+shift "$KEY_Z" on
expect "$LOG" "$KEY_Z" "5 65" "Super+Shift+Z in a window"
run_chord foot logo "$KEY_C" on
expect "$LOG" "$KEY_C" "5 64" "Super+C in a terminal"

"$DESKTOP" settings-set input.mac_edit_shortcuts false
setting_is input.mac_edit_shortcuts false
run_chord editor logo "$KEY_C" off
expect "$LOG" "$KEY_C" "64 0" "Super+C with the setting off"

echo "Super edit chords reach windows as Ctrl and end with the real modifiers"
