#!/usr/bin/env bash
# A log-out stops the apps before the compositor; session.json keeps the window list from before the log-out (R6).
set -euo pipefail
if [[ ! -S /run/user/$(id -u)/bus ]]; then
  echo "SKIP: needs the systemd user manager"
  exit 0
fi
python3 "$ANDROMEDA_REPO/tests/session_logout.py" "$ANDROMEDA"
