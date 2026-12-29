#!/usr/bin/env bash
# A copy that another app started (docs/design/rulebook/08-layout.md) shows in the bar's live places, with the real
# andromeda-fileops. Its name clash stays open until its app answers, so the job holds still for the test. Fails when:
#   - a bar that starts wakes the file daemon, which nobody asked for,
#   - the job does not show, or the shell answers a question that belongs to the other app,
#   - the button in the place does not cancel the job, or a cancelled job changed the file it asked about,
#   - an answered job stays in the bar.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/bar-file-jobs}
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}
export POINTER FILEOPS
export H=$RUNTIME/home

boot_headless 1
measured_at_scale_1
export ROOT
mkdir -p "$H/from" "$H/to"
echo new > "$H/from/plan.txt"
echo old > "$H/to/plan.txt"
cat >> "$H/.config/andromeda/shell/config.toml" <<'CONFIG'

[bar.default]
position = "bottom"
islands = false
start = ["live_places"]
center = ["start", "search_pill", "task_view", "windows_taskbar"]
thickness = 48
margin_ends = 0
margin_edge = 0
padding = 12
padding_end = 0
widget_spacing = 4
end = ["windows_clock"]

[dock]
enabled = false
[weather]
enabled = false
CONFIG

with_noctalia '
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-places; exit 1; }
  NAME=org.andromeda.FileOps1
  bar_reserved() {
    area=$("$ANDROMEDA" outputs --json | jq -r ".[0].usable_area.height // empty" 2> /dev/null || true)
    [[ -n $area && $area -lt 720 ]]
  }
  WAIT_S=10 wait_for "the bottom bar reserved no row" bar_reserved
  y=$(( (720 + area) / 2 ))
  # The first place offers a Focus; a job takes the empty second one.
  second() { "$NOCTALIA" msg live-places | sed -n 2p; }
  second_is() { [[ $(second) == "$1" ]]; }
  expect() { poll_for 8 second_is "$1" || fail "$2: wanted $1, got $(second)"; }
  owned() { gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus -m org.freedesktop.DBus.NameHasOwner "$NAME" | grep -q true; }
  expect "-" "an idle bar"
  ! owned || fail "the bar started the file daemon"

  "$FILEOPS" > "$OUT/fileops.log" 2>&1 &
  WAIT_S=5 wait_for "the file daemon is not on the bus" owned
  # A path as the byte array the daemon reads.
  path() { printf "["; printf "%s" "$1" | od -An -v -tx1 | tr -s " \n" "\n" | sed "/^$/d; s/^/byte 0x/" | paste -sd "," | tr -d "\n"; printf "]"; }
  # Prints the object path of the job.
  copy() { gdbus call --session -d "$NAME" -o /org/andromeda/FileOps1 -m "$NAME.Copy" "[$(path "$H/from/plan.txt")]" "$(path "$H/to")" | grep -o "/org/[A-Za-z0-9_/]*"; }
  state_is() { gdbus call --session -d "$NAME" -o "$1" -m org.freedesktop.DBus.Properties.Get "$NAME.Job" State | grep -q "$2"; }

  job=$(copy)
  poll_for 5 state_is "$job" conflict || fail "the copy did not ask about plan.txt"
  asks="Asks you|plan.txt|close"
  expect "$asks" "a copy with a question"
  # Not stable_grim: a screenshot is a capture too, and the places name nothing right after one.
  settle_shell; grim -g "0,$area 1280x$((720 - area))" "$OUT/asks.png"
  state_is "$job" conflict || fail "the shell answered the question of another app"
  # Someone else sees the screen (this client holds a capture session, as a screen share does): the file is not named.
  "$ROOT/compositor/build-debug/tests/capture-client" > "$OUT/capture.log" 2>&1 &
  capture=$!
  expect "Asks you|Asks you in Files|close" "while the screen is shared"
  kill "$capture"
  expect "$asks" "after the share ended"
  # The round button: 20 from the end of the second place.
  "$POINTER" 1280 720 move 320 "$y" click 272 > /dev/null
  poll_for 5 state_is "$job" cancelled || fail "the button did not cancel the copy"
  "$POINTER" 1280 720 move 900 200 > /dev/null
  expect "-" "after the cancel"
  [[ $(cat "$H/to/plan.txt") == old && $(ls "$H/to" | wc -l) == 1 ]] || fail "the cancelled copy changed the folder"

  job=$(copy)
  expect "$asks" "the second copy"
  gdbus call --session -d "$NAME" -o "$job" -m "$NAME.Job.ResolveConflict" keep_both true > /dev/null
  poll_for 5 state_is "$job" done || fail "the answered copy did not end"
  expect "-" "after the answer"
  [[ $(ls "$H/to" | wc -l) == 2 ]] || fail "keep both did not add a file"
'
echo "ok bar_file_jobs"
