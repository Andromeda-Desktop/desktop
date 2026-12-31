#!/usr/bin/env bash
# The user comes first in a window shared with an agent: it works while hidden or covered, gives the pointer back after a
# click, and is refused once the user is in the app or pressed the stop key.
set -euo pipefail

source "$ANDROMEDA_REPO/tests/harness/agent_live.sh"
agent_live user
