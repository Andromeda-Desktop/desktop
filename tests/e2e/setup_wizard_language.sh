#!/usr/bin/env bash
# The language on the setup wizard's first page, picked with the keyboard: the card speaks it at once, stays on its page,
# and the choice is kept. Writes before.png and after.png to $OUT (default ./artifacts/setup-wizard-language).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/setup-wizard-language}
source "$(dirname "$0")/lib.sh"
boot_headless 1

with_noctalia '
  fail() { echo "FAIL: $*" >&2; tail -n 20 "$OUT/noctalia.log" >&2; exit 1; }
  wtype -s 3600000 &
  kept() { grep -rqs "lang = \"de\"" "$HOME/.config/andromeda" "$HOME/.local/state/andromeda"; }

  "$NOCTALIA" msg panel-open setup-wizard welcome > /dev/null
  poll_for 10 grep -q "panel \"setup-wizard\" open to first frame" "$OUT/noctalia.log" || fail "the wizard did not open"
  stable_grim "$OUT/before.png"
  # The language is the first control of the page, and German stands right above English.
  wtype -k Tab; sleep 0.3; wtype -k Return; sleep 0.5; grim "$OUT/menu.png"; wtype -k Up; wtype -k Return
  poll_for 5 grep -q "language de" "$OUT/noctalia.log" || fail "German was not taken"
  poll_for 5 kept || fail "the choice is not in the settings"
  stable_grim "$OUT/after.png"
  ! cmp -s "$OUT/before.png" "$OUT/after.png" || fail "the card did not change"
  [[ $(grep -o "page [a-z]*" "$OUT/noctalia.log" | tail -n 1) == "page welcome" ]] || fail "the card left its page"
  # The card is a new one: its keys still work.
  wtype -k Return; poll_for 5 grep -q "page bring" "$OUT/noctalia.log" || fail "the new card takes no keys"
'
echo "PASS; artifacts: $OUT"
