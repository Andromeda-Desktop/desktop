#!/usr/bin/env bash
# What search learns from the user, end to end: a nickname set from Ctrl+K leads for that text and is kept in the
# config, a sum stands on its card, `launcher-run` runs a result with no sheet, and, where this shell is the one the
# compositor trusts, a key set from Ctrl+K does the same. Shots (answer, nickname, named) and noctalia.log go to $OUT
# (default ./artifacts/launcher-habits).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-habits}
source "$(dirname "$0")/lib.sh"
# Only the shell in the compositor's own bindir may change shortcuts.
export KEYS=1
if [[ -e $ROOT/compositor/build-debug/andromeda_data_dir.h ]] &&
  ! grep -Fq "\"$(dirname "$(realpath "$NOCTALIA")")\"" "$ROOT/compositor/build-debug/andromeda_data_dir.h"; then
  KEYS=0
fi
boot_headless 1

with_noctalia '
  WAIT_S=5
  conf=$HOME/.local/state/andromeda/shell/overrides.toml
  wtype -s 3600000 &
  open_search() { "$NOCTALIA" msg panel-open launcher "$1" > /dev/null; settle_shell; }
  sheet() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select(.namespace? == \"andromeda-panel\" and .mapped == true)] | length > 0" > /dev/null; }
  off() { [[ -f $conf ]] && grep -q "^magnification = false" "$conf"; }
  on() { ! off; }
  # Ctrl+K, then the action by its words.
  action() { wtype -M ctrl -k k -m ctrl; settle_shell; wtype "$1"; settle_shell; wtype -k Return; settle_shell; }

  open_search "12*7"
  grim "$OUT/answer.png"
  wtype -k Return
  wait_for "Enter on the answer did not copy it: $(wl-paste -n 2> /dev/null)" eval "[[ \$(wl-paste -n) == 84 ]]"

  open_search magnification
  action "set nick"
  wtype "zoomy"; settle_shell; grim "$OUT/nickname.png"
  wtype -k Return
  wait_for "the nickname was not saved" eval "grep -q \"^zoomy = \\\"Settings:\" \"$conf\""
  "$NOCTALIA" msg panel-close > /dev/null; settle_shell
  open_search zoomy
  grim "$OUT/named.png"
  wtype -k Return
  wait_for "the nickname did not find its result" off
  id=$(sed -n "s/^zoomy = \"Settings:\\(.*\\)\"/\\1/p" "$conf")
  "$NOCTALIA" msg panel-close > /dev/null; settle_shell

  [[ $("$NOCTALIA" msg launcher-run Settings "$id") == ok ]] || { echo "launcher-run failed for $id" >&2; exit 1; }
  wait_for "launcher-run did not turn it on again" on
  ! sheet || { echo "launcher-run opened the sheet" >&2; exit 1; }

  if [[ $KEYS == 1 ]]; then
    open_search zoomy
    action "set key"
    "$ANDROMEDA" seat-key-test press 125; "$ANDROMEDA" seat-key-test tap 36; "$ANDROMEDA" seat-key-test release 125 # Super+J
    settle_shell
    wtype -k Return; settle_shell
    "$NOCTALIA" msg panel-close > /dev/null; settle_shell
    "$ANDROMEDA" seat-key-test press 125; "$ANDROMEDA" seat-key-test tap 36; "$ANDROMEDA" seat-key-test release 125
    wait_for "Super+J did not run the result" off
  else
    echo "not run: the key (the compositor trusts only the shell in its bindir)"
  fi

  open_search zoomy
  action "remove nick"
  wait_for "the nickname is still there" eval "! grep -q \"^zoomy = \\\"Settings\" \"$conf\""
'
echo "PASS; artifacts: $OUT"
