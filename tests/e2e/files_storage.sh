#!/usr/bin/env bash
# Files FB-STORAGE: the Storage page scan through andromeda-fileops. Fails when:
#   - the "storage" action does not scan the home folder,
#   - the scan misses a category, the Trash, the caches or the downloads older than 90 days,
#   - a scan of 20 000 files takes longer than its budget (BUDGET_MS, default 3000).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-storage}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}
POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
BUDGET_MS=${BUDGET_MS:-3000}
boot_headless 1
mkdir -p "$OUT"
fail() { echo "FAIL: $*"; exit 1; }

# The scan counts blocks on disk, so the fixture files hold real data.
fill() { mkdir -p "$(dirname "$1")"; head -c "$2" /dev/urandom > "$1"; }
fill "$HOME_DIR/Pictures/a.jpg" 300000
fill "$HOME_DIR/Music/b.flac" 200000
fill "$HOME_DIR/Documents/c.pdf" 100000
fill "$HOME_DIR/custom-cache/app/blob" 400000
if [[ ${STORAGE_UI_TEST:-0} == 1 ]]; then
  command -v tesseract >/dev/null || fail "Storage UI test needs tesseract"
  test -x "$POINTER" || fail "Storage UI test needs the native pointer-client"
  [[ $(id -u) != 0 ]] || fail "Storage UI test must run as an ordinary user"
  fill "$HOME_DIR/custom-cache/protected/keep" 55000
  chmod 000 "$HOME_DIR/custom-cache/protected"
fi
fill "$HOME_DIR/.cache/not-selected" 20000
fill "$RUNTIME/another-volume/.Trash-test/files/keep" 50000
fill "$HOME_DIR/.local/share/Trash/files/old.txt" 50000
mkdir -p "$HOME_DIR/.local/share/Trash/info"
printf '[Trash Info]\nPath=%s/old.txt\nDeletionDate=2026-01-01T00:00:00\n' "$HOME_DIR" \
  > "$HOME_DIR/.local/share/Trash/info/old.txt.trashinfo"
for n in 1 2 3; do
  fill "$HOME_DIR/Downloads/old$n.zip" 60000
  touch -d "120 days ago" "$HOME_DIR/Downloads/old$n.zip"
done
fill "$HOME_DIR/Downloads/new.zip" 60000
# 20 000 small files in 200 folders: the timing part of the scan.
for d in $(seq 200); do
  mkdir -p "$HOME_DIR/Code/p$d"
  (cd "$HOME_DIR/Code/p$d" && touch $(seq -f "f%g.txt" 100))
