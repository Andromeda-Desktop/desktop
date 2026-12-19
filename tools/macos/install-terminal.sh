#!/bin/sh
# Installs the newest Andromeda Terminal for macOS through install.sh, which installs every Andromeda Mac app:
#   curl -fsSL https://raw.githubusercontent.com/Andromeda-Desktop/desktop/main/tools/macos/install-terminal.sh | sh
# Pass a version (2026.11.8) to pin one.
set -eu
spec=terminal${1:+=$1}
curl -fsSL https://raw.githubusercontent.com/Andromeda-Desktop/desktop/main/tools/macos/install.sh | sh -s "$spec"
