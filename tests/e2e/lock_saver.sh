#!/usr/bin/env bash
# The screensaver over the lock screen. S1: it comes when nobody touches the lock screen, and moves with a live
# wallpaper. S2: the screen stays on while it plays, then turns off. S3: any key brings the lock screen back, and the
# session stays locked. S4: with a still picture it draws nothing; with play = "never" it does not come.
# Writes measured.txt (commits of the output, and processor time of the shell and the compositor, a second) and
# noctalia.log to $OUT (default ./artifacts/lock-saver). No shots: a capture is black while the session is locked.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-saver}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<TOML
[wallpaper.default]
path = "$ROOT/shell/tests/live_wallpaper/rings.svg"
[lockscreen.screensaver]
play = "always"
minutes = 1
TOML
export ROOT
with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  locked() { msg status | grep -q "\"locked\": true"; }
  dark() { "$ANDROMEDA" outputs --json | jq -e "all(.[]; .powered | not)" > /dev/null; }
  lit() { "$ANDROMEDA" outputs --json | jq -e "all(.[]; .powered)" > /dev/null; }
  shows() { (($(grep -c "screensaver on" "$OUT/noctalia.log" || true) >= $1)); }
  ends() { (($(grep -c "screensaver over" "$OUT/noctalia.log" || true) >= $1)); }
  commits() { "$ANDROMEDA" output-commits --json | jq -r ".\"HEADLESS-1\" // .ok.\"HEADLESS-1\""; }
  ticks() { local pid=$1; awk "{print \$14 + \$15}" "/proc/$pid/stat"; }
  config() { printf "%s\n" "$1" > "$RUNTIME/home/.config/andromeda/shell/live.toml"; sleep 1; }
  shell_pid=$(pgrep -P $$ -f "$(basename "$NOCTALIA")" | head -n 1)
  compositor_pid=$(pgrep -f "^$ANDROMEDA" | head -n 1)
  drawn() { msg debug-owners | awk -F"\t" "\$1 == \"shell/lockscreen\" { print \$4 }"; }
  measure() { # NAME: sets `rate`, the frames a second the lock screen drew over eight seconds, in tenths
    local c s w own
    own=$(drawn) c=$(commits) s=$(ticks "$shell_pid") w=$(ticks "$compositor_pid")
    sleep 8 # real time: the measurement window
    rate=$(( ($(drawn) - own) * 10 / 8 ))
    echo "MEASURED $1: $((rate / 10)).$((rate % 10)) frames/s, screen $(( ($(commits) - c) / 8 ))/s, shell $(( ($(ticks "$shell_pid") - s) / 8 ))%, compositor $(( ($(ticks "$compositor_pid") - w) / 8 ))% of a core" | tee -a "$OUT/measured.txt"
  }
  # A keyboard must exist before the lock surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &
  sleep 0.3
  WAIT_S=15 wait_for "the panel prewarm did not finish" grep -q "panel prewarm done" "$OUT/noctalia.log"

  [[ $(msg session lock) == ok ]] || fail "lock refused"
  WAIT_S=10 wait_for "did not lock" locked
  start=$SECONDS
  sleep 8
  ! shows 1 || fail "S1: it came while the lock screen was just locked"
  WAIT_S=20 wait_for "S1: the screensaver did not come" shows 1
  sleep 2 # real time: it fades in
  measure "a live wallpaper"
  # A headless screen has no rhythm of its own that would hold 30 to 30.
  ((rate > 10 && rate <= 360)) || fail "S1: $rate tenths of a frame a second"
  echo "S1 pass"

  while ((SECONDS - start < 45)); do sleep 1; done
  lit || fail "S2: the screen turned off while it plays"
  WAIT_S=40 wait_for "S2: the screen stays on" dark
  WAIT_S=5 wait_for "S2: the screensaver goes on behind a dark screen" ends 1
  locked || fail "S2: not locked any more"
  echo "S2 pass"

  config "[wallpaper.default]
path = \"$ROOT/andromeda-ui/assets/andromeda-wallpaper.png\""
  msg dpms-on > /dev/null
  WAIT_S=10 wait_for "the screen stays dark" lit
  WAIT_S=25 wait_for "S3: it did not come again" shows 2
  sleep 3
  measure "a still picture"
  ((rate <= 5)) || fail "S4: a still picture draws $rate tenths of a frame a second"
  wtype -k Return
  WAIT_S=5 wait_for "S3: a key did not bring the lock screen back" ends 2
  sleep 1
  locked || fail "S3: a key unlocked the session"
  ! grep -qi "authenticat.*fail\|password.*reject" "$OUT/noctalia.log" || fail "S3: the key that woke it was sent as a password"
  echo "S3 pass"

  config "[lockscreen.screensaver]
play = \"never\""
  sleep 20
  ! shows 3 || fail "S4: it came though it is set to never"
  locked || fail "S4: not locked any more"
  echo "S4 pass"
'
echo "PASS; artifacts: $OUT"
