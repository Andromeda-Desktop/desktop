#!/usr/bin/env bash
# harness: xwayland=true
# The same as agent_live_wayland in an X11 window, where the focus and the clipboard are those of the whole X server.
set -euo pipefail

source "$ANDROMEDA_REPO/tests/harness/agent_live.sh"
agent_live x11
