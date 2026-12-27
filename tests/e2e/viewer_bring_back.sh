#!/usr/bin/env bash
# Viewer: unsaved changes to a PDF are there again after the Viewer itself was ended.
# Fails when:
#   - the next Viewer does not make them again, by itself when it starts without a document, or cannot undo them,
#   - a save after that asks about a changed file, or does not write them,
#   - changes made after a save are lost,
#   - a file that was replaced meanwhile is overwritten without asking,
#   - changes whose return ended the Viewer come back without asking, or are gone,
#   - a document that was saved, or closed with Don't Save, leaves something on the disk.
# Writes viewer-*.log, 1-back.png and 2-asks.png to $OUT (default ./artifacts/viewer-bring-back).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-bring-back}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer

boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
FILE=$DOCS/Trail.pdf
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
start() { # name [file]
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" ${2:+"$2"} > "$OUT/viewer-$1.log" 2>&1 &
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
SAVED=" saved /"
KEPT=$RUNTIME/home/.local/state/andromeda/$APP/unsaved
kept() { compgen -G "$KEPT/*/changes" > /dev/null; }
nothing_kept() { ! compgen -G "$KEPT/*" > /dev/null; }
size() { stat -c %s "$KEPT"/*/changes 2> /dev/null || echo 0; }
grown() { (($(size) > $1)); }
end_viewer() { pkill "${1:--KILL}" -f -- "^$VIEWER" || fail "there is no Viewer to end"; wait_for "the Viewer is still there" unmapped; }
highlight() { # the whole page, from its menu
  local before; before=$(size)
  action edit.select-all; sleep 0.5
  menu
  run wtype -k Down -k Down -k Return # Copy, Highlight
  wait_for "the highlight is not on the disk" grown "$before"
}

start first "$FILE"
wait_for "the file has marks before any was made" newest first 0
nothing_kept || fail "a document that was only read is on the disk"
highlight
wait_for "the page does not list the highlight" newest first 1
end_viewer
cp "$FILE" "$RUNTIME/before.pdf"

# Started without a document.
start second
wait_for "the highlight did not come back" newest second 1
logged second "unsaved changes are back" || fail "it was not brought back"
sleep 0.5; run grim "$OUT/1-back.png"
cmp -s "$FILE" "$RUNTIME/before.pdf" || fail "the file was changed without a save"
action edit.undo
wait_for "undo did not take it away" newest second 0
action edit.redo
wait_for "redo did not make it again" newest second 1
action file.save
wait_for "the file was not saved" logged second "$SAVED" 1
echo "PASS the changes are back, and saved"

# Changes on top of a save.
wait_for "something waits after a save" eval '! kept'
action edit.undo
wait_for "undo after a save did nothing" newest second 0
wait_for "the change after a save is not on the disk" kept
end_viewer
start third "$FILE"
wait_for "the change after the save did not come back" newest third 0
action edit.redo
wait_for "the history is not there" newest third 1
wait_for "the state of the file waits" eval '! kept'
action window.close
wait_for "a document as its file has it asked before closing" unmapped
wait_for "a closed document is still on the disk" nothing_kept
echo "PASS changes after a save are back, with their history"

# Asked to end, as at a logout that does not wait. Another program replaced the file while no Viewer was there.
pdf "$FILE" "Over the pass"
start fourth "$FILE"
highlight
end_viewer -TERM
pdf "$FILE" "Another version"
start fifth "$FILE"
wait_for "the highlight did not come back" newest fifth 1
action file.save
wait_for "the save did not ask about the other version" logged fifth "changed on disk"
sleep 0.6; run wtype -k Return # Keep Both
wait_for "no copy beside it" logged fifth "$SAVED" 1
(($(find "$DOCS" -name "*.pdf" | wc -l) == 2)) || fail "both versions are not there: $(ls "$DOCS")"
action window.close
wait_for "the window did not close" unmapped
wait_for "something is left on the disk" nothing_kept
echo "PASS a file that changed is asked about"

# Ended while they were made again: it asks. Then Don't Save.
pdf "$FILE" "Over the pass"
start sixth "$FILE"
highlight
end_viewer
printf '\1' | dd of="$(echo "$KEPT"/*/changes)" bs=1 seek=8 conv=notrunc status=none
start seventh "$FILE"
wait_for "it did not ask" logged seventh "were tried before"
sleep 0.6; run grim "$OUT/2-asks.png"
newest seventh 0 || fail "they came back without an answer"
run wtype -k Return # Try Again
wait_for "Try Again did not bring them back" newest seventh 1
action window.close; sleep 0.6
run wtype -k Tab -k Return # Don't Save
wait_for "Don't Save did not close" unmapped
wait_for "Don't Save left them on the disk" nothing_kept
start eighth "$FILE"
sleep 0.5; newest eighth 0 || fail "what nobody wanted came back"
echo "PASS it asks after a failed try, and Don't Save is the end of them"
