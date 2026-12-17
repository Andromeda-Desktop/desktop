#!/usr/bin/env bash
# harness: outputs=2
# A real compositor-issued app launch is pending when its origin monitor is detached.
# A surviving window is explicitly selected before the late client is allowed to map.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[output.HEADLESS-1]
position = [0, 0]
workspaces = ["LOCAL", "LOCAL2"]

[output.HEADLESS-2]
position = [1280, 0]
workspaces = ["REMOTE", "REMOTE2"]
CONF
"$ANDROMEDA" msg config-reload >/dev/null

active_seat() {
  "$ANDROMEDA" windows --json |
    jq -er --arg title "$1" '[.[] | select(.active) | .title] == [$title]' >/dev/null
}
active_ws() {
  "$ANDROMEDA" workspaces --json |
    jq -er --arg output "$1" --arg name "$2" 'any(.[]; .output == $output and .name == $name and .active)' >/dev/null
}
contains_output() { "$ANDROMEDA" outputs | grep -F "$1" >/dev/null; }
removed_output() {
  local listed
  listed=$("$ANDROMEDA" outputs) || return 1
  ! grep -F "$1" <<<"$listed" >/dev/null
}
state() {
  # Summarize only the synthetic fixture; don't emit raw compositor/client logs.
  "$ANDROMEDA" windows --json | jq -c '
    [.[] | select(.title == "audit-seat-stays" or .title == "audit-origin" or .title == "audit-late-arrival")
         | {title, workspace, active, visible}]'
  "$ANDROMEDA" workspaces --json | jq -c '[.[] | {name, output, active, focused}]'
}

marker_seen() {
  [[ -r $late_log ]] && grep -Fxq "$1" "$late_log"
}

await_marker() {
  await_until 60 0.05 marker_seen "$1" || { echo "late client did not report '$1'"; return 1; }
}

origin_assignment_seen() {
  tail -n "+$((launch_mark + 1))" "$ANDROMEDA_LOG" |
    grep -E "launch placement .*output='HEADLESS-2'.*assigned=true" >/dev/null
}

"$ANDROMEDA" msg workspace-switch:LOCAL/HEADLESS-1 >/dev/null
await_until 100 0.05 active_ws HEADLESS-1 LOCAL
"$ANDROMEDA_UNMAP_CLIENT" audit-seat-stays >"$ANDROMEDA_RUNTIME_DIR/seat-stays.log" 2>&1 &
await_window audit-seat-stays
survivor=$(window_by_title audit-seat-stays | jq -r .id)
case "$(window_by_title audit-seat-stays | jq -r .workspace)" in
  HEADLESS-1:*) ;;
  *) state; exit 1 ;;
esac

"$ANDROMEDA" msg workspace-switch:REMOTE/HEADLESS-2 >/dev/null
await_until 100 0.05 contains_output HEADLESS-2
await_until 100 0.05 active_ws HEADLESS-2 REMOTE
"$ANDROMEDA_UNMAP_CLIENT" audit-origin >"$ANDROMEDA_RUNTIME_DIR/origin.log" 2>&1 &
await_window audit-origin
origin=$(window_by_title audit-origin | jq -r .id)
case "$(window_by_title audit-origin | jq -r .workspace)" in
  HEADLESS-2:*) ;;
  *) state; exit 1 ;;
esac

"$ANDROMEDA" msg workspace-switch:LOCAL/HEADLESS-1 >/dev/null
"$ANDROMEDA" msg "window-focus:$origin" >/dev/null
await_until 100 0.05 active_seat audit-origin || { state; exit 1; }
pointer_output=$("$ANDROMEDA" workspaces --json | jq -r '.[] | select(.focused) | .output')
[[ $pointer_output == HEADLESS-1 ]] || { state; exit 1; }
echo "PASS explicit remote window ID receives the seat without pointer warp"

"$ANDROMEDA" msg workspace-switch:REMOTE/HEADLESS-2 >/dev/null
await_until 100 0.05 active_ws HEADLESS-2 REMOTE
pointer_output=$("$ANDROMEDA" workspaces --json | jq -r '.[] | select(.focused) | .output')
[[ $pointer_output == HEADLESS-2 ]] || { state; exit 1; }
launch_mark=$(wc -l <"$ANDROMEDA_LOG")
control="$ANDROMEDA_RUNTIME_DIR/late-open.fifo"
late_log="$ANDROMEDA_RUNTIME_DIR/late-open.log"
mkfifo "$control"
exec {map_fd}<> "$control"
"$ANDROMEDA" msg \
  "spawn:exec env APP_ID=native-late-arrival MAP_ON_STDIN=1 ACTIVATE_ON_START=1 '$ANDROMEDA_UNMAP_CLIENT' audit-late-arrival < '$control' > '$late_log' 2>&1" >/dev/null
await_marker 'activation-sent'
await_marker 'map-pending'
if ! await_until 100 0.025 origin_assignment_seen; then
  echo "fixture failed: compositor did not confirm a pending launch bound to HEADLESS-2"
  state
  exit 1
fi
echo "PASS compositor assigned the launch reservation on HEADLESS-2 before removal"
if window_by_title audit-late-arrival >/dev/null; then
  echo "late app mapped before the output was removed"
  state
  exit 1
fi
"$ANDROMEDA" output-destroy HEADLESS-2 >/dev/null
await_until 100 0.05 removed_output HEADLESS-2
"$ANDROMEDA" msg workspace-switch:LOCAL/HEADLESS-1 >/dev/null
"$ANDROMEDA" msg "window-focus:$survivor" >/dev/null
await_until 100 0.05 active_seat audit-seat-stays || { state; exit 1; }

printf m >&"$map_fd"
await_marker 'mapped'
await_window audit-late-arrival
"$ANDROMEDA" settle >/dev/null
active_ws HEADLESS-1 LOCAL || { state; exit 1; }
active_seat audit-seat-stays || { state; exit 1; }
case "$(window_by_title audit-late-arrival | jq -r .workspace)" in
  HEADLESS-1:*) ;;
  *) state; exit 1 ;;
esac
if grep -q '^keyboard-enter$' "$late_log"; then
  echo 'late app received the keyboard after its origin output was removed'
  state
  exit 1
fi
echo "PASS ordinary in-flight arrival rehomes on surviving output without moving workspace or seat"

# Avoid a false win by making the late app permanently unfocusable.
late=$(window_by_title audit-late-arrival | jq -r .id)
"$ANDROMEDA" msg "window-focus:$late" >/dev/null
await_until 100 0.05 active_seat audit-late-arrival || { state; exit 1; }
echo "PASS explicit later selection can focus the late window normally"
