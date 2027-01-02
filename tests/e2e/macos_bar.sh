#!/usr/bin/env bash
# The bar of the macOS layout (docs/design/rulebook/08-layout.md and 05-material-depth.md; user, 2026-12-28).
# Fails when:
#   - it shows the numbers or a live capsule while nothing runs, or the other layouts lose theirs,
#   - a running timer does not show in it, or stays once it is stopped,
#   - the switches in Settings do not bring the two back,
#   - its text is white on one workspace and dark on another over the same wallpaper, or depends on the wallpaper before,
#   - it has frost on an even wallpaper, or none on one that is bright in one place and dark in another, or its text does
#     not read over some part of that one, or the frost does not come to rest.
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
for grey in 000000 404040 808080 929292 a6a6a6 ffffff; do magick -size 1920x1080 "xc:#$grey" "$RUNTIME/$grey.png"; done
magick -size 960x1080 xc:white xc:black +append "$RUNTIME/split.png"
magick -size 960x1080 xc:black xc:white +append "$RUNTIME/split-turned.png"
magick -size 480x1080 xc:black "xc:#606060" "xc:#a0a0a0" xc:white +append "$RUNTIME/steps.png"
for x in 200 440 930 1400 1700; do
  magick -size 1920x1080 xc:white -fill black -draw "rectangle $x,0 $((x + 159)),1079" "$RUNTIME/black-gap-$x.png"
  magick -size 1920x1080 xc:black -fill white -draw "rectangle $x,0 $((x + 159)),1079" "$RUNTIME/white-gap-$x.png"
done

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

  # What the bar stands on, above and below its text: "<veiled 0|1> <worst contrast of the text>" for the ink it has.
  # The wallpapers of this part are grey, so the wallpaper itself gives what an unveiled bar would show.
  behind() { # WALLPAPER
    "$ANDROMEDA" settle > /dev/null
    grim -g "0,0 1920x32" -t ppm "$OUT/behind.ppm"
    magick "$RUNTIME/$1.png" -crop 1920x32+0+0 +repage -depth 8 "$OUT/bare.ppm"
    python3 -I - "$OUT/behind.ppm" "$OUT/bare.ppm" "$(ink)" <<"PY"
import sys
def read(path):
    _, w, _, _, px = open(path, "rb").read().split(maxsplit=4)
    return int(w), px
def light(v):
    v /= 255
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
(w, now), (_, bare) = read(sys.argv[1]), read(sys.argv[2])
white = sys.argv[3] == "white"
worst, veiled = 21.0, 0
# Over and under the text, where no glyph is; halfway between is what lies behind it.
above, below = 3 * 3 * w, 3 * 28 * w
for x in range(4, w - 4):
    v = (now[above + 3 * x + 1] + now[below + 3 * x + 1]) / 2
    was = bare[above + 3 * x + 1]
    label = (244 if white else 20) * 0.92 + v * 0.08
    a, b = sorted((light(label), light(v)))
    worst = min(worst, (b + 0.05) / (a + 0.05))
    # Away from an edge of the wallpaper, which the blur spreads.
    if all(bare[above + 3 * k + 1] == was for k in (max(0, x - 80), min(w - 1, x + 80))):
        veiled += abs(v - was * (1 - (0.21 if white else 0))) > 6
print(int(veiled > w // 4), f"{worst:.2f}")
PY
  }
  clear() { [[ $(behind "$1") == 0* ]]; }
  readable() { behind "$1" | awk "{ exit !(\$2 >= 4.3) }"; }

  # Even wallpapers have no frost, whatever was there before.
  for even in 000000 404040 808080 929292 a6a6a6 ffffff; do
    wallpaper split; sleep 1.5 # real time
    wallpaper "$even"; sleep 1.5 # real time
    poll_for 5 clear "$even" || fail "the even wallpaper #$even has frost: $(behind "$even")"
  done
  # Over mixed ones the text reads over every part, which it cannot without frost; a part as wide as a menu title counts
  # wherever it lies.
  for mixed in split split-turned black-gap-{200,440,930,1400,1700} white-gap-{200,440,930,1400,1700} steps; do
    wallpaper 808080; sleep 1 # real time
    wallpaper "$mixed"; sleep 1.5 # real time
    poll_for 5 readable "$mixed" || fail "text on $mixed reads only $(behind "$mixed"), want 4.3:1"
    picture "$mixed"
  done
  # It rests: what the frost covers does not change what is measured under it.
  wallpaper split; sleep 2 # real time
  behind split > /dev/null; cp "$OUT/behind.ppm" "$OUT/rest.ppm"
  for i in 1 2 3 4 5 6; do
    sleep 0.5 # real time
    before=$(head -c 5800 "$OUT/rest.ppm" | md5sum)
    behind split > /dev/null
    [[ $(head -c 5800 "$OUT/behind.ppm" | md5sum) == "$before" ]] || fail "the frost does not come to rest"
  done
  echo "PASS"
'
echo "ok macos_bar"
