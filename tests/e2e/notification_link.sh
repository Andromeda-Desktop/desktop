#!/usr/bin/env bash
# A web link in a notification shows as a button that names its site, and a click on it hands the link to the browser.
# The browser is a stand-in that writes down what it gets. Shots go to $OUT (default ./artifacts/notification-link).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-link}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT POINTER=$ROOT/compositor/build-debug/tests/pointer-client
rm -f "$OUT/opened"
boot_headless 1
apps=$RUNTIME/home/.local/share/applications
mkdir -p "$apps"
printf '#!/bin/sh\necho "$1" > "%s/opened"\n' "$OUT" > "$RUNTIME/browser"
chmod +x "$RUNTIME/browser"
printf '[Desktop Entry]\nType=Application\nName=Test Browser\nExec=%s %%u\nMimeType=x-scheme-handler/https;\n' "$RUNTIME/browser" \
  > "$apps/test-browser.desktop"
printf '[Default Applications]\nx-scheme-handler/https=test-browser.desktop\n' > "$RUNTIME/home/.config/mimeapps.list"

with_noctalia '
  fail() { echo "FAIL: $*" >&2; ls "$OUT" >&2; exit 1; }
  # Where the banner in the upper right corner of the 1280 px output says $1; nothing when it does not.
  find_word() {
    grim -g "860,46 420x170" "$OUT/now.png" &&
      magick "$OUT/now.png" -colorspace Gray -resize 300% -negate -threshold 45% "$OUT/ocr.png" &&
      tesseract "$OUT/ocr.png" - --psm 6 tsv 2> /dev/null |
        awk -F "\t" -v word="$1" "tolower(\$12) ~ word { print 860 + int((\$7 + \$9 / 2) / 3), 46 + int((\$8 + \$10 / 2) / 3); exit }"
  }
  shown() { at=$(find_word "example\\\\.com$"); [[ -n $at ]]; }
  # A pointer that stays: the shell binds one after it appears, so a click from a client of its own can come first and be lost.
  "$POINTER" 1280 720 pause 300000 > /dev/null 2>&1 &
  poll_for 5 grep -q "pointer: bound" "$OUT/noctalia.log" || fail "the shell did not bind the held pointer"
  notify-send -t 0 -a Calendar -c event "Design review" "Join at https://meet.example.com/abc-def"
  poll_for 5 shown || { cp "$OUT/ocr.png" "$OUT/no-button.png"; fail "no button names the site"; }
  sleep 0.4
  shown || fail "the button left"
  cp "$OUT/now.png" "$OUT/1-banner.png"
  "$POINTER" 1280 720 move $at > /dev/null
  "$POINTER" 1280 720 move $at click 272 > /dev/null
  opened() { [[ -s $OUT/opened ]]; }
  poll_for 5 opened || fail "a click at $at opened nothing"
  [[ $(< "$OUT/opened") == https://meet.example.com/abc-def ]] || fail "the browser got $(< "$OUT/opened")"
  echo PASS
'
