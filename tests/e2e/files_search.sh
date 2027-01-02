#!/usr/bin/env bash
# Files v2 FB3 search (FILES-UI-SPEC §15): Ctrl+F and typing search the folder and those inside it; the Home
# segment asks andromeda-index for the whole home; both list hits with a Where column; kind chips narrow both scopes. This
# Level only filters the rows shown, in the view they have.
# Fails when:
#   - typing in the search field does not find the match in the folder and the one in a folder inside it,
#   - This Folder lists a hit from outside the folder, or a file removed from it stays in the results,
#   - a search in a hidden folder, which the index does not hold, finds nothing,
#   - the chips row does not show while searching, or Home is missing with the index running,
#   - a word in the text of a file does not find it, or the row does not say that the text matched,
#   - This Level asks the index, or leaves the icons view,
#   - Home does not list the hits outside the folder, or the PDFs chip keeps non-PDF hits,
#   - results do not show as a list, or leaving the search does not bring the icons view back,
#   - a query with no hits does not show the no-results state,
#   - Recents does not add the files the index saw change in the last 30 days,
#   - a search on the This PC page does not show its hits, or a path typed into search does not go there,
#   - a hit found from This PC or from the Trash does not open on Enter or a double click, be it a file or a folder.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-search}
source "$(dirname "$0")/lib.sh"
INDEX=${INDEX:-$ROOT/indexer/build/andromeda-index}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Work
boot_headless 1
mkdir -p "$OUT"

fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$SRC/clients/acme" "$HOME_DIR/.drafts/old" "$HOME_DIR/Documents" "$HOME_DIR/Pictures" "$HOME_DIR/.local/state"
echo draft > "$SRC/invoice-draft.txt"
echo other > "$SRC/notes.txt"
echo gone > "$SRC/invoice-gone.txt"
echo deep > "$SRC/clients/acme/invoice-acme.txt"
echo hidden > "$HOME_DIR/.drafts/old/invoice-hidden.txt"
printf '%%PDF-1.4\n%%%%EOF\n' > "$HOME_DIR/Documents/invoice-march.pdf"
echo text > "$HOME_DIR/Documents/invoice-notes.txt"
# What opens a text file writes its path down.
OPENED=$RUNTIME/opened
mkdir -p "$HOME_DIR/.config" "$HOME_DIR/.local/share/applications"
printf '#!/bin/sh\necho "$1" >> "%s"\n' "$OPENED" > "$RUNTIME/opener"
chmod +x "$RUNTIME/opener"
printf '[Desktop Entry]\nType=Application\nName=Opener\nExec=%s %%f\nMimeType=text/plain;\n' "$RUNTIME/opener" \
  > "$HOME_DIR/.local/share/applications/org.test.Opener.desktop"
printf '[Default Applications]\ntext/plain=org.test.Opener.desktop\n' > "$HOME_DIR/.config/mimeapps.list"
printf '\x89PNG\r\n\x1a\n' > "$HOME_DIR/Pictures/invoice-scan.png"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
# The newest file: the index reads texts from the newest on, and stops at a PDF where its PDF helper is not built.
echo "quarterly numbers" > "$SRC/clients/agenda.txt"
env XDG_RUNTIME_DIR="$RUNTIME" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" "$INDEX" serve "$HOME_DIR" \
  > "$OUT/index.log" 2>&1 &
# Not its log: it names the watched folders only after a sweep of 100 ms or more.
wait_for "the index daemon did not start" test -S "$RUNTIME/andromeda-index.sock"

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
  XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_DATA_HOME="$HOME_DIR/.local/share" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug DESK_MOTION_TRACE=1 DESK_FILES_GEOMETRY=1 \
  "$FILES" "$SRC" > "$OUT/files.log" 2>&1 &

