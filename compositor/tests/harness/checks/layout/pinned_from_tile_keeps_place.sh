#!/usr/bin/env bash
# A tiled window that never took the size its tile gave it is pinned: it stays where pinning put it once it answers. Only
# a window that changes its own size moves, to stay in its corner.
set -euo pipefail

readonly CLIENT="${ANDROMEDA_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly CLIENT_LOG="$ANDROMEDA_RUNTIME_DIR/pinned-from-tile-client.log"

place() {
  "$ANDROMEDA" windows --json | jq -c '.[] | select(.title == "pinned-from-tile") | {x, y, w, h, floating}'
}

"$CLIENT" pinned-from-tile 1200 700 > "$CLIENT_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^mapped$' "$CLIENT_LOG" && break
  sleep 0.1
done
grep -q '^mapped$' "$CLIENT_LOG" || { echo "the client never mapped: $(cat "$CLIENT_LOG")"; exit 1; }

window_id=$("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "pinned-from-tile") | .id')
"$ANDROMEDA" msg "window-focus:$window_id" > /dev/null
"$ANDROMEDA" msg window-toggle-pinned > /dev/null
pinned=$(place)
[[ $(jq -r .floating <<< "$pinned") == true ]] || { echo "the pinned window does not float: $pinned"; exit 1; }
timeout 10 "$ANDROMEDA" settle > /dev/null
settled=$(place)
[[ $settled == "$pinned" ]] || { echo "the window moved after it was pinned: from $pinned to $settled"; exit 1; }
echo "a tiled window that is pinned stays where pinning put it"
