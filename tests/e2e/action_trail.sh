#!/usr/bin/env bash
# The trail of what the user did (protocol/action_trail.h), which a wrong behaviour without a crash is traced from:
# A1: a shortcut leaves its action and chord in the compositor's log, and the shell logs the same id with the command.
# A2: a command from a program leaves its name, never what it was given, and a named workspace or scratchpad no name.
# A3: a click on the bar leaves the widget and what it ran.
# A4: the control that takes a key or a press in a window leaves its kind, and its label when it is one of our texts.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/action-trail}
source "$(dirname "$0")/lib.sh"
boot_headless 1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'TOML'

[bar.main]
position = "top"
thickness = 40
margin_ends = 0
margin_edge = 0
islands = false
start = []
center = []
end = ["control-center"]
TOML
export ANDROMEDA_LOG_LEVEL=debug POINTER=$ROOT/compositor/build-debug/tests/pointer-client
with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  # Without the colours of the console lines.
  plain() { sed "s/\x1b\[[0-9;]*m//g" "$OUT/$1.log"; }
  shell_log() { plain noctalia | grep -E -- "$1" > /dev/null; }
  session_log() { plain andromeda | grep -E -- "$1" > /dev/null; }
  export -f plain shell_log session_log
  wtype -s 3600000 &

  wtype -M logo -k period -m logo
  wait_for "A1: no line of the shortcut" session_log "\[action\] shell panel-toggle shelf \(Mod\+[Pp]eriod\)$"
  id=$(plain andromeda | grep -oE "to the shell: panel-toggle shelf id=[0-9]+" | grep -oE "[0-9]+$") || fail "A1: no id"
  wait_for "A1: the shell did not log id $id" shell_log "\[ipc\] panel-toggle shelf id=$id$"
  "$NOCTALIA" msg panel-close > /dev/null

  "$NOCTALIA" msg panel-open launcher tax return > /dev/null
  wait_for "A2: no line of the command" shell_log "\[ipc\] panel-open launcher … \(a program\)$"
  ! { plain noctalia; plain andromeda; } | grep -E "\[(ipc|action|desktop-shell)\]" | grep "tax return" || fail "A2: the search text is logged"
  # No such scratchpad: the error names it too.
  ! "$ANDROMEDA" msg scratchpad-toggle:Divorce > /dev/null 2>&1 || fail "A2: a scratchpad that does not exist opens"
  wait_for "A2: no line of the scratchpad" session_log "\[action\] scratchpad-toggle:… \(a program\) did nothing: no reason given$"
  ! plain andromeda | grep "\[action\].*Divorce" || fail "A2: the name of the scratchpad is logged"
  "$NOCTALIA" msg panel-close > /dev/null

  "$POINTER" 1280 720 move 1262 20 click 272 > /dev/null
  wait_for "A3: no line of the click" shell_log "\[bar.actions\] panel-toggle control-center.* \(widget control-center, left\)$"
  "$NOCTALIA" msg panel-close > /dev/null

  "$NOCTALIA" msg settings-open > /dev/null
  poll_for 10 eval "\"$ANDROMEDA\" windows --json | jq -e \".[] | select(.active)\" > /dev/null" || fail "A4: no Settings window"
  "$ANDROMEDA" settle > /dev/null
  confirmed() { wtype -k Tab; wtype -k Return; shell_log "\[input\] confirmed (the|a) "; }
  export -f confirmed
  WAIT_S=5 wait_for "A4: no line of the control" confirmed
'
sed "s/\x1b\[[0-9;]*m//g" "$OUT/andromeda.log" "$OUT/noctalia.log" | grep -E "\[(action|ipc|input|desktop-shell|bar.actions)\]" | grep -v "actions\] widget\." | head -n 40
echo "PASS: a shortcut, a command, a click and a key leave a trail"
