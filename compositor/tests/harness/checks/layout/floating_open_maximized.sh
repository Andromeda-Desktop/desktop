#!/usr/bin/env bash
# harness: outputs=1
# A float that opens maximized (an honored restored maximize) is configured with the maximized box, gaps included, from
# its first configure on. A first configure at the gapless usable area left a pending floating size that kept the
# window's blur and corners presented at that size, 8 px past its right and bottom edges, until it was unmaximized.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/floating-open-maximized.log"

"$ANDROMEDA" config set general.honor_restored_maximize true > /dev/null
"$ANDROMEDA" config set layout.mode '"floating"' > /dev/null
"$ANDROMEDA" config set animation.enabled false > /dev/null

# RESIZE_FILL_COLOR makes the client draw every configured size.
env LOG_CONFIGURES=1 REQUEST_MAXIMIZED=1 RESIZE_FILL_COLOR=0xFF5577AA \
  "$CLIENT" floating-open-maximized > "$LOG" 2>&1 &
CLIENT_PID=$!
trap 'kill -KILL "$CLIENT_PID" 2> /dev/null || true' EXIT
await_log_count "$LOG" '^mapped$' || exit 1
await_field floating-open-maximized maximized true || exit 1
await_field floating-open-maximized floating true || exit 1
"$ANDROMEDA" settle > /dev/null

box=$(window_by_title floating-open-maximized | jq -r '"\(.w)x\(.h)"')
sizes=$(sed -n 's/^configured-size=//p' "$LOG" | grep -v '^0x0$' | sort -u | tr '\n' ' ')
if [[ $sizes != "$box " ]]; then
  echo "expected every configure at the maximized box $box, got: $sizes"
  exit 1
fi

echo "a float that opens maximized is configured only at the maximized box"
