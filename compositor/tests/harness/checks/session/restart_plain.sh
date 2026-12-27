#!/usr/bin/env bash
# The compositor's third start within a minute is plain (src/config/plain_start.h); config-reload brings the rest back.
set -euo pipefail
python3 "$ANDROMEDA_REPO/tests/session_restart.py" "$ANDROMEDA" plain
