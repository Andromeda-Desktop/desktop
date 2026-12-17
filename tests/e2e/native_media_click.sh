#!/usr/bin/env bash
set -euo pipefail
# A media card click presents the playing window, not a guessed Player window.
OUT=${OUT:-$(pwd)/artifacts/native-media-click}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client PLAYER=$ROOT/apps/player/build/andromeda-player
export ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS=ao=null
boot_headless 1
run "$ANDROMEDA" log-level debug >/dev/null
run "$ANDROMEDA" config set general.focus_on_activate false >/dev/null
ffmpeg -loglevel error -f lavfi -i color=c=0x143451:size=320x240:rate=12 -t 120 -metadata title="Golden Sunset" -c:v libx264 -preset ultrafast "$RUNTIME/home/Golden Sunset.mkv"
cat > "$RUNTIME/run.sh" <<'TEST'
APP=dev.andromeda.Player
fail() { echo "FAIL: $*"; "$ANDROMEDA" windows --json; "$NOCTALIA" msg panel-state; grep -F 'xdg-activation policy' "$OUT/andromeda.log" || true; exit 1; }
win() { "$ANDROMEDA" windows --json | jq -ce --arg id "$1" '[..|objects|select(.app_id?==$id and .w>0)]|first // empty'; }
focus() { win "$1" | jq -e '.focused==true' >/dev/null; }
playing() { gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player -o /org/mpris/MediaPlayer2 -m org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player PlaybackStatus 2>/dev/null | grep -q Playing; }
pip() { gdbus call --session -d "$APP" -o /dev/andromeda/Player -m org.freedesktop.Application.ActivateAction view.pip '[]' '{}' >/dev/null; }
closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
shown() { [[ $("$NOCTALIA" msg panel-state) == "control-center detail-media" ]]; }
moved() { [[ $(grep -c "video moved to a new window" "$OUT/player.log" || true) -ge $1 ]]; }
gone() { ! win "$APP.PiP" >/dev/null; }
"$POINTER" 1280 720 keyboard-only mod none pause 160000 >/dev/null 2>&1 &
"$PLAYER" "$HOME/Golden Sunset.mkv" > "$OUT/player.log" 2>&1 &
wait_for "Player not mapped" win "$APP"
wait_for "Player is not playing" playing
sleep 1
check() {
  local stage=$1 target=$2 px py pw ph other dx dy before count
  foot --config=/dev/null --app-id="decoy-$stage" --title="decoy-$stage" sh -c 'sleep 120' > "$OUT/decoy-$stage.log" 2>&1 &
  wait_for "focus did not move to decoy" focus "decoy-$stage"
  "$ANDROMEDA" windows --json > "$OUT/$stage-before.json"
  "$NOCTALIA" msg panel-open control-center detail-media >/dev/null
  wait_for "no Media page" shown
  sleep 1.3
  "$NOCTALIA" msg status >/dev/null
  shown || fail "$stage: media page changed before click"
  read -r px py pw ph other <<< "$("$NOCTALIA" msg panel-rect)"
  echo "$stage panel: $px $py $pw $ph"
  grim "$OUT/$stage-card.png"
  before=$(wc -l < "$OUT/andromeda.log")
  dx=137
  if [[ $stage == pip ]]; then dx=45; fi
  for dy in 98 82 112; do
    echo "$stage: click at $((px+dx)), $((py+dy))"
    "$POINTER" 1280 720 move "$((px+dx))" "$((py+dy))" pause 80 click 272 >/dev/null
    if poll_for 1 closed; then break; fi
    shown || fail "$stage: unexpected panel transition"
  done
  if ! closed; then
    echo "CARD_HIT_MISSED $stage"
    fail "$stage: card stayed open after title/art clicks"
  fi
  wait_for "$stage: wrong window focused" focus "$target"
  sleep 0.5
  focus "$target" || fail "$stage: focus changed after settlement"
  "$ANDROMEDA" windows --json > "$OUT/$stage-after.json"
  grim "$OUT/$stage-after.png"
  tail -n +"$((before+1))" "$OUT/andromeda.log" | grep 'xdg-activation policy' | tee "$OUT/$stage-policy.txt"
  [[ $(grep -c "xdg-activation policy target_app_id='dev.andromeda.Player" "$OUT/$stage-policy.txt") == 1 ]] || fail "$stage: wrong activation count"
  grep -F "target_app_id='$target' trusted=true compositor_issued=false input_backed=true mapped=true" "$OUT/$stage-policy.txt" | grep -q 'action=focus' || fail "$stage: no input-backed activation for $target"
  playing || fail "$stage: playback stopped"
  echo "PASS $stage: active pointer click -> $target, only one activation and playback continues"
}
check main "$APP"
pip
wait_for "PiP not mapped" win "$APP.PiP"
wait_for "no PiP reparent" moved 1
check pip "$APP.PiP"
pip
wait_for "PiP did not go away" gone
wait_for "main not restored" moved 2
check restored "$APP"
TEST
with_noctalia 'source "$RUNTIME/run.sh"'
