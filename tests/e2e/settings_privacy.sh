#!/usr/bin/env bash
# Settings › Users and password against mock_gaze.py on the test's private system bus: the Sign-in card shows the
# stored faces, the Face unlock page lists them, and Remove (after the confirm alert) deletes one through gazed.
# Screenshots in $OUT (default ./artifacts/settings-privacy).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-privacy}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
: > "$OUT/calls.txt"
MOCK="$(cd "$(dirname "$0")" && pwd)/mock_gaze.py"
BEFORE_NOCTALIA='
  python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  WAIT_S=5 wait_for "mock gaze did not start" grep -q ready "$OUT/mock.log"
  start_andromeda_system
  start_a11y_bus
' with_noctalia '
  "$NOCTALIA" msg settings-open sign-in > /dev/null
  wait_calls "^ListFaces" 1
  settle_shell
  stable_grim "$OUT/privacy-main.png"
  press "Face unlock"
  stable_grim "$OUT/privacy-face.png"
  press "Remove, With glasses"
  stable_grim "$OUT/privacy-remove-alert.png"
  press "Remove"
  wait_calls "^DeleteFace .* With glasses" 1
  wait_calls "^ListFaces" 2
  sleep 0.5
  grim "$OUT/privacy-face-removed.png"
  # The Lock Screen page links to the face and fingerprint pages.
  "$NOCTALIA" msg settings-close > /dev/null
  "$NOCTALIA" msg settings-open lock-screen > /dev/null
  sleep 1
  grim "$OUT/lock-screen-link.png"
  # The private bus has no fprintd: the Fingerprint page says to install it, not that there is no reader.
  "$NOCTALIA" msg settings-close > /dev/null
  "$NOCTALIA" msg settings-open sign-in > /dev/null
  press "Fingerprint"
  stable_grim "$OUT/privacy-finger.png"
'
echo PASS
