#!/usr/bin/env bash
# An agent clicks, types, drags, scrolls, copies and pastes in a window the user shares, and answers its dialog. The
# user types in another window all the while, and keeps the focus and the clipboard.
set -euo pipefail

source "$ANDROMEDA_REPO/tests/harness/agent_live.sh"
agent_live wayland
