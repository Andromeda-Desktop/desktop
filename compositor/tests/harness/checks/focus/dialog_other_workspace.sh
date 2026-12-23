#!/usr/bin/env bash
# A dialog of a window on a hidden workspace opens there and marks it urgent: the workspace on show and the window that
# has the keyboard stay, and switching over focuses the dialog. A focus rule still brings the dialog up, and the dialog
# of a pinned window, which shows everywhere, still takes the keyboard.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly PARENT_LOG="$ANDROMEDA_RUNTIME_DIR/parent.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[input.focus]
follows_mouse = false
[[window_rule]]
match.title = "^ruled$"
default_focused = true
[[window_rule]]
match.title = "^pinned-parent$"
default_floating = true
default_pinned = true
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
focused() { "$ANDROMEDA" windows --json | jq -r '.[] | select(.active) | .title'; }
shown() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.active) | .index'; }
dialog() {
  TRANSIENT_FOREIGN_HANDLE=$handle "$ANDROMEDA_UNMAP_CLIENT" "$1" 300 200 > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$1.log" mapped 1
  "$ANDROMEDA" settle
}

EXPORT_TOPLEVEL=1 "$OBSERVER" parent > "$PARENT_LOG" 2>&1 &
await_lines "$PARENT_LOG" 'exported handle=.*' 1
handle=$(sed -n 's/^exported handle=//p' "$PARENT_LOG")
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA_UNMAP_CLIENT" typing 400 300 > "$ANDROMEDA_RUNTIME_DIR/typing.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/typing.log" mapped 1
"$ANDROMEDA" settle

for attached in true false; do
  printf '[general]\nattach_modal_dialogs = %s\n' "$attached" > "$ANDROMEDA_RUNTIME_DIR/attach.toml"
  grep -q attach.toml "$ANDROMEDA_CONFIG" \
    || sed -i "1i [include]\nfiles = [\"$ANDROMEDA_RUNTIME_DIR/attach.toml\"]" "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload > /dev/null
  dialog "question-$attached"
  if [[ $(shown) != 2 || $(focused) != typing ]]; then
    echo "attached=$attached: the dialog took over: workspace $(shown), focus on $(focused)"
    exit 1
  fi
  [[ $("$ANDROMEDA" workspaces --json | jq -r '.[] | select(.index == 1) | .urgent') == true ]] \
    || { echo "attached=$attached: the dialog's workspace is not urgent: $("$ANDROMEDA" workspaces --json)"; exit 1; }
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  "$ANDROMEDA" settle
  [[ $(focused) == "question-$attached" ]] || { echo "attached=$attached: after the switch $(focused) has focus"; exit 1; }
  [[ $("$ANDROMEDA" workspaces --json | jq -r '.[] | select(.index == 1) | .urgent') == false ]] \
    || { echo "attached=$attached: the workspace stays urgent after the visit"; exit 1; }
  "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  "$ANDROMEDA" settle
  dialog "closed-$attached"
  kill "$!"
  await_window_closed "closed-$attached"
  [[ $("$ANDROMEDA" workspaces --json | jq -r '.[] | select(.index == 1) | .urgent') == false ]] \
    || { echo "attached=$attached: the workspace stays urgent after its dialog closed"; exit 1; }
done

dialog ruled
[[ $(shown) == 1 && $(focused) == ruled ]] || { echo "the focus rule did not bring the dialog up: workspace $(shown), $(focused)"; exit 1; }

EXPORT_TOPLEVEL=1 "$OBSERVER" pinned-parent > "$PARENT_LOG.pinned" 2>&1 &
await_lines "$PARENT_LOG.pinned" 'exported handle=.*' 1
handle=$(sed -n 's/^exported handle=//p' "$PARENT_LOG.pinned")
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" settle
dialog from-pinned
[[ $(shown) == 2 && $(focused) == from-pinned ]] \
  || { echo "the dialog of a pinned window did not take the keyboard: workspace $(shown), $(focused)"; exit 1; }
