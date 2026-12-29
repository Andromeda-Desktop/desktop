#!/usr/bin/env bash
# A question of an app that comes while a screenshot holds a still of the screen shows above the still: a question that
# nobody sees would still take the keys.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly STILL_LOG="$ANDROMEDA_RUNTIME_DIR/consent-still.log"
readonly STILL_FIFO="$ANDROMEDA_RUNTIME_DIR/consent-still.fifo"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/consent-still.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[colors]
backdrop = "#2040A0FF"
warning = "#00FF00FF"
CONF
"$ANDROMEDA" msg config-reload > /dev/null

pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT
mkfifo "$STILL_FIFO"
exec {still_fd}<> "$STILL_FIFO"
"$ANDROMEDA_STILL_CLIENT" <&"$still_fd" > "$STILL_LOG" 2>&1 &
pids+=($!)
await_lines "$STILL_LOG" ready 1
printf 'still quiet\noverlay HEADLESS-1 FFFF0000 64 64\n' >&"$still_fd"
await_lines "$STILL_LOG" 'still 1 done' 1
await_lines "$STILL_LOG" 'overlay-mapped HEADLESS-1' 1

SECURITY_CONTEXT_APP_ID=org.andromeda.Asking "$ANDROMEDA_SECURITY_CONTEXT_CLIENT" "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 \
  overlay-layer > /dev/null 2>&1 &
pids+=($!)
await_lines "$ANDROMEDA_LOG" ".*layer-shell access requested app='org.andromeda.harness/org.andromeda.Asking'" 1
"$ANDROMEDA" settle > /dev/null

grim -o HEADLESS-1 "$SHOT"
green=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'g > 0.9 && r < 0.2 && b < 0.2' 1280x720+0+0)
if ((green < 200)); then
  echo "the question is not on screen while a still holds: $green pixels of its border"
  exit 1
fi
if grep -q '^still 1 failed' "$STILL_LOG"; then
  echo "the question ended the still"
  exit 1
fi
echo "a question shows above the still of a screenshot"
