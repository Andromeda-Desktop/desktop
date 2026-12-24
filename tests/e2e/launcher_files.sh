#!/usr/bin/env bash
# Launcher Files section end to end: andromeda-index serves a private home; a file written after the daemon started
# is found from the launcher by a word inside within 5 s and by name within 1 s of the write, and Enter opens it with
# its default app. The preview gets the line that matched, a typed path lists its folder, and Right goes into a folder. A Git checkout is found by name as a repo row, and Enter opens a terminal there. Artifacts in $OUT
# (default ./artifacts/launcher-files).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-files}
source "$(dirname "$0")/lib.sh"
INDEX=${INDEX:-$ROOT/indexer/build/andromeda-index}
boot_headless 1

# A test default app for text/plain records the file it was asked to open.
home=$RUNTIME/home
mkdir -p "$home/Documents" "$home/.local/share/applications"
printf '#!/bin/sh\nprintf "%%s\\n" "$1" > "%s/opened"\n' "$RUNTIME" > "$RUNTIME/open-file"
chmod +x "$RUNTIME/open-file"
printf '[Desktop Entry]\nType=Application\nName=E2E Open\nExec=%s %%f\nMimeType=text/plain;\n' "$RUNTIME/open-file" \
  > "$home/.local/share/applications/e2e-open.desktop"
printf '[Default Applications]\ntext/plain=e2e-open.desktop\n' > "$home/.config/mimeapps.list"
# A test andromeda-terminal records the folder it was opened in.
mkdir -p "$RUNTIME/bin"
printf '#!/bin/sh\nprintf "%%s\\n" "$1" > "%s/terminal-dir"\n' "$RUNTIME" > "$RUNTIME/bin/andromeda-terminal"
chmod +x "$RUNTIME/bin/andromeda-terminal"

export ANDROMEDA_LOG_LEVEL=debug INDEX
BEFORE_NOCTALIA='export PATH="$RUNTIME/bin:$PATH"' with_noctalia '
  WAIT_S=5
  "$INDEX" serve "$HOME" > "$OUT/index.log" 2>&1 &
  wait_for "the index daemon did not start" eval "grep -q watching \"$OUT/index.log\""
  wtype -s 3600000 &
  : > "$OUT/result.txt"

  file=$HOME/Documents/zebra-ledger-2026.txt
  # find_file QUERY WITHIN_NS: open the launcher on QUERY until the index answers with one file. The daemon indexes a write
  # 200 ms after its last event (text later, on its idle worker); a launcher opened sooner sees nothing and opens again.
  find_file() {
    answers() { grep -c "files for \"$1\"" "$OUT/noctalia.log" || true; }
    while true; do
      before=$(answers "$1")
      # A fresh one: a launcher caught while it closes keeps its text and its last answer, and asks nothing.
      open_launcher "$1"
      wait_for "the launcher got no answer from the index" eval "(( \$(answers \"$1\") > before ))"
      grep "files for \"$1\"" "$OUT/noctalia.log" | tail -1 | grep -q "\] 1 files" && break
      (( ($(date +%s%N) - written) < $2 )) || { echo "FAIL: \"$1\" was not found in time"; exit 1; }
    done
    echo "\"$1\" found $(( ($(date +%s%N) - written) / 1000000 )) ms after the write" | tee -a "$OUT/result.txt"
  }

  printf "the quokkaberry harvest\n" > "$HOME/Documents/harvest-notes.txt"
  written=$(date +%s%N)
  find_file quokkaberry 5000000000
  # "the quokkaberry harvest" is 23 bytes.
  wait_for "the preview did not get the line that matched" eval \
    "grep -q \"the line of harvest-notes.txt: 23 bytes\" \"$OUT/noctalia.log\""
  "$ANDROMEDA" settle > /dev/null
  grim "$OUT/matched-line.png"
  "$NOCTALIA" msg panel-close > /dev/null

  printf "totals\n" > "$file"
  written=$(date +%s%N)
  find_file zebra-ledger 1000000000

  wtype -k Return
  wait_for "Enter did not open the file" eval "[[ -s \"$RUNTIME/opened\" ]]"
  [[ $(cat "$RUNTIME/opened") == "$file" ]] || { echo "FAIL: opened $(cat "$RUNTIME/opened")"; exit 1; }
  "$NOCTALIA" msg panel-close > /dev/null

  # A typed path lists its folder: the folder, then the two files. Right goes into the folder typed so far.
  rows_for() { grep -q "$1 rows for the path \"$2\"" "$OUT/noctalia.log"; }
  "$NOCTALIA" msg panel-open launcher "~/Docum" > /dev/null
  wait_for "the typed path did not list ~/Documents" rows_for 1 "~/Docum"
  "$ANDROMEDA" settle > /dev/null
  wtype -k Right
  wait_for "Right did not go into the folder" rows_for 3 "~/Documents/"
  wtype zebra
  wait_for "typing on did not narrow the folder" rows_for 1 "~/Documents/zebra"
  "$ANDROMEDA" settle > /dev/null
  grim "$OUT/typed-path.png"
  : > "$RUNTIME/opened"
  wtype -k Return
  wait_for "Enter did not open the file of a typed path" eval "[[ -s \"$RUNTIME/opened\" ]]"
  [[ $(cat "$RUNTIME/opened") == "$file" ]] || { echo "FAIL: opened $(cat "$RUNTIME/opened")"; exit 1; }
  "$NOCTALIA" msg panel-close > /dev/null

  # The checkout moves in whole, so the index never sees it as a plain folder first.
  repo=$HOME/Documents/wombat-repo
  mkdir -p "$RUNTIME/stage/wombat-repo/.git"
  : > "$RUNTIME/stage/wombat-repo/.git/HEAD"
  mv "$RUNTIME/stage/wombat-repo" "$repo"
  written=$(date +%s%N)
  find_file wombat-repo 5000000000
  wtype -k Return
  wait_for "Enter did not open a terminal in the repo" eval "[[ -s \"$RUNTIME/terminal-dir\" ]]"
  [[ $(cat "$RUNTIME/terminal-dir") == "$repo" ]] || { echo "FAIL: terminal in $(cat "$RUNTIME/terminal-dir")"; exit 1; }
'
echo "PASS; artifacts: $OUT"
