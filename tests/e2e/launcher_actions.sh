#!/usr/bin/env bash
# Launcher actions end to end: over a file from the index, Ctrl+K opens its actions and typing filters them, Ctrl+Enter
# reveals it in Files, Ctrl+Delete moves it to the Trash, and one Enter on Restart only asks. Shots (results, actions,
# filter, ask) and noctalia.log go to $OUT (default ./artifacts/launcher-actions).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-actions}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
export E2E_DIR
source "$E2E_DIR/lib.sh"
INDEX=${INDEX:-$ROOT/indexer/build/andromeda-index}
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}
export INDEX FILEOPS
boot_headless 1
home=$RUNTIME/home
mkdir -p "$home/Documents"
printf 'kiwi\n' > "$home/Documents/kiwi-report.txt"
printf 'kiwi\n' > "$home/Documents/kiwi-notes.txt"
export NOTES=$home/Documents/kiwi-notes.txt

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  WAIT_S=5
  "$INDEX" serve "$HOME" > "$OUT/index.log" 2>&1 &
  wait_for "the index daemon did not start" eval "grep -q watching \"$OUT/index.log\""
  # The Trash is its work.
  "$FILEOPS" > "$OUT/fileops.log" 2>&1 &
  wait_for "the FileOps1 daemon is not on the bus" gdbus introspect --session -d org.andromeda.FileOps1 -o /org/andromeda/FileOps1
  wtype -s 3600000 &
  answers() { grep -c "\] 1 files for \"$1\"" "$OUT/noctalia.log" || true; }
  # An answer to this open, not to an earlier one for the same text.
  answered() { (( $(answers "$1") > $2 )); }
  search() {
    local before
    before=$(answers "$1")
    "$NOCTALIA" msg panel-open launcher "$1" > /dev/null
    wait_for "the index gave no file for $1" answered "$1" "$before"
    "$ANDROMEDA" settle > /dev/null
  }
  ran() { grep -q "launcher action $1 on Files result: [1-4]" "$OUT/noctalia.log"; }

  search kiwi-report
  grim "$OUT/results.png"
  wtype -M ctrl -k k -m ctrl
  "$ANDROMEDA" settle > /dev/null; grim "$OUT/actions.png"
  wtype copy
  "$ANDROMEDA" settle > /dev/null; grim "$OUT/filter.png"
  wtype -k Return
  wait_for "the filtered action did not run" ran copy-path
  [[ $(wl-paste -n) == */kiwi-report.txt ]] || { echo "Copy Path copied $(wl-paste -n)" >&2; exit 1; }

  search kiwi-report
  wtype -M ctrl -k Return -m ctrl
  wait_for "Ctrl+Enter did not reveal the file" ran reveal

  search kiwi-notes
  wtype -M ctrl -k Delete -m ctrl
  wait_for "Ctrl+Delete did not trash the file" eval "[[ ! -e \"$NOTES\" ]]"

  # One Enter asks; the session must still be there.
  "$NOCTALIA" msg panel-open launcher restart > /dev/null
  "$ANDROMEDA" settle > /dev/null
  wtype -k Return
  "$ANDROMEDA" settle > /dev/null; grim "$OUT/ask.png"
  "$NOCTALIA" msg status > /dev/null
'
echo "PASS; artifacts: $OUT"
