#!/usr/bin/env bash
# Search opened again while it still closes takes its keys and the new text: Enter flips Magnification, the sheet
# closes, and an open in the same moment flips it back. noctalia.log goes to $OUT (default ./artifacts/launcher-reopen).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-reopen}
source "$(dirname "$0")/lib.sh"
boot_headless 1

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  WAIT_S=5
  conf=$HOME/.local/state/andromeda/shell/overrides.toml
  wtype -s 3600000 &
  off() { [[ -f $conf ]] && grep -q "^magnification = false" "$conf"; }
  on() { ! off; }
  reopen() { "$NOCTALIA" msg panel-close > /dev/null; "$NOCTALIA" msg panel-open launcher "$1" > /dev/null; settle_shell; }

  open_launcher magnification
  wtype -k Return
  wait_for "Enter did not turn Magnification off" off

  # The same text, another text, and none.
  reopen magnification
  wtype -k Return
  wait_for "after a reopen with the same text Enter did nothing" on
  reopen "dock magnification"
  wtype -k Return
  wait_for "after a reopen with another text Enter did nothing" off
  reopen ""
  wtype magnification; settle_shell
  wtype -k Return
  wait_for "after a reopen the field took no text" on
'
echo "PASS; artifacts: $OUT"
