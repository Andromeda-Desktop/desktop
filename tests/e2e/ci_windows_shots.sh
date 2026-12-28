#!/usr/bin/env bash
# TEMP, never merge: pictures of the Windows page.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/ci-windows-shots}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
printf '\n[output.HEADLESS-1]\nmode = "1600x1120@60"\n\n[layout]\nmode = "scrolling"\n\n[overview]\nstyle = "deck"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[theme]\nmode = "dark"\n\n[wallpaper.default]\npath = "%s"\n' "$ROOT/andromeda-ui/assets/andromeda-wallpaper.png" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
with_noctalia '
  rect() { "$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"dev.andromeda.Settings\") | \"\(.x) \(.y) \(.w) \(.h)\""; }
  up() { [[ -n $(rect) ]]; }
  gone() { ! up; }
  shot() { settle_shell; sleep 1.5; read -r x y w h < <(rect); grim -g "$x,$y ${w}x$h" "$OUT/$1.png"; echo "$1 $x $y $w $h"; }
  open() { "$NOCTALIA" msg settings-open "$1" > /dev/null; poll_for 5 up || true; }
  scroll() { read -r x y w h < <(rect); "$POINTER" $1 $2 move $((x + w * 7 / 10)) $((y + h / 2)) axis vertical $3 axis-stop vertical > /dev/null; }
  size() {
    "$NOCTALIA" msg settings-close > /dev/null; poll_for 5 gone || true
    sed -i "s/^mode = \"[0-9]*x[0-9]*@60\"/mode = \"$1x$2@60\"/" "$RUNTIME/andromeda.toml"
    "$ANDROMEDA" msg config-reload > /dev/null; sleep 1
  }
  open windows; shot normal-windows
  scroll 1600 1120 900; shot normal-windows-end
  open desktop-layout; scroll 1600 1120 900; shot normal-desktop-layout
  open "search:overview style"; shot normal-search
  open "entry:andromeda.overview.style"; shot normal-found
  open "entry:shell.window_switcher.style"; shot normal-found-switcher
  "$NOCTALIA" msg theme-mode-set light > /dev/null; sleep 1
  open windows; shot normal-windows-light
  "$NOCTALIA" msg theme-mode-set dark > /dev/null; sleep 1
  size 1280 720; open windows; shot small-windows
  size 800 1000; open windows; shot narrow-windows
  scroll 800 1000 700; shot narrow-windows-end
  open home; shot narrow-home
'
