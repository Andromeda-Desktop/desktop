#!/usr/bin/env bash
# A window shared with an agent has the agent's mark on the screen, strong with a pointer while it works there and gone
# while it is paused; no screenshot and no picture for the agent shows it.
set -euo pipefail

source "$ANDROMEDA_REPO/tests/harness/agent_live.sh"
printf '\n[appearance]\naccent = "#ff00ff"\n' >> "$ANDROMEDA_CONFIG"
agent_live mark
