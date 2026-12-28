#!/usr/bin/env bash
# A bare bar has one ink on one wallpaper, on every workspace (user, 2026-12-28). It picks the ink from the last
# backdrop_luminance alone, so what it was sent must be on the right side of the ink flip (tokens ink_flip 0.55):
# a switch to a workspace last seen over another wallpaper sends nothing of that one, and a backdrop just across the
# flip is reported although it moved less than a visible step.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/dsk-wallpaper.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/dsk-wallpaper.fifo"

printf '\n[animation]\nenabled = true\n\n[colors]\nbackdrop = "#000000FF"\n\n[output."HEADLESS-1"]\nworkspaces = 2\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT
mkfifo "$FIFO"
exec {control_fd}<> "$FIFO"
LAYER_DSK_VERSION=25 LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 100 <&"$control_fd" > "$LOG" 2>&1 &
pids+=($!)
await_lines "$LOG" ready 1
printf 'color plain 00000000\n' >&"$control_fd"
await_lines "$LOG" "done plain " 1
printf 'dsk-probe on 1\n' >&"$control_fd"
await_lines "$LOG" "done on " 1

backdrop() {
  sed -i "s/^backdrop = .*/backdrop = \"$1\"/" "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload > /dev/null
}
latest() { grep '^dsk-luminance ' "$LOG" | tail -n1 | cut -d' ' -f2; }
reads() { awk -v l="$(latest)" -v t="$2" "BEGIN { exit !(l $1 t) }"; }
expect_reading() {
  await_until 100 0.05 reads "$1" "$2" || {
    echo "$3: luminance $(latest), want $1 $2"
    exit 1
  }
}

expect_reading '<' 0.1 "a black wallpaper on the first workspace"
# A window on each, clear of the bar, so the switch slides.
for at in 1 2; do
  "$ANDROMEDA" msg "workspace-switch:$at" > /dev/null
  "$ANDROMEDA_UNMAP_CLIENT" "wallpaper-$at" 300 200 > /dev/null 2>&1 &
  pids+=($!)
  await_window "wallpaper-$at"
done
"$ANDROMEDA" settle
backdrop "#A6A6A6FF"
expect_reading '>' 0.6 "a bright wallpaper on the second workspace"

before=$(grep -c '^dsk-luminance ' "$LOG")
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle
sleep 0.5 # real time: a wrong value goes at the start of the slide, and its correction 0.15 s after it
wrong=$(grep '^dsk-luminance ' "$LOG" | tail -n +"$((before + 1))" | awk '$2 < 0.55')
if [[ -n $wrong ]]; then
  echo "the same wallpaper read as another one on the way to the first workspace: ${wrong//$'\n'/, }"
  exit 1
fi

# 0.573 and 0.537 lie on either side of the flip, less than a visible step (0.04) apart.
backdrop "#929292FF"
expect_reading '<' 0.6 "a wallpaper just brighter than the flip"
expect_reading '>' 0.55 "a wallpaper just brighter than the flip"
backdrop "#898989FF"
expect_reading '<' 0.55 "a wallpaper just darker than the flip"
backdrop "#929292FF"
expect_reading '>' 0.55 "the wallpaper just brighter than the flip again"
echo "ok: $(latest)"
