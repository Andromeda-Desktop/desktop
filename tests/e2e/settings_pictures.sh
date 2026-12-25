#!/usr/bin/env bash
# Throwaway: one picture of each Settings page, dark and light, printed into the log.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-pictures}
source "$(dirname "$0")/lib.sh"
boot_headless 1
with_noctalia '
  shot() { sleep 1.5; grim -g "0,40 1280x600" "$OUT/$1.png"; }
  for mode in dark light; do
    "$NOCTALIA" msg theme-mode-set "$mode" > /dev/null
    "$NOCTALIA" msg settings-open > /dev/null || true
    shot "$mode-home"
    for page in appearance wallpaper desktop-dock bar:default lock-screen displays sound power keyboard-mouse wifi bluetooth network phone-printers windows launcher apps-tools notifications users-password privacy date-language updates-about; do
      "$NOCTALIA" msg settings-open "$page" > /dev/null || echo "NOT OPENED $page"
      shot "$mode-${page%%:*}"
    done
  done
'
for p in "$OUT"/dark-*.png "$OUT"/light-*.png; do
  magick "$p" -quality 82 "${p%.png}.jpg"
  echo "SHOT $(basename "${p%.png}") $(base64 -w0 "${p%.png}.jpg")"
done
echo "PASS"
