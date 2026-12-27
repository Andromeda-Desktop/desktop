#!/usr/bin/env bash
# Viewer: a save does not write over a PDF that another program changed while it was open.
# Fails when:
#   - save_file_test fails (the check right before the rename, and the names of copies),
#   - a save asks although nobody else touched the file,
#   - a save writes over a file that was replaced, or written in place, before the question has an answer,
#   - Escape saves anything, Keep Both changes the other program's file, or the tab does not go on with the copy,
#   - Replace does not save, or closing the window with Save skips the question.
# Writes viewer-*.log and the picture 1-question.png to $OUT (default ./artifacts/viewer-save-changed).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-save-changed}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer

# The cloud run builds the unit tests of the apps but starts only those of the compositor and the shell.
"$ROOT/apps/viewer/build/save_file_test" || { echo "FAIL: save_file_test"; exit 1; }
echo "PASS save_file_test"

boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
FILE=$DOCS/Trail.pdf
COPY="$DOCS/Trail (edited).pdf"
mkdir -p "$DOCS"
pdf() { # file title
  python3 -I - "$1" "$2" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
c.set_font_size(30); c.move_to(72, 90); c.show_text(sys.argv[2])
c.set_font_size(15)
for i in range(33):
    c.move_to(72, 130 + i * 21); c.show_text("The trail leaves the road at the stone arch and drops to the river.")
c.show_page()
s.finish()
PY
}
pdf "$FILE" "Over the pass"
pdf "$RUNTIME/home/newer.pdf" "Over the pass, second edition"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
count() { grep -c "$2" "$OUT/viewer-$1.log" || true; }
# The log holds the line at least so many times.
logged() { (($(count "$1" "$2") >= ${3:-1})); }
start() { # name file
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$2" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
  wait_for "page 1 was not rendered ($1)" logged "$1" "shown pdf page 1"
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
menu() {
  local w x y
  w=$(win); x=$(jq '.x + (.w * 0.6 | floor)' <<< "$w"); y=$(jq '.y + (.h * 0.4 | floor)' <<< "$w")
  pointer move "$x" "$y" pause 200 press 273 pause 60 release 273; sleep 0.6
}
newest() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer-$1.log" | tail -1) == "page 1 has $2 marks" ]]; }
sum() { sha256sum < "$1"; }
SAVED=" saved /"
ASKED="changed on disk"
saves() { [[ $(count first "$SAVED") == "$1" ]] || fail "$2 ($(count first "$SAVED") saves, not $1)"; }
questions() { [[ $(count first "$ASKED") == "$1" ]] || fail "$2 ($(count first "$ASKED") questions, not $1)"; }
no_parts() { [[ -z $(find "$DOCS" -name ".Trail*") ]] || fail "a save left a temporary file: $(ls -A "$DOCS")"; }

start first "$FILE"
wait_for "the file has marks before any was made" newest first 0
action edit.select-all
sleep 0.5
menu
run wtype -k Down -k Down -k Return # Copy, Highlight
wait_for "the page does not list the highlight" newest first 1
action file.save
wait_for "the file was not saved" logged first "$SAVED" 1
action edit.undo
wait_for "undo did not take the highlight away" newest first 0
action file.save
wait_for "the file was not saved a second time" logged first "$SAVED" 2
questions 0 "a save asked about a file that nobody else changed"
echo "PASS two saves in a row without a question"

# Another program renames a newer version over the file.
action edit.redo
wait_for "redo did not bring the highlight back" newest first 1
mv "$RUNTIME/home/newer.pdf" "$FILE"
newer=$(sum "$FILE")
action file.save
wait_for "a save of a replaced file did not ask" logged first "$ASKED" 1
sleep 0.6
run grim "$OUT/1-question.png"
[[ $(sum "$FILE") == "$newer" ]] || fail "the newer file was written over before any answer"
run wtype -k Escape
sleep 0.6
saves 2 "Escape saved"
[[ $(sum "$FILE") == "$newer" ]] || fail "Escape changed the newer file"
action file.save
wait_for "the next save did not ask again" logged first "$ASKED" 2
sleep 0.6
run wtype -k Return # Keep Both
wait_for "Keep Both did not save" logged first "$SAVED" 3
[[ $(sum "$FILE") == "$newer" ]] || fail "Keep Both changed the newer file"
[[ -s $COPY ]] || fail "Keep Both made no copy: $(ls -A "$DOCS")"
no_parts
echo "PASS a replaced file is kept, and the marks are in a copy"

action edit.undo
wait_for "undo did not take the highlight away from the copy" newest first 0
before=$(sum "$COPY")
action file.save
wait_for "the copy was not saved" logged first "$SAVED" 4
questions 2 "a save of the copy asked"
[[ $(sum "$COPY") != "$before" && $(sum "$FILE") == "$newer" ]] || fail "the tab did not go on with the copy"
echo "PASS the tab goes on with the copy"

# Another program writes into the same file.
action edit.redo
wait_for "redo did not bring the highlight back to the copy" newest first 1
echo "% from another program" >> "$COPY"
action file.save
wait_for "a save of a file written in place did not ask" logged first "$ASKED" 3
sleep 0.6
tail -c 40 "$COPY" | grep -q "from another program" || fail "the file written in place was written over before any answer"
run wtype -k Tab -k Return # Replace
wait_for "Replace did not save" logged first "$SAVED" 5
! grep -aq "from another program" "$COPY" || fail "Replace left the other version"
no_parts
echo "PASS Replace writes over a file that was written in place"

# Closing with Save asks too, and the window closes once there is an answer.
action edit.undo
wait_for "undo did not take the highlight away before closing" newest first 0
cp "$COPY" "$RUNTIME/home/same.pdf"
mv "$RUNTIME/home/same.pdf" "$COPY"
replaced=$(sum "$COPY")
action window.close
sleep 0.8
run wtype -k Return # Save
wait_for "Save while closing did not ask about the changed file" logged first "$ASKED" 4
sleep 0.6
mapped || fail "the window closed before the question had an answer"
run wtype -k Return # Keep Both
wait_for "the window did not close after Keep Both" unmapped
[[ $(sum "$COPY") == "$replaced" ]] || fail "closing changed the other version"
[[ -s "$DOCS/Trail (edited) (edited).pdf" ]] || fail "closing with Keep Both made no copy: $(ls -A "$DOCS")"
no_parts
echo "PASS closing with Save asks first"

start second "$COPY"
wait_for "the file that Replace wrote does not hold the highlight" newest second 1
echo "PASS the marks are in the saved file"
