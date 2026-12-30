#!/usr/bin/env bash
# A live wallpaper (an SVG that moves) draws no more than its smoothness allows while it can be seen, and
# nothing at all while a window covers it, with Reduce Motion, when it is set to never play, behind the lock and with
# the screen off. Behind the lock the lock screen plays it instead.
# Writes measured.txt (commits of the output, and processor time of the shell and the compositor, a second) and
# screenshots to $OUT (default ./artifacts/live-wallpaper).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/live-wallpaper}
WALL=${WALL:-$(cd "$(dirname "$0")/../.." && pwd)/shell/tests/live_wallpaper/rings.svg}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<TOML
[bar.default]
start = []
center = []
end = [ "session" ]
[lockscreen]
lock_after_screen_off = false
[wallpaper.default]
path = "$WALL"
TOML

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  commits() { "$ANDROMEDA" output-commits --json | jq -r ".\"HEADLESS-1\" // .ok.\"HEADLESS-1\""; }
  ticks() { local pid=$1; awk "{print \$14 + \$15}" "/proc/$pid/stat"; }
  shell_pid=$(pgrep -P $$ -f "$(basename "$NOCTALIA")" | head -n 1)
  compositor_pid=$(pgrep -f "^$ANDROMEDA" | head -n 1)
  # The frames that the wallpaper and the lock screen drew, and those of the rest of the shell.
  drawn() { msg debug-owners | awk -F"\t" "\$1 == \"shell/wallpaper\" || \$1 == \"shell/lockscreen\" { own += \$4; next } \$4 ~ /^[0-9]+\$/ { rest += \$4 } END { print own + 0, rest + 0 }"; }
  # measure NAME: sets `rate`, the frames a second it drew over eight seconds, in tenths, and `screen`, the output commits.
  measure() {
    local c s w own rest own2 rest2
    read -r own rest < <(drawn)
    c=$(commits) s=$(ticks "$shell_pid") w=$(ticks "$compositor_pid")
    sleep 8 # real time: the measurement window
    screen=$(( ($(commits) - c) * 10 / 8 ))
    read -r own2 rest2 < <(drawn)
    rate=$(( (own2 - own) * 10 / 8 ))
    echo "MEASURED $1: $((rate / 10)).$((rate % 10)) frames/s, the rest of the shell $(( rest2 - rest )) in 8 s, screen $((screen / 10)).$((screen % 10))/s, shell $(( ($(ticks "$shell_pid") - s) / 8 ))%, compositor $(( ($(ticks "$compositor_pid") - w) / 8 ))% of a core" | tee -a "$OUT/measured.txt"
  }
  still() { # NAME: comes to rest within 15 seconds
    local before
    for _ in 1 2 3 4 5; do
      before=$(commits)
      sleep 3
      [[ $(commits) == "$before" ]] && { measure "$1"; ((rate <= 5 && screen <= 5)) || continue; return 0; }
    done
    fail "$1: the wallpaper goes on drawing"
  }
  moves() { # NAME MOST
    for _ in $(seq 10); do measure "$1"; ((rate > 10)) && break; done
    ((rate > 10)) || fail "$1: nothing moves"
    ((rate <= $2 * 11)) || fail "$1: $rate tenths of a frame a second, over $2"
  }
  config() { printf "%s\n" "$1" > "$RUNTIME/home/.config/andromeda/shell/live.toml"; sleep 1; }

  WAIT_S=15 wait_for "the panel prewarm did not finish" grep -q "panel prewarm done" "$OUT/noctalia.log"
  moves "in sight" 30
  grim "$OUT/a.png"
  sleep 4
  grim "$OUT/b.png"
  ! cmp -s "$OUT/a.png" "$OUT/b.png" || fail "two pictures four seconds apart are the same"

  config "[wallpaper.live]
smoothness = \"low\"
motion = \"calm\""
  moves "low and calm" 15

  foot --fullscreen sh -c "exec sleep 600" > /dev/null 2>&1 &
  window=$!
  wait_for "no window" bash -c "\"$ANDROMEDA\" windows --json | jq -e \"length > 0\" > /dev/null"
  still "covered by a window"
  kill "$window"; wait "$window" 2> /dev/null || true
  moves "in sight again" 15

  printf "\n[appearance]\nreduce_motion = true\n" >> "$RUNTIME/andromeda.toml"
  "$ANDROMEDA" msg config-reload > /dev/null
  still "with Reduce Motion"
  sed -i "s/^reduce_motion = true/reduce_motion = false/" "$RUNTIME/andromeda.toml"
  "$ANDROMEDA" msg config-reload > /dev/null
  moves "without it again" 15

  "$ANDROMEDA" msg dpms-off > /dev/null
  still "with the screen off"
  "$ANDROMEDA" msg dpms-on > /dev/null
  moves "with the screen on again" 15

  [[ $(msg session lock) == ok ]] || fail "lock refused"
  sleep 2
  moves "on the lock screen" 20
  grim "$OUT/lock.png"
'
(
  boot_headless 1
  cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<TOML
[bar.default]
start = []
center = []
end = [ "session" ]
[wallpaper.default]
path = "$WALL"
[wallpaper.live]
play = "never"
TOML
  with_noctalia '
    commits() { "$ANDROMEDA" output-commits --json | jq -r ".\"HEADLESS-1\" // .ok.\"HEADLESS-1\""; }
    WAIT_S=15 wait_for "the panel prewarm did not finish" grep -q "panel prewarm done" "$OUT/noctalia.log"
    rested() { local n; n=$(commits); sleep 3; [[ $(commits) == "$n" ]]; }
    WAIT_S=20 wait_for "a wallpaper set to never play draws" rested
    echo "never: at rest" | tee -a "$OUT/measured.txt"
  '
)
echo "PASS; artifacts: $OUT"
