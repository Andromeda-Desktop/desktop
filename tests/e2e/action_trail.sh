#!/usr/bin/env bash
# The trail of what the user did (protocol/action_trail.h), which a wrong behaviour without a crash is traced from:
# A1: a shortcut leaves its action and chord in the compositor's log, and the shell logs the same id with the command.
# A2: a command from a program leaves its name, never what it was given.
# A3: a press leaves the control that took it.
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
  shell_log() { grep -qE -- "$1" "$OUT/noctalia.log"; }
  session_log() { grep -qE -- "$1" "$OUT/andromeda.log"; }
  export -f shell_log session_log
  wtype -s 3600000 &

  wtype -M logo -k period -m logo
  wait_for "A1: no line of the shortcut" session_log "\[action\] shell panel-toggle shelf \(Mod\+[Pp]eriod\)$"
  id=$(grep -oE "to the shell: panel-toggle shelf id=[0-9]+" "$OUT/andromeda.log" | grep -oE "[0-9]+$") || fail "A1: no id"
  wait_for "A1: the shell did not log id $id" shell_log "\[ipc\] panel-toggle shelf id=$id$"
  "$NOCTALIA" msg panel-close > /dev/null

  "$NOCTALIA" msg panel-open launcher tax return > /dev/null
  wait_for "A2: no line of the command" shell_log "\[ipc\] panel-open launcher … \(a program\)$"
  ! grep -E "\[(ipc|action)\]" "$OUT/noctalia.log" "$OUT/andromeda.log" | grep "tax return" || fail "A2: the search text is logged"
  "$NOCTALIA" msg panel-close > /dev/null

  "$POINTER" 1280 720 move 1262 20 click 272 > /dev/null
  wait_for "A3: no line of the press" shell_log "\[input\] pressed (the|a) "
'
grep -hE "\[(action|ipc|input|desktop-shell)\]" "$OUT/andromeda.log" "$OUT/noctalia.log" | grep -vE "listening|IPC" | head -n 40
echo "PASS: a shortcut, a command and a press leave a trail"
