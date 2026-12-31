#!/usr/bin/env bash
# What an agent did in a shared window is kept with a picture before and after, typed text only as a length, until the
# user deletes it; with the user's rule on, the lock screen stops the agent.
set -euo pipefail

source "$ANDROMEDA_REPO/tests/harness/agent_live.sh"
agent_live kept
