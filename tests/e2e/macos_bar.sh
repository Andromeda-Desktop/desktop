#!/usr/bin/env bash
# The bar of the macOS layout (docs/design/rulebook/08-layout.md and 05-material-depth.md; user, 2026-12-28).
# Fails when:
#   - it shows the numbers or a live capsule while nothing runs, or the other layouts lose theirs,
#   - a running timer does not show in it, or stays once it is stopped,
#   - the switches in Settings do not bring the two back,
#   - its text is white on one workspace and dark on another over the same wallpaper, or depends on the wallpaper before.
# Shots go to $OUT (default ./artifacts/macos-bar).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/macos-bar}
source "$(dirname "$0")/lib.sh"
boot_headless 1
# Two capsules fit from 1600 px on.
printf '\n[output.HEADLESS-1]\nmode = "1920x1080@60"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[weather]\nenabled = false\n[dock]\npinned = []\n[wallpaper]\ntransition_duration = 100\n' \
  >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
magick "$ROOT/andromeda-ui/assets/andromeda-wallpaper.png" -resize 1920x1080^ -gravity north -extent 1920x1080 "$RUNTIME/wall.png"
for grey in 000000 929292 a6a6a6 ffffff; do magick -size 1920x1080 "xc:#$grey" "$RUNTIME/$grey.png"; done

with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$NOCTALIA" msg stats >&2; "$NOCTALIA" msg live-places >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  picture() { settle_shell; stable_grim -g "0,0 1920x60" "$OUT/$1.png"; }
  layout() {
    applied() { [[ $(msg desktop-layout-set "$1") == ok ]]; }
    poll_for 10 applied "$1" || fail "the layout $1 did not apply: $(msg desktop-layout-set "$1")"
    settle_shell
  }
  wallpaper() { [[ $(msg wallpaper-set "$RUNTIME/$1.png") == ok ]] || fail "no wallpaper $1"; settle_shell; }
  has_stats() { msg stats | grep -qE "[0-9]"; }
  no_stats() { ! has_stats; }
  # The faces of the capsules, without the empty ones.
  live() { msg live-places | grep -vxE -- "-|none" || true; }
  live_says() { live | grep -qE "$1"; }
  live_empty() { [[ -z $(live) ]]; }

  # The other layouts keep the numbers; the Mac bar starts without them, also when it comes after one that has them.
  layout andromeda
  poll_for 15 has_stats || fail "the Andromeda layout shows no numbers"
  layout macos
  wallpaper wall
  poll_for 5 no_stats || fail "a new Mac bar shows the numbers"
  poll_for 5 live_empty || fail "a new Mac bar shows a capsule while nothing runs"
  picture new

  # What runs is never out of sight.
  msg timer-start 10 Tea > /dev/null
  poll_for 10 live_says "^Tea\|" || fail "a running timer is not in the bar"
  # The ring moves all the time, so two pictures of it need never be the same.
  settle_shell
  grim -g "0,0 1920x60" "$OUT/timer.png"
  msg timer-stop "$(msg timer-status | jq -r ".[0].id")" > /dev/null
  poll_for 10 live_empty || fail "the capsule stayed after its timer"

  # The switches of Settings, System Bar.
  msg config-set widget.stats.enabled true > /dev/null
  msg config-set widget.live_capsules.show_at_rest true > /dev/null
  poll_for 15 has_stats || fail "the switch does not bring the numbers back"
  poll_for 10 live_says "." || fail "the switch does not bring the capsules back"
  picture switched-on
  layout windows
  poll_for 15 has_stats || fail "the Windows layout shows no numbers"
  layout macos
  poll_for 5 no_stats || fail "the Mac bar after the Windows one shows the numbers"

  # The ink: dark or white, by the darkest and the brightest pixel of the app name and the symbols beside it.
  ink() {
    grim -g "0,0 160x32" -t ppm "$OUT/ink.ppm"
    python3 -I -c "
import sys
d = open(sys.argv[1], \"rb\").read()
_, w, h, _, px = d.split(maxsplit=4)
levels = [sum(px[i:i + 3]) / 3 for i in range(0, 3 * int(w) * int(h), 3)]
back = sorted(levels)[len(levels) // 2]
print(\"dark\" if back - min(levels) > max(levels) - back else \"white\")
" "$OUT/ink.ppm"
  }
  ink_is() { [[ $(ink) == "$1" ]]; }
  workspace() { "$ANDROMEDA" msg "workspace-switch:$1" > /dev/null; "$ANDROMEDA" settle > /dev/null; }
  # `wanted` right after the switch and once everything rests, so neither a late change nor a missing one passes.
  same_everywhere() {
    local at i
    for i in 1 2 3; do
      for at in 1 2; do
        workspace "$at"
        sleep 0.5 # real time: a change of ink takes 0.15 s, or 1 s near the flip
        ink_is "$1" || fail "$2: the text is $(ink) on workspace $at, want $1"
        sleep 1.5 # real time
        ink_is "$1" || fail "$2: the text turned $(ink) on workspace $at, want $1"
      done
    done
  }

  # Workspace 1 was last seen over black when the bright wallpaper comes on workspace 2.
  workspace 1; wallpaper 000000
  poll_for 5 ink_is white || fail "dark text on a black wallpaper"
  workspace 2; wallpaper a6a6a6
  poll_for 5 ink_is dark || fail "white text on a bright wallpaper"
  same_everywhere dark "a bright wallpaper after a black one"

  # A middle grey, a little brighter than where the ink flips, after a black wallpaper and after a white one.
  for before in "000000 white" "ffffff dark"; do
    read -r before text <<< "$before"
    workspace 1; wallpaper "$before"
    poll_for 5 ink_is "$text" || fail "$(ink) text on #$before"
    sleep 0.5 # real time: the brightness that the bar was told last is that of this wallpaper
    wallpaper 929292
    poll_for 5 ink_is dark || fail "a middle grey after #$before: the text is $(ink), want dark"
    same_everywhere dark "a middle grey after #$before"
  done

  # A photo, from either side.
  wallpaper 000000; poll_for 5 ink_is white || fail "dark text on black"
  wallpaper wall; sleep 2 # real time
  want=$(ink)
  same_everywhere "$want" "a photo after a black wallpaper"
  wallpaper ffffff; poll_for 5 ink_is dark || fail "white text on white"
  wallpaper wall; sleep 2 # real time
  same_everywhere "$want" "a photo after a white wallpaper"
  picture photo
  echo "PASS"
'
echo "ok macos_bar"
