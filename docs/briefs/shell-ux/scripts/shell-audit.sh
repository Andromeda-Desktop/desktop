#!/usr/bin/env bash
# Shell UX walkthrough (installed shell): bar, launcher, control center, notifications, clipboard.
# CASE = bar | launcher | more | cc | notif. Headless 1280x720, clean home.
set -euo pipefail
WT=${WT:-$(cd "$(dirname "$0")/../../../.." && pwd -P)}
OUT=${OUT:-$(pwd)/artifacts/shell-ux/$CASE}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
export NOCTALIA=${NOCTALIA:-/usr/bin/andromeda-shell}
source "$WT/tests/e2e/lib.sh"
rm -rf "$OUT"; mkdir -p "$OUT"
export OUT CASE POINTER=$WT/compositor/build-debug/tests/pointer-client
trap rm_runtime EXIT
boot_headless 1

with_noctalia '
  snap() { sleep "${2:-1.2}"; grim "$OUT/$1.png"; echo "shot $1" >> "$OUT/result.txt"; }
  note() { echo "$*" | tee -a "$OUT/result.txt"; }
  msg() { "$NOCTALIA" msg "$@" > /dev/null 2>&1 || note "msg $* failed"; }
  # evdev codes: Esc 1, Tab 15, Enter 28, Down 108, Up 103, Left 105, Right 106, Backspace 14
  tap() { local a=() k; for k in "$@"; do a+=(tap "$k" pause 120); done; "$POINTER" 1280 720 "${a[@]}" > /dev/null; sleep 0.5; }
  ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
  "$POINTER" 1280 720 keyboard-only mod none pause 300000 > /dev/null 2>&1 &
  poll_for 5 grep -q "keyboard: bound" "$OUT/noctalia.log" || note "keyboard not bound"
  poll_for 8 grep -q "uploaded .*wallpaper" "$OUT/noctalia.log" || note "no wallpaper"
  sleep 1
  case $CASE in
    bar)
      snap desktop
      "$ANDROMEDA" layers --json > "$OUT/layers.json"
      for x in 1250 1200 1150 1100 640 30; do ptr move $x 12 pause 900; snap "hover-$x" 0.3; done ;;
    launcher)
      msg panel-open launcher; snap open
      tap 108 108; snap arrows
      tap 1; snap closed
      for q in term "2+2*3" calc zzzqqq "settings wifi" "notes.txt" "a very long query that keeps going past the width of the field"; do
        msg panel-open launcher "$q"; snap "q-${q//[^a-z0-9]/_}" 1.5; tap 1; sleep 0.4
      done
      msg panel-open launcher term; sleep 1.5; tap 28; sleep 3
      note "after Enter on term: $("$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id?) | .app_id] | join(\",\")")"
      snap launched ;;
    more)
      for q in wifi "dark mode" bluetooth display settings "/pan wifi" "/pan dark" apps; do
        msg panel-open launcher "$q"; snap "q-${q//[^a-z0-9]/_}" 1.5; tap 1; sleep 0.4
      done
      for x in 1190 1222 1250 640 25 55; do ptr move $x 14 pause 1500; snap "tip-$x" 0.2; ptr move 640 400; sleep 0.4; done ;;
    cc)
      msg panel-open control-center quick; snap cc-open 1.5
      "$ANDROMEDA" layers --json > "$OUT/layers.json"
      tap 15 15 15; snap cc-tab
      tap 1; snap cc-closed
      msg panel-open notification-center; snap nc-empty 1.5; tap 1
      msg panel-open clipboard; snap clip-empty 1.5; tap 1 ;;
    notif)
      ns() { notify-send "$@" 2> /dev/null || note "notify-send failed: $*"; }
      ns -a Terminal "Build finished" "just build files took 2 m 14 s"; snap toast-1 0.8
      ns -a Mail -u critical "Server down" "prod-eu-1 is not answering since 09:12. Three retries failed; the load balancer has taken it out of the pool."; snap toast-critical 0.8
      for i in 1 2 3 4 5; do ns -a Chat "Message $i" "hello $i"; done; snap toast-burst 0.8
      (timeout 30 notify-send -a Updates -A "install=Install now" -A "later=Later" "Updates ready" "12 packages can be installed" > "$OUT/action.txt" 2>&1 &)
      snap toast-actions 0.8
      sleep 8; snap after-timeout 0.2
      msg panel-open notification-center; snap nc-list 1.5
      tap 1 ;;
  esac
'
