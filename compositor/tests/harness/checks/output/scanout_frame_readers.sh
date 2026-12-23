#!/usr/bin/env bash
# harness: outputs=2
# Direct scanout stops while something reads the output's frame back: a mirror, and zoom across a config reload. It
# also stops for a window drawn through an alpha multiplier, which a plane cannot show.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

left() { "$ANDROMEDA" outputs | awk -v n="$1" '$1 == n {f = 1; next} f && /Position:/ {split($2, p, ","); print p[1]; exit}'; }
LEFT=$(left HEADLESS-1)
readonly LEFT LOG="$ANDROMEDA_RUNTIME_DIR/alpha.log" FIFO="$ANDROMEDA_RUNTIME_DIR/alpha-control"
printf '\n[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA_POINTER_CLIENT" 2560 720 move $((LEFT + 640)) 360 mod none
mkfifo "$FIFO"
exec {control}<> "$FIFO"
"${ANDROMEDA_SURFACE_PROTOCOLS_CLIENT:-./build-debug/tests/surface-protocols-client}" alpha <&"$control" > "$LOG" 2>&1 &
await_events "$LOG" mapped 1
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
output=$("$ANDROMEDA" windows --json | jq -r '.[0].output')
other=HEADLESS-1
[[ $output == HEADLESS-1 ]] && other=HEADLESS-2

# The pointer moves on every try: the cursor returns to its plane some frames after a software lock ends.
expect() {
  local want=$1 state=
  for try in $(seq 90); do
    "$ANDROMEDA_POINTER_CLIENT" 2560 720 move $((LEFT + 600 + try % 2)) 360 mod none
    state=$("$ANDROMEDA" outputs --json | jq -r --arg o "$output" '.[] | select(.name == $o) | .direct_scanout | "\(.active) \(.reason)"')
    [[ $state == "$want" ]] && return 0
    sleep 0.01
  done
  echo "$2: direct scanout is '$state', expected '$want'"
  exit 1
}
expect "true null" "an opaque fullscreen window"
echo "alpha 0.5" >&"$control"
expect "false effects" "a half-transparent fullscreen window"
echo "alpha 1" >&"$control"
expect "true null" "the window opaque again"

"$ANDROMEDA" msg zoom-in > /dev/null
expect "false disabled" "zoom"
printf '\n[appearance]\ncorner_radius = 0\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle
expect "false disabled" "a config reload while zoomed"
"$ANDROMEDA" msg zoom-reset > /dev/null
expect "true null" "after zoom"

cp "$ANDROMEDA_CONFIG" "$ANDROMEDA_RUNTIME_DIR/alone.toml"
printf '\n[output.%s]\nmirror = "%s"\n' "$other" "$output" >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
expect "false disabled" "a mirrored output"
cat "$ANDROMEDA_RUNTIME_DIR/alone.toml" > "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
expect "true null" "after the mirror"
