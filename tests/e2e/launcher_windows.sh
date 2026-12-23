#!/usr/bin/env bash
# Open windows in the main search end to end, with two clients: a title finds its window with no prefix, Enter switches
# to it on its own workspace, Ctrl+K moves it to another workspace without leaving the sheet, and Ctrl+Delete closes it.
# Shots (results, actions, workspaces) and noctalia.log go to $OUT (default ./artifacts/launcher-windows).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-windows}
source "$(dirname "$0")/lib.sh"
boot_headless 1

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  WAIT_S=5
  windows() { "$ANDROMEDA" windows --json; }
  window() { windows | jq -r ".[] | select(.title == \"$1\") | .$2"; }
  # Two terminals rather than one client: each title must reach its own window.
  foot --title="kiwi report" sh -c "sleep 600" > /dev/null 2>&1 &
  wait_for "the first window did not open" eval "[[ -n \$(window \"kiwi report\" id) ]]"
  "$ANDROMEDA" msg workspace-next > /dev/null
  foot --title="mango budget" sh -c "sleep 600" > /dev/null 2>&1 &
  wait_for "the second window did not open" eval "[[ -n \$(window \"mango budget\" id) ]]"
  home=$(window "kiwi report" workspace); away=$(window "mango budget" workspace)
  [[ $home != "$away" ]] || { echo "both windows are on $home" >&2; exit 1; }
  wtype -s 3600000 &

  open_launcher "kiwi rep"
  grim "$OUT/results.png"
  wtype -k Return
  wait_for "Enter did not switch to the window" eval "[[ \$(window \"kiwi report\" active) == true ]]"

  # From the first workspace: move the other window here without switching to it.
  open_launcher "mango budget"
  wtype -M ctrl -k k -m ctrl
  settle_shell; grim "$OUT/actions.png"
  wtype workspace
  wtype -k Return
  settle_shell; grim "$OUT/workspaces.png"
  # The choices open on the workspace in use; the one above it is the first.
  wtype -k Up; wtype -k Return
  wait_for "the window did not move to the first workspace" eval \
    "[[ \$(window \"mango budget\" workspace) == \"$home\" ]]"

  open_launcher "mango budget"
  wtype -M ctrl -k Delete -m ctrl
  wait_for "Ctrl+Delete did not close the window" eval "[[ -z \$(window \"mango budget\" id) ]]"
  [[ -n $(window "kiwi report" id) ]] || { echo "the other window closed too" >&2; exit 1; }
'
echo "PASS; artifacts: $OUT"
