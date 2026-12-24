#!/usr/bin/env bash
# Ratings, reviews and download counts in the app store's window, end to end over a stand-in for the store's service
# (store_stub.py), in the real shell at scale 2: nothing is asked for before the user says yes, and a review is written
# and taken back. No review leaves this computer. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/store-reviews}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
STORE=${STORE:-$ROOT/apps/store/build/andromeda-app-store}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
[[ -x $STORE ]] || { echo "skip: no $STORE"; exit 77; }
STUB=$RUNTIME/store
H=$RUNTIME/home
mkdir -p "$STUB/applications" "$RUNTIME/dbus-services" "$H/.local/share"
ln -s "$STUB/applications" "$H/.local/share/applications"
sed "s|</busconfig>|<servicedir>$RUNTIME/dbus-services</servicedir></busconfig>|" \
  "$E2E_DIR/private-bus.conf" > "$RUNTIME/activation-bus.conf"
cat > "$RUNTIME/dbus-services/org.andromeda.Store1.service" <<SERVICE
[D-BUS Service]
Name=org.andromeda.Store1
Exec=/usr/bin/python3 -I "$E2E_DIR/store_stub.py" "$STUB"
SERVICE
PRIVATE_BUS_CONFIG="$RUNTIME/activation-bus.conf" boot_headless 1
printf '\n[output.HEADLESS-1]\nmode = "2880x1800@60"\nscale = 2\n' >> "$RUNTIME/andromeda.toml"

export STORE POINTER STUB H
with_noctalia '
  WAIT_S=5
  fail() { echo "FAIL: $*" >&2; exit 1; }
  store() { HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$STORE" "$@"; }
  window() { "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.AppStore\")][0] // empty"; }
  # A click at a point of the window; negative x counts from its right edge.
  click() {
    local x y w
    read -r x y w <<< "$(window | jq -r "[.x, .y, .w] | map(floor) | @tsv")"
    "$POINTER" 1440 900 move $((x + ($1 < 0 ? w : 0) + $1)) $((y + $2)) click 272 > /dev/null
  }
  wheel() { for _ in $(seq 14); do "$POINTER" 1440 900 notch "$1" > /dev/null; sleep 0.05; done; sleep 1; }
  type_in() { click "$1" "$2"; sleep 0.3; wtype -s 300 "$3"; sleep 0.2; }
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  store appstream:org.kde.krita > "$OUT/store.log" 2>&1 &
  app=$!
  wait_for "the store drew no first frame" grep -q "first frame" "$OUT/store.log"
  wait_for "the store did not follow the light scheme" grep -q "scheme light" "$OUT/store.log"
  "$POINTER" 1440 900 move 720 500 > /dev/null
  wheel 1
  shot question-light
  grep -Eq "^(Downloads|Reviews) " "$STUB/calls" 2> /dev/null && fail "a service was asked before the user said yes"
  click 807 573
  wait_for "the yes was not kept" called "AllowOpinions True"
  wait_for "the downloads were not asked for" called "Downloads org.kde.krita"
  wait_for "the reviews were not asked for" called "Reviews org.kde.krita"
  shot ratings-light
  grep -E "^(Downloads|Reviews) " "$STUB/calls" | grep -qv "org.kde.krita" && fail "another app was asked about too"

  "$POINTER" 1440 900 move 720 500 > /dev/null
  wheel -1
  click 403 145
  sleep 0.5
  click -75 97
  sleep 0.6
  shot form-light
  click 516 265
  type_in 600 317 "Good for painting"
  type_in 600 390 "The brushes feel right."
  type_in 600 501 "Asha"
  shot written-light
  click 790 591
  wait_for "the review was not written" called "WriteReview org.kde.krita 4 Good for painting|The brushes feel right.|Asha"
  shot published-light
  click 815 195
  sleep 0.6
  click 688 451
  wait_for "the review was not taken back" called "TakeBackReview org.kde.krita"
  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "the store did not follow the dark scheme" grep -q "scheme dark" "$OUT/store.log"
  shot reviews-dark

  # Neither service gives a good answer: the page of another app is whole without them.
  touch "$STUB/silent"
  store appstream:org.gimp.GIMP > /dev/null 2>&1 || fail "a second start did not hand its address over"
  wait_for "the downloads of the other app were not asked for" called "Downloads org.gimp.GIMP"
  wait_for "the reviews of the other app were not asked for" called "Reviews org.gimp.GIMP"
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  "$POINTER" 1440 900 move 720 500 > /dev/null
  shot silent-top
  wheel 1
  shot silent-bottom
  kill -0 "$app" || fail "the store ended by itself"
  kill "$app"; wait "$app" 2> /dev/null || true
'
echo "PASS; artifacts: $OUT"
