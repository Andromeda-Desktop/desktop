#!/usr/bin/env bash
# A popup whose parent was never placed, or is gone, is dismissed, and the session goes on.
set -euo pipefail

readonly CLIENT="${ANDROMEDA_POPUP_PARENT_CLIENT:-./build-debug/tests/popup-parent-client}"

if [[ ! -x $CLIENT ]]; then
  echo "popup parent client not built at $CLIENT"
  exit 1
fi

for step in unplaced-parent gone-parent gone-window; do
  output=$("$CLIENT" "$step" 2>&1) || true
  if ! "$ANDROMEDA" msg version > /dev/null 2>&1 && ! "$ANDROMEDA" windows --json > /dev/null 2>&1; then
    echo "$step: the compositor is gone: $output"
    exit 1
  fi
  # A client may be told off for the last one, whose popup outlives its window.
  if [[ $step != gone-window && $output != *popup-done*done ]]; then
    echo "$step: the popup was not dismissed: $output"
    exit 1
  fi
done

echo "a popup whose parent has no place is dismissed"
