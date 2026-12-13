#!/usr/bin/env bash
# harness: outputs=1
# A float that opens maximized (an honored restored maximize) is configured with the maximized box, gaps included, from
# its first configure on. A first configure at the gapless usable area left a pending floating size that kept the
# window's blur and corners presented at that size, 8 px past its right and bottom edges, until it was unmaximized.
# Having no box from before, it returns from maximize, or from a snap, to the size its client picks (0x0) or its rule
# gives, placed as a new float; it used to keep the maximized size.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/floating-open-maximized.log"
readonly SIZED_LOG="$ANDROMEDA_RUNTIME_DIR/floating-open-maximized-sized.log"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^open-maximized-sized$"
default_floating_size_px = { width = 400, height = 300 }
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" config set general.honor_restored_maximize true > /dev/null
"$ANDROMEDA" config set layout.mode '"floating"' > /dev/null
"$ANDROMEDA" config set animation.enabled false > /dev/null

CLIENT_PIDS=()
close_clients() {
  kill -KILL "${CLIENT_PIDS[@]}"
  CLIENT_PIDS=()
}
trap 'kill -KILL "${CLIENT_PIDS[@]}" 2> /dev/null || true' EXIT
# RESIZE_FILL_COLOR makes the client draw every configured size.
open_maximized() { # TITLE LOG
  env LOG_CONFIGURES=1 REQUEST_MAXIMIZED=1 RESIZE_FILL_COLOR=0xFF5577AA "$CLIENT" "$1" > "$2" 2>&1 &
  CLIENT_PIDS+=($!)
  await_log_count "$2" '^mapped$' || exit 1
  await_field "$1" maximized true || exit 1
  await_field "$1" floating true || exit 1
  "$ANDROMEDA" settle > /dev/null
}
last_size() { sed -n 's/^configured-size=//p' "$1" | tail -1; }

open_maximized floating-open-maximized "$LOG"
maximized=$(window_by_title floating-open-maximized)
box=$(jq -r '"\(.w)x\(.h)"' <<< "$maximized")
sizes=$(sed -n 's/^configured-size=//p' "$LOG" | grep -v '^0x0$' | sort -u | tr '\n' ' ')
if [[ $sizes != "$box " ]]; then
  echo "expected every configure at the maximized box $box, got: $sizes"
  exit 1
fi
# The gap is on every side of the maximized box, so the title bar is the top inset less the left one.
bar=$(jq '.y - .x' <<< "$maximized")

"$ANDROMEDA" msg window-toggle-maximize > /dev/null
await_field floating-open-maximized maximized false || exit 1
"$ANDROMEDA" settle > /dev/null
if [[ $(last_size "$LOG") != 0x0 ]]; then
  echo "expected unmaximize to leave the size to the client (0x0), last configure: $(last_size "$LOG")"
  exit 1
fi
close_clients
await_window_closed floating-open-maximized || exit 1

expect_centered() { # STEP
  local window x y
  window=$(window_by_title open-maximized-sized)
  read -r x y < <(jq -r '"\(.x) \(.y)"' <<< "$window")
  if [[ $(last_size "$SIZED_LOG") != 400x300 || $(jq -r '"\(.w)x\(.h)"' <<< "$window") != 400x300 ]]; then
    echo "$1: expected the rule size 400x300, last configure $(last_size "$SIZED_LOG"): $window"
    exit 1
  fi
  if ((x != (1280 - 400) / 2 || y != (720 - 300 - bar) / 2 + bar)); then
    echo "$1: expected the float centered like a new one, got $window"
    exit 1
  fi
}

open_maximized open-maximized-sized "$SIZED_LOG"
"$ANDROMEDA" msg window-toggle-maximize > /dev/null
await_field open-maximized-sized maximized false || exit 1
await_field open-maximized-sized w 400 || exit 1
"$ANDROMEDA" settle > /dev/null
expect_centered unmaximize

"$ANDROMEDA" msg window-toggle-maximize > /dev/null
await_field open-maximized-sized maximized true || exit 1
"$ANDROMEDA" msg window-toggle-maximize > /dev/null
await_field open-maximized-sized w 400 || exit 1
"$ANDROMEDA" settle > /dev/null
expect_centered "maximize again and restore"
close_clients
await_window_closed open-maximized-sized || exit 1

open_maximized open-maximized-sized "$SIZED_LOG"
"$ANDROMEDA" msg window-snap:left > /dev/null
await_field open-maximized-sized snap left || exit 1
"$ANDROMEDA" msg window-unsnap > /dev/null
await_field open-maximized-sized w 400 || exit 1
"$ANDROMEDA" settle > /dev/null
expect_centered unsnap

echo "a float that opens maximized is configured at the maximized box and restores to its client's or rule's size, centered"
