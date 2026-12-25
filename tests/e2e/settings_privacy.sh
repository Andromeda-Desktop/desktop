#!/usr/bin/env bash
# Settings › Users and password against mock_gaze.py on the test's private system bus: the Sign-in card shows the
# stored faces, the Face unlock page lists them, and Remove (after the confirm alert) deletes one through gazed.
# Screenshots in $OUT (default ./artifacts/settings-privacy).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-privacy}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
rm -rf "$OUT"
boot_headless 1
: > "$OUT/calls.txt"
MOCK="$(cd "$(dirname "$0")" && pwd)/mock_gaze.py"
BEFORE_NOCTALIA='
  python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  WAIT_S=5 wait_for "mock gaze did not start" grep -q ready "$OUT/mock.log"
  start_andromeda_system
' with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  # The faces arrive after the page scrolled to Sign-in, so where it stands depends on timing: go to its end.
  page_end() { "$POINTER" 1280 720 move 800 400 axis vertical 2000 axis-stop vertical > /dev/null; sleep 0.5; stable_grim "$OUT/$1.png"; }
  click() { "$POINTER" 1280 720 move "$1" "$2" click 272 > /dev/null; sleep 1.5; }
  "$NOCTALIA" msg settings-open sign-in > /dev/null
  wait_calls "^ListFaces" 1
  sleep 0.5
  page_end privacy-main
  # Positions on the 1280x720 headless output (screenshots in $OUT show them).
  # The Sign-in tiles stand 24 px lower where the computer has other users: 495 is inside them in both cases.
  click 869 495   # Face unlock chevron (only the chevron opens the page; the window may open narrow)
  stable_grim "$OUT/privacy-face.png"
  click 1133 228  # Remove on "With glasses"
  stable_grim "$OUT/privacy-remove-alert.png"
  click 710 366    # alert Remove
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
  sleep 1
  page_end privacy-again
  click 1160 495  # Fingerprint chevron, beside Face unlock
  grim "$OUT/privacy-finger.png"
'
echo PASS
