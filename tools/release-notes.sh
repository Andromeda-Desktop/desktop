#!/usr/bin/env bash
# Prints the install notes at the top of an app release; GitHub appends the generated change list below them.
# Usage: tools/release-notes.sh APP VERSION     (APP: files, player, viewer, calculator, editor, time, store, notes, wallpaper, terminal)
set -euo pipefail
app=$1 version=$2 package=${1/#libdesk/kit}
releases=https://github.com/${GITHUB_REPOSITORY:-Andromeda-Desktop/desktop}/releases
cat <<EOF
## Install

**Linux.** Add the Andromeda repository once with the installer in the [README](https://github.com/${GITHUB_REPOSITORY:-Andromeda-Desktop/desktop}#install), then install or update the app:

- Arch: \`sudo pacman -Syu andromeda-$package-git\`
- Ubuntu, Debian, Kali: \`sudo apt update && sudo apt install andromeda-$package\`
EOF
if [[ $app == terminal || $app == player ]]; then
  name=${app^}
  cat <<EOF

**macOS** (Apple silicon, macOS 26 or later). Install or update from the Terminal app:

\`\`\`
curl -fsSL https://raw.githubusercontent.com/${GITHUB_REPOSITORY:-Andromeda-Desktop/desktop}/main/tools/macos/install.sh | sh -s $app
\`\`\`

Or download [Andromeda-$name-$version-macos-arm64.zip]($releases/download/$app-v$version/Andromeda-$name-$version-macos-arm64.zip) and drag **Andromeda $name** to Applications.
The app is not notarized, so macOS blocks a downloaded copy on first launch: open **System Settings > Privacy & Security** and click **Open Anyway**.
EOF
  if [[ $app == player ]]; then
    echo "It ships FFmpeg and mpv under the LGPL; their sources and notices are listed in the app's Contents/Resources/licenses."
  fi
fi