win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
win_mapped() { w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
WAIT_S=5 wait_for "the Files window did not map" win_mapped
WX=$(jq .x <<< "$w")
WY=$(jq .y <<< "$w")
run "$ANDROMEDA" settle > /dev/null

LOG=$OUT/files.log
mark() { wc -l < "$OUT/files.log"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
ptr() { run "$POINTER" 1280 720 "$@" > /dev/null; }
at() {
  local line
  line=$(grep -E "geometry $1 -?[0-9]+ -?[0-9]+$" "$OUT/files.log" | tail -n 1)
  [[ -n $line ]] || fail "no geometry for $1"
  read -r x y <<< "$(awk '{print $(NF-1), $NF}' <<< "$line")"
  echo "$((WX + x)) $((WY + y))"
}
# invoice = i n v o i c e
INVOICE=(tap 23 tap 49 tap 47 tap 24 tap 23 tap 46 tap 18)

wait_log 0 "location $SRC" || fail "the window did not list $SRC"
m=$(mark); keys mod control tap 33 mod none "${INVOICE[@]}"     # Ctrl+F, "invoice"
wait_log "$m" 'filter "invoice" shows 2' || fail "the folder's own matches did not show at once"
wait_log "$m" "geometry chip Home" || fail "the chips row or its Home segment did not show"
wait_log "$m" 'filter "invoice" shows 3$' || fail "This Folder did not add the hit from the folder inside it, or added others"
wait_log "$m" "view list" || fail "the results did not switch to the list with the Where column"
wait_log "$m" "geometry item invoice-acme.txt" || fail "This Folder did not list clients/acme/invoice-acme.txt"
m=$(mark); rm "$SRC/invoice-gone.txt"
wait_log "$m" 'filter "invoice" shows 2$' || fail "a file that was removed stayed in the results"
shot 1-folder

m=$(mark); ptr move $(at "chip Home") click 272
wait_log "$m" "search scope pc" || fail "the Home segment did not switch the scope"
wait_log "$m" "search results [4-9]" || fail "the index did not answer with the home hits"
run "$ANDROMEDA" settle > /dev/null # the view switch is instant (no files.view spring)
wait_log "$m" "geometry item invoice-march.pdf" || fail "Home did not list invoice-march.pdf"
shot 2-home

m=$(mark); ptr move $(at "chip PDFs") click 272
wait_log "$m" "search kind pdf" || fail "the PDFs chip did not set the kind"
wait_log "$m" "search results 1$" || fail "PDFs kept other kinds"
shot 3-pdfs

m=$(mark); ptr move $(at "chip All") click 272
keys mod control tap 33 mod none tap 44 tap 44 tap 44              # Ctrl+F, "zzz" (or "invoicezzz"): no hits
wait_log "$m" 'search results 0$' || fail "a query with no hits did not answer empty"
shot 4-no-results
m=$(mark); ptr move $(at "chip This Folder") click 272
wait_log "$m" "search scope folder" || fail "the This Folder chip did not switch the scope back"
# Words in a file's text: the row says so, as its name does not. The index reads texts after its first pass.
QUARTERLY=(tap 16 tap 22 tap 30 tap 19 tap 20 tap 18 tap 19 tap 38 tap 21)
found_text() { m=$(mark); keys mod control tap 33 mod none tap 14 "${QUARTERLY[@]}"; wait_log "$m" "search text matches 1$" 2; }
WAIT_S=8 wait_for "This Folder did not find the word inside agenda.txt" found_text
shot 5-text-match

m=$(mark); ptr move $(at "chip This Level") click 272
wait_log "$m" "search scope level" || fail "the This Level segment did not switch the scope"
m=$(mark); keys mod control tap 33 mod none "${INVOICE[@]}"
wait_log "$m" 'filter "invoice" shows 1$' || fail "This Level did not show the folder's one match"
wait_log "$m" "view icons|geometry item invoice-draft.txt" || fail "This Level lists no match"
shot 6-this-level
if tail -n +"$((m + 1))" "$LOG" | grep -q 'search results'; then fail "This Level asked the index"; fi
m=$(mark); ptr move $(at "chip This Folder") click 272
wait_log "$m" "search scope folder" || fail "This Folder did not come back after This Level"
m=$(mark); keys tap 1 tap 1                                        # Escape clears the text, then leaves the search
wait_log "$m" "view icons" || fail "leaving the search did not bring the folder's icons view back"
# Recents: no app reported these files (no recently-used.xbel); the index adds the ones changed in the last 30 days.
m=$(mark); ptr move $(at "place Recents") click 272
wait_log "$m" "recents [3-9] rows" || fail "Recents did not add the index's recent files"
wait_log "$m" "geometry item invoice-march.pdf" || fail "Recents did not list invoice-march.pdf"
shot 7-recents

# This PC is a page, not a folder: a query shows its hits in place of the page.
m=$(mark); ptr move $(at "place This PC") click 272
wait_log "$m" "page this-pc shown" || fail "This PC did not show its page"
m=$(mark); keys mod control tap 33 mod none "${INVOICE[@]}"       # Ctrl+F, "invoice"
wait_log "$m" "page this-pc hidden" || fail "a search on the This PC page kept the page over its hits"
wait_log "$m" "geometry item invoice-march.pdf" || fail "a search on the This PC page did not list its hits"
shot 8-this-pc-page-search
# A hit opens from here as from a folder: This PC itself has no rows to open.
opens() { # how: the file reached its app
  wait_for "$1 did not open Documents/invoice-notes.txt" grep -qsx "$HOME_DIR/Documents/invoice-notes.txt" "$OPENED"
  rm "$OPENED"
}
wait_log "$m" "geometry item invoice-notes.txt" || fail "a search on the This PC page did not list invoice-notes.txt"
run "$ANDROMEDA" settle > /dev/null
ptr move $(at "item invoice-notes.txt") click 272 pause 80 click 272
opens "a double click on a hit found from This PC"
keys tap 28                                                         # Enter: the double click left it selected
opens "Enter on a hit found from This PC"
m=$(mark); keys mod control tap 33 mod none tap 46 tap 38 tap 23 tap 18 tap 49 tap 20 tap 31 # Ctrl+F, "clients"
wait_log "$m" "geometry item clients" || fail "a search on the This PC page did not list the folder clients"
run "$ANDROMEDA" settle > /dev/null
m=$(mark); ptr move $(at "item clients") click 272 pause 80 click 272
wait_log "$m" "location $SRC/clients$" || fail "a double click on a folder found from This PC did not open it"
# The Trash opens none of its own rows, but it opens what a search of Home finds.
m=$(mark); ptr move $(at "place Trash") click 272
wait_log "$m" "location trash$" || fail "the Trash did not show"
m=$(mark); keys mod control tap 33 mod none "${INVOICE[@]}"
wait_log "$m" "geometry chip Home" || fail "a search in the Trash does not offer Home"
m=$(mark); ptr move $(at "chip Home") click 272
wait_log "$m" "geometry item invoice-notes.txt" || fail "a search of Home from the Trash did not list invoice-notes.txt"
run "$ANDROMEDA" settle > /dev/null
ptr move $(at "item invoice-notes.txt") click 272
keys tap 28
opens "Enter on a hit found from the Trash"

# A path typed into the search field opens Go to Folder with it; Enter goes there.
m=$(mark); keys mod control tap 33 mod none tap 14 tap 53 pause 300 tap 28  # Ctrl+F, Backspace, "/", Enter
wait_log "$m" "location /$" || fail "a path typed into search did not go to that folder"
shot 9-path-from-search

# A hidden folder is not in the index: the app walks it.
env XDG_RUNTIME_DIR="$RUNTIME" DBUS_SESSION_BUS_ADDRESS="$BUS" gdbus call --session --dest "$APP" \
  --object-path /dev/andromeda/Files --method org.freedesktop.Application.Open \
  "['file://$HOME_DIR/.drafts']" '{}' > /dev/null
second_window() { [[ $(run "$ANDROMEDA" windows --json | jq "[.. | objects | select(.app_id? == \"$APP\" and .w? > 0)] | length") -ge 2 ]]; }
WAIT_S=5 wait_for "Files did not open the hidden folder in a window" second_window
run "$ANDROMEDA" settle > /dev/null
m=$(mark); keys mod control tap 33 mod none "${INVOICE[@]}"
wait_log "$m" "search walks $HOME_DIR/.drafts" || fail "the search did not walk the hidden folder"
wait_log "$m" "search results 1$" || fail "the walk did not find old/invoice-hidden.txt"
shot 10-hidden-folder
echo "pass files_search"
