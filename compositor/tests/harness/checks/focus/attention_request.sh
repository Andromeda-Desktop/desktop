#!/usr/bin/env bash
# dsk_surface_v1.request_attention marks a window urgent and nothing else. A window on another workspace asks while the
# user works elsewhere: focus and the active workspace stay put whether focus_on_activate is on globally, off, or on for
# that window alone. A focused window's request is ignored, and focusing the window clears the mark.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

field() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" --arg f "$2" '.[] | select(.title == $t) | .[$f]'; }
active_workspace() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.active) | .name'; }

spawn() {
  local title=$1 fifo="$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  mkfifo "$fifo"
  exec {SPAWNED_FD}<>"$fifo"
  APP_ID="$title" ATTENTION_ON_STDIN=1 "$CLIENT" "$title" <&"$SPAWNED_FD" > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  SPAWNED_PID=$!
  await_window "$title"
}

ask() {
  local title=$1 fd=$2 seen
  seen=$(events "$ANDROMEDA_RUNTIME_DIR/$title.log" attention-sent)
  printf q >&"$fd"
  await_events "$ANDROMEDA_RUNTIME_DIR/$title.log" attention-sent $((seen + 1)) "$title"
}

sed -i '/autostart = \[\]/a focus_on_activate = true' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

round() {
  local name=$1 target="attention-target-$1" focus="attention-focus-$1"
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  spawn "$target"
  local target_fd=$SPAWNED_FD target_pid=$SPAWNED_PID
  "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  spawn "$focus"
  local focus_fd=$SPAWNED_FD focus_pid=$SPAWNED_PID
  await_active "$focus"

  ask "$target" "$target_fd"
  await_field "$target" urgent true
  if [[ $(field "$focus" active) != true || $(field "$target" active) != false ]]; then
    echo "$name: attention request moved focus: $(_aw_windows)"
    return 1
  fi
  if [[ $(active_workspace) != 2 ]]; then
    echo "$name: attention request changed workspace: $("$ANDROMEDA" workspaces --json)"
    return 1
  fi

  ask "$focus" "$focus_fd"
  if [[ $(field "$focus" urgent) != false ]]; then
    echo "$name: a focused window became urgent: $(_aw_windows)"
    return 1
  fi

  "$ANDROMEDA" msg "window-focus:$(field "$target" id)" > /dev/null
  await_field "$target" urgent false

  kill "$target_pid" "$focus_pid"
  wait "$target_pid" "$focus_pid" 2> /dev/null || true
  exec {target_fd}>&- {focus_fd}>&-
  await_count 0
}

round global-on

sed -i 's/^focus_on_activate = true$/focus_on_activate = false/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
round global-off

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[[window_rule]]
match.app_id = "^attention-target-window-rule$"
focus_on_activate = true
EOF
"$ANDROMEDA" msg config-reload > /dev/null
round window-rule

echo "request_attention marks a window urgent without moving focus or workspace, with focus_on_activate on or off"
