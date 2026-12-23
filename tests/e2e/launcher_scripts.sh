#!/usr/bin/env bash
# The user's own scripts and a plugin's actions, end to end: a script dropped in the folder is a command and gets the
# text typed after its title; a sample plugin's result lists its actions under Ctrl+K and runs one, and shows its
# preview. Shots (script, plugin, plugin-actions) and noctalia.log go to $OUT (default ./artifacts/launcher-scripts).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-scripts}
source "$(dirname "$0")/lib.sh"
boot_headless 1

CONF_DIR=$RUNTIME/home/.config/andromeda/shell
mkdir -p "$CONF_DIR/scripts"
cat > "$CONF_DIR/scripts/note.sh" << SCRIPT
#!/bin/sh
# @title Add Note
# @icon notes
# @value What to note
printf '%s\n' "\$1" >> "$OUT/notes.txt"
SCRIPT
chmod 755 "$CONF_DIR/scripts/note.sh"
: > "$OUT/notes.txt"

# A local plugin with one launcher provider.
PLUGINS=$RUNTIME/home/.local/share/andromeda/shell/plugins
mkdir -p "$PLUGINS/shopping"
cat > "$PLUGINS/shopping/plugin.toml" << 'TOML'
id = "e2e/shopping"
name = "Shopping"
version = "1.0.0"
plugin_api = 44
author = "e2e"
license = "MIT"
description = "A list for the launcher test."
icon = "shopping-cart"

[[launcher_provider]]
id = "list"
entry = "list.luau"
prefix = "shop"
glyph = "shopping-cart"
TOML
cat > "$PLUGINS/shopping/list.luau" << 'LUAU'
function onQuery(text)
  launcher.setResults(text, { { id = "milk", title = "Milk", preview = "Two bottles",
    actions = { { id = "bought", title = "Mark as Bought", glyph = "check" } } } })
end
function onAction(id, action)
  andromeda.copyToClipboard(id .. " " .. action, "text/plain")
end
LUAU
# lib.sh wrote the [plugins] table first.
sed -i '0,/^\[plugins\]$/s//[plugins]\nenabled = ["e2e\/shopping"]/' "$CONF_DIR/config.toml"

with_noctalia '
  WAIT_S=5
  wtype -s 3600000 &
  open_search() { "$NOCTALIA" msg panel-open launcher "$1" > /dev/null; settle_shell; }

  open_search "add note buy milk; echo no"
  grim "$OUT/script.png"
  wtype -k Return
  wait_for "the script did not get its text: $(cat "$OUT/notes.txt")" eval \
    "[[ \$(cat \"$OUT/notes.txt\") == \"buy milk; echo no\" ]]"

  open_search "/shop "
  settle_shell; grim "$OUT/plugin.png"
  wtype -M ctrl -k k -m ctrl; settle_shell; grim "$OUT/plugin-actions.png"
  wtype "bought"; settle_shell
  wtype -k Return
  wait_for "the action of the plugin did not run: $(wl-paste -n 2> /dev/null)" eval "[[ \$(wl-paste -n) == \"milk bought\" ]]"
'
echo "PASS; artifacts: $OUT"
