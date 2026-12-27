#!/usr/bin/env bash
# Clients receive usable keymaps with no keyboard connected, and across virtual keyboard initialization, updates,
# removal, and reconnection.
# It asserts how the first virtual keyboard reaches clients, so the harness keyboard stays out.
# harness: keyboard=none
set -euo pipefail

readonly CLIENT="${ANDROMEDA_KEYBOARD_KEYMAP_CLIENT:-./build-debug/tests/keyboard-keymap-client}"

"$CLIENT"
echo "clients have a usable keymap with no keyboard and across the virtual keyboard lifecycle"
