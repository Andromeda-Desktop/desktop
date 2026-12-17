#!/usr/bin/env bash
# Existing compositor contract only. No app or compositor code changes.
# An ordinary input-backed launch to an unmapped native toplevel belongs to its source workspace. A workspace
# switch before first map must not be reversed. An explicit user placement rule takes precedence over the origin.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/native-launch-placement-contract}
source "$(dirname "$0")/lib.sh"
CLIENT=${ANDROMEDA_UNMAP_CLIENT:-$ROOT/compositor/build-debug/tests/unmap-client}
POINTER=${ANDROMEDA_POINTER_CLIENT:-$ROOT/compositor/build-debug/tests/pointer-client}
SRC=launch-placement-source
boot_headless 1

cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'
[output.HEADLESS-1]
workspaces = 3

[[window_rule]]
match.app_id = "^launch-placement-override$"
default_workspace = 3
default_focused = false
CONFIG
run "$ANDROMEDA" msg config-reload > /dev/null

workspaces() { run "$ANDROMEDA" workspaces --json; }
windows() { run "$ANDROMEDA" windows --json; }
window() { windows | jq -ce --arg app "$1" '[.[] | select(.app_id == $app)] | first // empty'; }
workspace() { workspaces | jq -er --arg name "$1" '.[] | select(.name == $name) | .id'; }
active_workspace() { workspaces | jq -er '.[] | select(.active) | .id'; }
fail() { printf 'FAIL: %s\n' "$*" >&2; windows >&2; workspaces >&2; exit 1; }

poll_for 8 workspace 3 > /dev/null || fail "static test workspaces were not configured"
ONE=$(workspace 1)
TWO=$(workspace 2)
THREE=$(workspace 3)
run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
run "$ANDROMEDA" settle > /dev/null
[[ $(active_workspace) == "$TWO" ]] || fail "source workspace not active"

src_fifo=$RUNTIME/source-fifo
token=$RUNTIME/input-token
mkfifo "$src_fifo"
exec {src_fd}<>"$src_fifo"
spawn env APP_ID="$SRC" REMAP_ON_STDIN=1 ACTIVATION_TOKEN_FILE="$token" \
  "$CLIENT" "$SRC" <&"$src_fd" > "$OUT/source.log" 2>&1
poll_for 8 window "$SRC" > /dev/null || fail "source did not map"
src=$(window "$SRC")
jq -e --arg w "$TWO" '.workspace==$w and .active' <<< "$src" > /dev/null || fail "initial source not active in workspace 2"
src_id=$(jq -r .id <<< "$src")

launch_from_source() {
  local app=$1 stage=$2 fifo=$RUNTIME/$1-fifo
  run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  run "$ANDROMEDA" msg "window-focus:$src_id" > /dev/null
  run "$ANDROMEDA" settle > /dev/null
  : > "$token"
  spawn "$POINTER" 1280 720 keyboard-only mod none tap "$3" pause 3000 > "$OUT/$stage-input.log" 2>&1
  poll_for 5 grep -q "^key $3 1$" "$OUT/source.log" || fail "$stage source did not receive the normal focused input"
  printf i >&"$src_fd"
  poll_for 5 test -s "$token" || fail "$stage did not receive a standard activation token"
  mkfifo "$fifo"
  exec {dest_fd}<>"$fifo"
  spawn env -u ANDROMEDA_LAUNCH_TOKEN XDG_ACTIVATION_TOKEN="$(< "$token")" APP_ID="$app" \
    ACTIVATE_ON_START=1 MAP_ON_STDIN=1 "$CLIENT" "$app" <&"$dest_fd" > "$OUT/$stage.log" 2>&1
  poll_for 5 grep -q '^map-pending$' "$OUT/$stage.log" || fail "$stage did not create a bufferless toplevel"
  if window "$app" > /dev/null; then fail "$stage appeared before its first map"; fi
  [[ $(active_workspace) == "$TWO" ]] || fail "$stage changed workspace before its first map"
  windows > "$OUT/$stage-before.json"
}

normal=launch-placement-normal
launch_from_source "$normal" delayed 30
run "$ANDROMEDA" msg workspace-switch:1 > /dev/null
run "$ANDROMEDA" settle > /dev/null
[[ $(active_workspace) == "$ONE" ]] || fail "could not leave originating workspace"
printf m >&"$dest_fd"
poll_for 8 window "$normal" > /dev/null || fail "delayed window did not map"
run "$ANDROMEDA" settle > /dev/null
[[ $(active_workspace) == "$ONE" ]] || fail "delayed launch pulled the user away"
window "$normal" | jq -e --arg w "$TWO" '.workspace==$w and (.active|not)' > /dev/null ||
  fail "delayed launch was not silently placed on its origin"
windows > "$OUT/delayed-after.json"
echo "PASS fresh normal activation places delayed window on original workspace without changing current focus"

override=launch-placement-override
launch_from_source "$override" override 31
printf m >&"$dest_fd"
poll_for 8 window "$override" > /dev/null || fail "overridden window did not map"
run "$ANDROMEDA" settle > /dev/null
window "$override" | jq -e --arg w "$THREE" '.workspace==$w' > /dev/null ||
  fail "normal activation overrode the user placement rule"
windows > "$OUT/override-after.json"
echo "PASS explicit user workspace rule wins over the ordinary launch origin"
