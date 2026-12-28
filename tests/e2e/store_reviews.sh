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
command -v tesseract > /dev/null || { echo "skip: no tesseract to read the window with"; exit 77; }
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
# The places this script clicks and measures are those of interface size 1, not of the default (1.1).
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$H/.config/andromeda/shell/config.toml"

export STORE POINTER STUB H
with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*" >&2; exit 1; }
  store() { HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$STORE" "$@"; }
  window() { "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.AppStore\")][0] // empty"; }
  # find WORDS: sets $at to the middle of these words on the screen; fails while they are not there.
  # The spaces between them do not count: a gap can be read as none.
  find() {
    grim "$OUT/words.png"
    read -r at <<< "$(OMP_THREAD_LIMIT=1 tesseract "$OUT/words.png" - --psm 6 tsv 2> /dev/null | awk -F"\t" -v words="${1// /}" "
      \$5 == 0 || \$12 == \"\" { text = \"\"; n = 0; next }
      { n++; start[n] = length(text) + 1; x[n] = \$7; text = text \$12 }
      from = index(text, words) {
        while (n > 1 && start[n] > from) n--
        print int((x[n] + \$7 + \$9) / 4), int((\$8 + \$10 / 2) / 2)
        exit
      }")"
    [[ -n $at ]]
  }
  # The words can be late, and they move until the page has settled.
  see() {
    wait_for "the window does not say \"$1\"" find "$1"
    settle_shell
    wait_for "\"$1\" left the window" find "$1"
  }
  click_at() { "$POINTER" 1440 900 move "$1" "$2" click 272 > /dev/null; }
  click() { see "$1"; click_at $at; }
  # A click beside the middle of the window, where a form or a question opens.
  middle() {
    local x y w h
    read -r x y w h <<< "$(window | jq -r "[.x, .y, .w, .h] | map(floor) | @tsv")"
    click_at $((x + w / 2 + $1)) $((y + h / 2 + $2))
  }
  wheel() { for _ in $(seq 14); do "$POINTER" 1440 900 notch "$1" > /dev/null; sleep 0.05; done; sleep 1; }
  type_in() { middle 0 "$1"; sleep 0.3; wtype -s 300 "$2"; sleep 0.2; }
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
  click "Show them"
  wait_for "the yes was not kept" called "AllowOpinions True"
  wait_for "the downloads were not asked for" called "Downloads org.kde.krita"
  wait_for "the reviews were not asked for" called "Reviews org.kde.krita"
  shot ratings-light
  grep -E "^(Downloads|Reviews) " "$STUB/calls" | grep -qv "org.kde.krita" && fail "another app was asked about too"

  "$POINTER" 1440 900 move 720 500 > /dev/null
  wheel -1
  click "715 people"
  click "Write a review"
  shot form-light
  middle -104 -145
  type_in -93 "Good for painting"
  type_in -44 "The brushes feel right."
  type_in 91 "Asha"
  shot written-light
  middle 171 181
  wait_for "the review was not written" called "WriteReview org.kde.krita 4 Good for painting|The brushes feel right.|Asha"
  shot published-light
  click "Take it back"
  shot take-back-light
  middle 68 41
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
