#!/usr/bin/env bash
# A sleep that comes in the restart lock: a lock client that shows during the hold ends it, and with none the session
# still ends after the sleep instead of staying behind the blank.
set -euo pipefail
python3 "$ANDROMEDA_REPO/tests/session_restart.py" "$ANDROMEDA" lock-sleep
