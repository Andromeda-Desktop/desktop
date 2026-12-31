#!/usr/bin/env bash
# A log-out whose systemctl request never answers stops the compositor after the request deadline (R8B-1).
set -euo pipefail
if [[ ! -S /run/user/$(id -u)/bus ]]; then
  echo "SKIP: needs the systemd user manager"
  exit 0
fi
python3 "$ANDROMEDA_REPO/tests/session_logout.py" "$ANDROMEDA" hang