done

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'chmod u+rwx "$HOME_DIR/custom-cache/protected" 2>/dev/null || true; kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
env_app=(env MESA_SHADER_CACHE_DISABLE=true DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share"
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/custom-cache")
"${env_app[@]}" XDG_RUNTIME_DIR="$RUNTIME" "$FILEOPS" > "$OUT/fileops.log" 2>&1 &
run "${env_app[@]}" ANDROMEDA_LOG_LEVEL=debug "$FILES" "$HOME_DIR" > "$OUT/files.log" 2>&1 &

on_bus() { DBUS_SESSION_BUS_ADDRESS=$BUS gdbus introspect --session -d "$1" -o "$2" > /dev/null 2>&1; }
wait_for "the daemon is not on the bus" on_bus org.andromeda.FileOps1 /org/andromeda/FileOps1
wait_for "Files is not on the bus" on_bus "$APP" /dev/andromeda/Files
mapped() { [[ $(run "$ANDROMEDA" windows --json | jq "[.. | objects | select(.app_id? == \"$APP\")] | length") -gt 0 ]]; }
wait_for "the Files window did not map" mapped

DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Files \
  -m org.freedesktop.Application.ActivateAction storage '[]' '{}' > /dev/null
wait_for "the storage action did not scan" grep -q "storage scan " "$OUT/files.log"
line=$(grep -o "storage scan .*" "$OUT/files.log" | tail -n 1)
echo "$line"
read -r cats trash caches old ms < <(sed -E 's/storage scan ([0-9]+) categories, trash ([0-9]+), caches ([0-9]+), old downloads ([0-9]+) in ([0-9]+) ms/\1 \2 \3 \4 \5/' <<< "$line")
[[ $cats -ge 4 ]] || fail "the scan found $cats categories, expected images, audio, documents and caches at least"
[[ $trash -ge 50000 ]] || fail "the scan counted $trash bytes in the Trash"
[[ $caches -ge 400000 ]] || fail "the scan counted $caches bytes of caches"
[[ $old -eq 3 ]] || fail "the scan found $old old downloads, expected 3"
[[ $ms -le $BUDGET_MS ]] || fail "the scan took $ms ms, budget $BUDGET_MS ms"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/storage.png"
cleanup() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.andromeda.FileOps1 -o /org/andromeda/FileOps1 \
    -m org.andromeda.FileOps1.StorageCleanup "$1" | grep -oE '/org/andromeda/FileOps1/Job/[0-9]+'
}
job_done() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.andromeda.FileOps1 -o "$1" \
    -m org.freedesktop.DBus.Properties.Get org.andromeda.FileOps1.Job State | grep -q "'done'"
}
if [[ ${STORAGE_UI_TEST:-0} == 1 ]]; then
  # Find actual labels in the rendered Files window and inject pointer events through Andromeda.
  scan_count() { grep -c "storage scan [0-9]" "$OUT/files.log" || true; }
  scan_updated() { [[ $(scan_count) -gt $1 ]]; }
  capture() { run "$ANDROMEDA" settle >/dev/null; sleep 0.2; run grim "$OUT/$1.png"; }
  text_at() {
    tesseract "$OUT/$1.png" stdout --psm 11 tsv 2>/dev/null | python3 -c '
import csv
import re
import sys
from collections import defaultdict
def normalized(value):
    return "".join(re.findall(r"[a-z0-9]+", value.lower()))
needle = normalized(sys.argv[1])
lines = defaultdict(list)
for row in csv.DictReader(sys.stdin, delimiter="\t"):
    if row.get("text", "").strip():
        lines[tuple(row[k] for k in ("block_num", "par_num", "line_num"))].append(row)
for line in lines.values():
    for first in range(len(line)):
        for last in range(first + 1, len(line) + 1):
            group = line[first:last]
            if normalized(" ".join(row["text"] for row in group)) == needle:
                x = int(group[0]["left"])
                end = int(group[-1]["left"]) + int(group[-1]["width"])
                y = int(group[0]["top"]) + int(group[0]["height"]) // 2
                print((x + end) // 2, y)
                raise SystemExit
raise SystemExit(1)
' "$2"
  }
  point_at_text() {
    local image=$1 label=$2 pos
    capture "$image"
    pos=$(text_at "$image" "$label") || return 1
    read -r X_CLICK Y_CLICK <<< "$pos"
  }
  click_label() {
    local image=$1 label=$2
    if ! point_at_text "$image" "$label"; then
      run "$POINTER" 1280 720 move 930 540 axis vertical 480 axis-stop vertical >/dev/null
      WAIT_S=8 wait_for "could not find '$label' in $image.png" point_at_text "$image" "$label"
    fi
    run "$POINTER" 1280 720 move "$X_CLICK" "$Y_CLICK" click 272 >/dev/null
  }
  confirm_rightmost() {
    local image=$1 prompt=$2 right
    # The inline prompt uses readable text. OCR can omit the highlighted primary label.
    # Its action is always the rightmost button in the same row.
    if ! point_at_text "$image" "$prompt"; then
      run "$POINTER" 1280 720 move 930 540 axis vertical 480 axis-stop vertical >/dev/null
      WAIT_S=4 wait_for "could not read '$prompt' in $image.png" point_at_text "$image" "$prompt"
    fi
    right=$(run "$ANDROMEDA" windows --json | jq -er '[.. | objects | select(.app_id? == "dev.andromeda.Files")][0] | (.x + .w) | floor')
    run "$POINTER" 1280 720 move "$((right - 70))" "$Y_CLICK" click 272 >/dev/null
    printf 'passed rendered confirmation: %s\n' "$prompt"
  }
  fresh_ui() {
    run "$POINTER" 1280 720 move 930 540 axis vertical -800 axis-stop vertical >/dev/null
    sleep 0.2
  }
  before=$(scan_count)
  run "$POINTER" 1280 720 move 930 540 axis vertical 480 axis-stop vertical >/dev/null
  sleep 0.25
  click_label before-cache "Clear"
  confirm_rightmost cache-confirm "Delete app caches in"
  wait_for "the Clear confirmation did not report one skipped item" grep -Eq "storage cleanup removed [1-9][0-9]*, skipped 1" "$OUT/files.log"
  wait_for "the native Storage page did not refresh after clearing" scan_updated "$before"
  fresh_ui
  capture cache-result
  chmod u+rwx "$HOME_DIR/custom-cache/protected"
  [[ ! -e "$HOME_DIR/custom-cache/app/blob" && -f "$HOME_DIR/.cache/not-selected" &&
     -f "$HOME_DIR/custom-cache/protected/keep" ]] || fail "cache scope or partial result changed"

  before=$(scan_count)
  click_label before-downloads "Move to Trash"
  # Two names still look old to the current scan; in fact one was edited and one replaced.
  printf 'edited after scan\n' > "$HOME_DIR/Downloads/old2.zip"
  printf 'replaced after scan\n' > "$HOME_DIR/replacement.zip"
  mv -f "$HOME_DIR/replacement.zip" "$HOME_DIR/Downloads/old3.zip"
  confirm_rightmost downloads-confirm "3 old downloads"
  wait_for "Downloads did not report the changes" grep -q "old downloads trashed 1, skipped 2" "$OUT/files.log"
  wait_for "the Storage page did not refresh after downloads moved" scan_updated "$before"
  fresh_ui
  capture downloads-result
  [[ ! -e "$HOME_DIR/Downloads/old1.zip" && -e "$HOME_DIR/Downloads/new.zip" ]] || fail "Old Downloads did not settle correctly"
  grep -Fxq 'edited after scan' "$HOME_DIR/Downloads/old2.zip" || fail "An edited download was trashed"
  grep -Fxq 'replaced after scan' "$HOME_DIR/Downloads/old3.zip" || fail "A replacement download was trashed"
  grep -E "storage scan [0-9]" "$OUT/files.log" | tail -n1 | grep -q "old downloads 0 in" || fail "Storage kept stale old-download totals"

  before=$(scan_count)
  click_label before-home-trash "Empty"
  confirm_rightmost home-trash-confirm "Permanently empty the Trash"
  wait_for "the Storage page did not refresh after emptying Home Trash" scan_updated "$before"
  fresh_ui
  capture home-trash-result
  grep -E "storage scan [0-9]" "$OUT/files.log" | tail -n1 | grep -q "trash 0," || fail "Storage kept stale Home Trash totals"
else
  job=$(cleanup caches)
  wait_for "clearing custom XDG caches did not finish" job_done "$job"
  [[ ! -e "$HOME_DIR/custom-cache/app/blob" && -f "$HOME_DIR/.cache/not-selected" ]] || fail "cache scope changed"
  job=$(cleanup home-trash)
  wait_for "emptying Home Trash did not finish" job_done "$job"
fi
[[ ! -e "$HOME_DIR/.local/share/Trash/files/old.txt" && ! -e "$HOME_DIR/.local/share/Trash/info/old.txt.trashinfo" &&
   -f "$RUNTIME/another-volume/.Trash-test/files/keep" ]] || fail "Trash scope changed"
echo "pass files_storage"
