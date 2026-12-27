#!/usr/bin/env bash
# A password prompt that takes the setup wizard's place: the wizard comes back at the same page after a cancel and after
# an answer, and only its own close counts as finished. The prompt is a VPN's, asked by the mock NetworkManager; the
# administrator prompt opens and returns through the same path. Writes back.png to $OUT (default
# ./artifacts/setup-wizard-prompt).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/setup-wizard-prompt}
source "$(dirname "$0")/lib.sh"
boot_headless 1
: > "$OUT/calls.txt"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_nm.py"
with_noctalia '
  fail() { echo "FAIL: $*" >&2; tail -n 20 "$OUT/noctalia.log" >&2; exit 1; }
  python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  poll_for 10 grep -q "^Agent " "$OUT/calls.txt" || fail "the agent never registered"
  wtype -s 3600000 &
  ask() { gdbus call --timeout 60 --address "$DBUS_SYSTEM_BUS_ADDRESS" -d org.freedesktop.NetworkManager \
    -o /org/freedesktop/NetworkManager -m org.test.MockNM.AskVpn right-Q7 > "$OUT/$1" 2>&1; }
  # shown PANEL N: PANEL drew its first frame for the Nth time.
  shown() { [[ $(grep -c "panel \"$1\" open to first frame" "$OUT/noctalia.log") == "$2" ]]; }
  last_page() { grep -o "page [a-z]*" "$OUT/noctalia.log" | tail -n 1; }
  finished() { find "$HOME" -name .setup-complete | grep -q .; }
  back() {
    poll_for 10 shown setup-wizard "$1" || fail "the wizard did not come back after $2"
    [[ $(last_page) == "page search" ]] || fail "the wizard came back at $(last_page) after $2"
    ! finished || fail "the wizard counts as finished after $2"
  }

  "$NOCTALIA" msg panel-open setup-wizard search > /dev/null
  back 1 "its first open"

  ask cancelled.txt & asking=$!
  poll_for 10 shown vpn-prompt 1 || fail "no prompt"
  sleep 0.5; wtype -k Escape
  wait "$asking"
  back 2 "a cancelled prompt"
  sleep 0.5; grim "$OUT/back.png"

  ask typed.txt & asking=$!
  poll_for 10 shown vpn-prompt 2 || fail "no second prompt"
  sleep 0.5; wtype right-Q7; wtype -k Return
  wait "$asking"
  back 3 "an answered prompt"

  "$NOCTALIA" msg panel-close setup-wizard > /dev/null
  poll_for 5 finished || fail "closing the wizard did not finish it"
'
[[ $(cat "$OUT/cancelled.txt") == *UserCanceled* ]] || { echo "FAIL: Escape gave $(cat "$OUT/cancelled.txt")"; exit 1; }
[[ $(cat "$OUT/typed.txt") == *"'right-Q7'"* ]] || { echo "FAIL: typed $(cat "$OUT/typed.txt")"; exit 1; }
echo "PASS; artifacts: $OUT"
