#!/usr/bin/env bash
# Addresses and quicklinks end to end, with a stand-in browser that writes down what it is asked to open: a typed
# address, "gh " and its value, an address saved under a short name from Ctrl+K, and the web row with the search engine
# of a Firefox profile. Shots (address, token, named) and noctalia.log go to $OUT (default ./artifacts/launcher-quicklinks).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-quicklinks}
source "$(dirname "$0")/lib.sh"
boot_headless 1

HOME_DIR=$RUNTIME/home
# Without an answer, search also has a row that asks about Flathub.
printf '\n[shell.launcher.providers.store]\nglobal = false\n' >> "$HOME_DIR/.config/andromeda/shell/config.toml"
mkdir -p "$RUNTIME/bin" "$HOME_DIR/.local/share/applications" "$HOME_DIR/.config" "$HOME_DIR/.mozilla/firefox/abc.default"
cat > "$RUNTIME/bin/e2e-browser" << BROWSER
#!/bin/sh
printf '%s\n' "\$1" >> "$OUT/opened.txt"
BROWSER
chmod +x "$RUNTIME/bin/e2e-browser"
: > "$OUT/opened.txt"
cat > "$HOME_DIR/.local/share/applications/firefox-e2e.desktop" << DESKTOP
[Desktop Entry]
Type=Application
Name=Test Browser
Exec=$RUNTIME/bin/e2e-browser %u
MimeType=x-scheme-handler/http;x-scheme-handler/https;
DESKTOP
printf '[Default Applications]\nx-scheme-handler/http=firefox-e2e.desktop\nx-scheme-handler/https=firefox-e2e.desktop\n' \
  > "$HOME_DIR/.config/mimeapps.list"
printf '[Profile0]\nPath=abc.default\nDefault=1\n' > "$HOME_DIR/.mozilla/firefox/profiles.ini"
# One LZ4 block of literals is a whole file.
python3 - "$HOME_DIR/.mozilla/firefox/abc.default/search.json.mozlz4" << 'PY'
import json, struct, sys
text = json.dumps({"metaData": {"defaultEngineId": "ecosia"}, "engines": []}).encode()
rest = len(text) - 15
length = b"\xff" * (rest // 255) + bytes([rest % 255])
open(sys.argv[1], "wb").write(b"mozLz40\0" + struct.pack("<I", len(text)) + b"\xf0" + length + text)
PY

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  WAIT_S=5
  conf=$HOME/.local/state/andromeda/shell/overrides.toml
  wtype -s 3600000 &
  opened() { [[ $(tail -1 "$OUT/opened.txt") == "$1" ]]; }

  open_launcher "example.com/a?b=c"
  grim "$OUT/address.png"
  wtype -k Return
  wait_for "the address did not open: $(tail -1 "$OUT/opened.txt")" opened "https://example.com/a?b=c"

  # The name turns into a token; Backspace on the empty value gives the letters back.
  open_launcher ""
  wtype "gh "; settle_shell
  wtype -k BackSpace; settle_shell
  wtype " andromeda dock"; settle_shell
  grim "$OUT/token.png"
  wtype -k Return
  wait_for "gh did not search GitHub: $(tail -1 "$OUT/opened.txt")" opened "https://github.com/search?q=andromeda%20dock"

  open_launcher "https://example.com/find?q={query}"
  wtype -M ctrl -k k -m ctrl; settle_shell
  wtype "save as"; settle_shell; wtype -k Return; settle_shell
  wtype "ex"; settle_shell; grim "$OUT/named.png"
  wtype -k Return
  wait_for "the quicklink was not saved" grep -q "^ex = .*example.com/find" "$conf"
  "$NOCTALIA" msg panel-close > /dev/null; settle_shell
  open_launcher "ex a&b"
  wtype -k Return
  wait_for "the saved quicklink did not open: $(tail -1 "$OUT/opened.txt")" opened "https://example.com/find?q=a%26b"

  # The web row is the last one; this text finds nothing else.
  open_launcher "zqxj vwk"
  wtype -k Return
  wait_for "the web row did not use the engine of the browser: $(tail -1 "$OUT/opened.txt")" \
    opened "https://www.ecosia.org/search?q=zqxj%20vwk"
'
echo "PASS; artifacts: $OUT"
