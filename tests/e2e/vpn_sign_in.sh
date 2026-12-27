#!/usr/bin/env bash
# A VPN that needs a password: the mock NetworkManager asks the shell's secret agent, the sign-in window takes the
# typed password, a refused one brings the window back, and Escape answers with a cancel. Neither a typed password nor
# the VPN's name reaches the shell's log. Writes ask.png, again.png and typed.txt to $OUT (default ./artifacts/vpn-sign-in).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/vpn-sign-in}
source "$(dirname "$0")/lib.sh"
boot_headless 1
: > "$OUT/calls.txt"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_nm.py"
with_noctalia '
  python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  poll_for 10 grep -q "^Agent " "$OUT/calls.txt" || { echo "FAIL: the agent never registered"; exit 1; }
  wtype -s 3600000 &
  ask() { gdbus call --timeout 60 --address "$DBUS_SYSTEM_BUS_ADDRESS" -d org.freedesktop.NetworkManager \
    -o /org/freedesktop/NetworkManager -m org.test.MockNM.AskVpn "$1" > "$OUT/$2" 2>&1; }
  # The panel layer is mapped while the window is open.
  window() { "$ANDROMEDA" layers --json 2> /dev/null | jq -e "[.. | objects | select((.namespace? // \"\") | startswith(\"andromeda-panel\")) | select(.mapped == true)] | length > 0" > /dev/null; }
  asked() { [[ $(grep -c "asking for 1 secret" "$OUT/noctalia.log") == "$1" ]] && window; }

  ask right-Q7 typed.txt & asking=$!
  poll_for 10 asked 1 || { echo "FAIL: no sign-in window"; exit 1; }
  sleep 0.5; grim "$OUT/ask.png"
  wtype wrong-Q7; wtype -k Return
  poll_for 10 asked 2 || { echo "FAIL: not asked again after a wrong password"; exit 1; }
  sleep 0.5; grim "$OUT/again.png"
  wtype right-Q7; wtype -k Return
  wait "$asking"

  ask right-Q7 cancelled.txt & asking=$!
  poll_for 10 asked 3 || { echo "FAIL: no second sign-in window"; exit 1; }
  sleep 0.5; wtype -k Escape
  wait "$asking"
'
[[ $(cat "$OUT/typed.txt") == *"'wrong-Q7', 'right-Q7'"* ]] || { echo "FAIL: typed $(cat "$OUT/typed.txt")"; exit 1; }
[[ $(cat "$OUT/cancelled.txt") == *UserCanceled* ]] || { echo "FAIL: Escape gave $(cat "$OUT/cancelled.txt")"; exit 1; }
! grep -E "Q7|Office VPN" "$OUT/noctalia.log" || { echo "FAIL: the log holds a password or the name of the VPN"; exit 1; }
echo "PASS; artifacts: $OUT"
