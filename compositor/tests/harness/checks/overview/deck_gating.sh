#!/usr/bin/env bash
# The Deck draws the windows of the desktops it shows, not of the ones far outside the row's band: a client behind a
# card more than 2.5 cards from the centre stays suspended while the overview is up, resumes when the row glides it
# into the band, and is suspended again once it leaves.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 12

[overview]
style = "deck"
background_blur = false

[animation]
enabled = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly NEAR_LOG="$ANDROMEDA_RUNTIME_DIR/near.log"
readonly FAR_LOG="$ANDROMEDA_RUNTIME_DIR/far.log"
last_state() {
  local state
  state=$(grep -E '^(suspended|resumed)$' "$1" | tail -n 1) || true
  echo "${state:-resumed}"
}
state_is() { [[ $(last_state "$1") == "$2" ]]; }
await_state() {
  await_until 200 0.025 state_is "$1" "$2" || { echo "$3: the client is $(last_state "$1"), expected $2"; exit 1; }
}

"$ANDROMEDA" msg workspace-switch:3 > /dev/null
LOG_SUSPENDED=1 "$ANDROMEDA_UNMAP_CLIENT" gate-near 400 300 > "$NEAR_LOG" 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:9 > /dev/null
mkfifo "$ANDROMEDA_RUNTIME_DIR/far.fifo"
exec {far_fd}<> "$ANDROMEDA_RUNTIME_DIR/far.fifo"
LOG_SUSPENDED=1 REPAINT_ON_STDIN=1 REPAINT_WITHOUT_FRAME=1 "$ANDROMEDA_UNMAP_CLIENT" gate-far 400 300 \
  < "$ANDROMEDA_RUNTIME_DIR/far.fifo" > "$FAR_LOG" 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle > /dev/null
await_state "$NEAR_LOG" suspended "off its desktop"
await_state "$FAR_LOG" suspended "off its desktop"

"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null
await_state "$NEAR_LOG" resumed "on a card two places from the centre"
state_is "$FAR_LOG" suspended || { echo "the client behind a card 8 places from the centre was resumed"; exit 1; }

# A client that commits while suspended (a video player ignores the missing frame callbacks) draws nothing in the Deck.
commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
"$ANDROMEDA" settle > /dev/null
before=$(commits)
for i in 1 2 3 4 5 6; do
  echo B >&"$far_fd"
  await_lines "$FAR_LOG" repainted "$i"
  sleep 0.1 # real time: a frame the commit asks for lands within a few refreshes; `settle` would ask for one itself
done
drawn=$(($(commits) - before))
((drawn == 0)) || { echo "6 commits from a gated desktop's client drew $drawn frames"; exit 1; }

"$ANDROMEDA" msg workspace-switch:8 > /dev/null
"$ANDROMEDA" settle > /dev/null
await_state "$FAR_LOG" resumed "after the row glided it into the band"
await_state "$NEAR_LOG" suspended "after the row glided it out of the band"
echo "clients far outside the Deck's band stay suspended and resume when the row brings them in"
