#!/usr/bin/env bash
# The clock pill of the islands bar is the live island (docs/design/rulebook/09a-components-chrome.md 9.2): a ringing call
# grows it into a card, an answered one runs inside it, pointing at the pill opens the card again, and a level shows in
# the clock's place. The pills beside it give way while it is open and are back in their places after. Fails when one of
# these does not happen or when anything beside a clock at rest changes. The phone is
# tests/e2e/fake_link_daemon.py. Shots for the eye go to $OUT.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/clock-island}")
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
H=$RUNTIME/home
printf '\n[weather]\nenabled = false\n\n[widget.stats]\nvalues = ["cpu", "memory"]\n' >> "$H/.config/andromeda/shell/config.toml"
export POINTER ROOT RUNTIME

with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*"; exit 1; }
  mkfifo "$RUNTIME/phone"
  python3 -u "$ROOT/tests/e2e/fake_link_daemon.py" < "$RUNTIME/phone" > "$OUT/link.log" 2>&1 &
  exec 9> "$RUNTIME/phone"
  wait_for "the phone did not start" grep -q "^READY" "$OUT/link.log"
  call() { echo "e2e-phone|$1|+977 1|Maya Rai|" >&9; }
  activity() { [[ $("$NOCTALIA" msg live-activity) == $1 ]]; }
  # The pill, what is beside it on the bar, and where only an open card reaches: a level ends at 50, a card at 68. The
  # shadow of a level falls there too, half as strong as the glass.
  pill="560,8 160x32"; before="0,0 556x46"; after="724,0 320x46"; card="480,60 320x6"
  beside() { grim -t ppm -g "$before" "$OUT/$1-before.ppm"; grim -t ppm -g "$after" "$OUT/$1-after.ppm"; }
  # Nothing moved: a word or an edge that did is dozens of steps off. The glass is sampled anew when something opens near
  # it and can round one step off, and the shadow of the card falls a little on what is right above it (columns $4 to $5).
  # The numbers of the stats (from column $6 to $7) change by themselves; the edges of their pill count.
  still() { # NAME NAME SIDE FROM TO [FROM TO]
    python3 -I -c "
import sys
def read(path):
    d = open(path, \"rb\").read().split(maxsplit=4)
    return int(d[1]), d[4]
(w, a), (_, b) = read(sys.argv[1]), read(sys.argv[2])
left, right, own, end = map(int, (sys.argv[3:] + [\"0\", \"0\"])[:4])
near = far = 0
for i in range(len(a)):
    step = abs(a[i] - b[i])
    if own <= i // 3 % w < end:
        continue
    if step and left <= i // 3 % w < right:
        near = max(near, step)
    elif step:
        far = max(far, step)
print(sys.argv[2].split(\"/\")[-1], \"largest step above the card\", near, \"elsewhere\", far)
sys.exit(near > 24 or far > 2)" "$OUT/$1-$3.ppm" "$OUT/$2-$3.ppm" "${@:4}"
  }
  shoot() { # NAME
    settle_shell
    stable_grim -g "$before" "$OUT/$1-before.png"
    stable_grim -g "$after" "$OUT/$1-after.png"
    beside "$1"
    grim -g "$pill" "$OUT/$1-pill.png"
    grim -t ppm -g "$card" "$OUT/$1-card.ppm"
    grim -g "240,0 800x160" "$OUT/$1.png"
  }
  same() { cmp -s "$OUT/$1-$3.png" "$OUT/$2-$3.png"; }
  row_kept() { still idle "$1" before 440 556 440 544 && still idle "$1" after 0 120 || fail "$1: something beside the clock changed"; }
  gave_way() { ! still idle "$1" before 440 556 440 544 && ! still idle "$1" after 0 120 || fail "$1: the pills beside the clock did not give way"; }
  shown() { python3 -I -c "
import sys
a, b = (open(p, \"rb\").read() for p in sys.argv[1:])
sys.exit(sum(abs(x - y) for x, y in zip(a, b)) / len(a) <= 11)" "$OUT/idle-card.ppm" "$OUT/now.ppm"; }
  shows() { grim -t ppm -g "$card" "$OUT/now.ppm"; if shown; then [[ $1 == open ]]; else [[ $1 == closed ]]; fi; }

  "$POINTER" 1280 720 move 900 500 > /dev/null
  shoot idle

  call ringing
  wait_for "the call did not reach the bar" activity "Maya Rai*"
  poll_for 5 shows open || fail "a ringing call opened no card under the clock"
  sleep 1 # real time: the card springs open
  shoot ringing
  gave_way ringing

  call active
  poll_for 6 shows closed || fail "the card stayed after the call was answered"
  shoot call
  row_kept call
  same idle call pill && fail "the clock does not show the running call"
  # Someone else sees the screen (this client holds a capture session, as a screen share does): the call names nobody.
  "$ROOT/compositor/build-debug/tests/capture-client" > "$OUT/capture.log" 2>&1 &
  capture=$!
  wait_for "a shared screen names the caller" activity "Phone call*"
  kill "$capture"
  wait_for "the caller did not come back after the share" activity "Maya Rai*"

  "$POINTER" 1280 720 move 640 24 pause 60 move 640 300 > /dev/null
  sleep 1
  shows closed || fail "a pointer that only brushed past opened the card"
  "$POINTER" 1280 720 move 640 24 > /dev/null
  poll_for 4 shows open || fail "pointing at the clock did not open the call"
  shoot pointed
  gave_way pointed
  "$POINTER" 1280 720 move 640 60 > /dev/null
  sleep 1
  shows open || fail "the card closed under the pointer"
  "$POINTER" 1280 720 move 900 500 > /dev/null
  poll_for 4 shows closed || fail "the card stayed after the pointer left"

  call ended
  wait_for "the call did not end" activity none
  "$NOCTALIA" msg volume-osd 60 > /dev/null
  sleep 0.6
  shows closed || fail "the level opened a card"
  beside level; grim -g "$pill" "$OUT/level-pill.png"
  gave_way level
  if same idle level pill; then fail "the level did not show in the clock"; fi
  sleep 4 # real time: the level leaves
  shoot back
  row_kept back
'
echo "ok clock_island"
