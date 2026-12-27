#!/usr/bin/env bash
# The actions of a result in the Start menu, from the keyboard: Ctrl+K opens them with the first one selected, so Enter
# runs it, and Ctrl+Enter runs the second, as each row says. Shots and the log go to $OUT (default
# ./artifacts/start-menu-keys).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/start-menu-keys}
source "$(dirname "$0")/lib.sh"
boot_headless 1
printf '[shell.launcher]\nlayout = "start"\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
APPS=$RUNTIME/home/.local/share/applications
mkdir -p "$APPS"
export DID=$RUNTIME/did
cat > "$APPS/quokka.desktop" <<APP
[Desktop Entry]
Type=Application
Name=Quokka
Exec=touch $DID-open
Icon=foot
Actions=second;

[Desktop Action second]
Name=Second thing
Exec=touch $DID-second
APP

with_noctalia '
  WAIT_S=5
  open_launcher quokka
  settle_shell; grim "$OUT/found.png"
  wtype -M ctrl -k k -m ctrl; sleep 0.5; settle_shell; grim "$OUT/actions.png"
  wtype -k Return
  wait_for "Enter did not run the first action" test -e "$DID-open"

  open_launcher quokka
  wtype -M ctrl -k k -m ctrl; sleep 0.5; settle_shell
  wtype -M ctrl -k Return -m ctrl
  wait_for "Ctrl+Enter did not run the second action" test -e "$DID-second"
'
echo "PASS; artifacts: $OUT"
