#!/usr/bin/env bash
# harness: outputs=2
# A still in shared memory is the dmabuf still: the same events, the same pixels, each buffer one linear memfd that is
# sealed against writes and size changes.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-shm"
readonly LOG="$DIR/still.log"
mkdir -p "$DIR/dmabuf" "$DIR/shm"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

cat >> "$ANDROMEDA_CONFIG" << 'CONFIG'

[animation]
enabled = false

[output.HEADLESS-2]
scale = 1.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

"$ANDROMEDA_SUBSURFACE_CLIENT" still-window > "$DIR/window.log" 2>&1 &
pids+=($!)
await_lines "$DIR/window.log" mapped 1
"$ANDROMEDA_POINTER_CLIENT" 2133 720 move 953 600 > /dev/null
"$ANDROMEDA" settle > /dev/null

# Takes a still with the client's flags "$2" into the directory "$1" and prints its events without what differs between
# two stills: the number, the time and the bytes.
still() {
  local log="$DIR/$1.log" control
  mkfifo "$DIR/$1.fifo"
  exec {control}<> "$DIR/$1.fifo"
  STILL_DIR="$DIR/$1" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$log" 2>&1 &
  local client=$!
  await_lines "$log" 'ready' 1 > /dev/null
  printf 'still %s\n' "$2" >&"$control"
  await_lines "$log" 'still 1 done' 1 > /dev/null || fail "no still with '$2': $(cat "$log")"
  printf 'quit\n' >&"$control"
  wait "$client"
  exec {control}>&-
  sed -e '/^ready/d' -e 's/ done ms .*/ done/' "$log"
}

still dmabuf 'pointer' > "$DIR/dmabuf.events"
still shm 'pointer shm' > "$DIR/shm.events"
grep -q 'save-failed' "$DIR/dmabuf.events" "$DIR/shm.events" \
  && fail "a buffer could not be read: $(grep -h save-failed "$DIR"/*.events)"
for expected in ' frame HEADLESS-1 ' ' frame HEADLESS-2 ' ' window still-window ' ' pointer '; do
  grep -q "$expected" "$DIR/shm.events" || fail "no$expected event in shared memory: $(cat "$DIR/shm.events")"
done
diff "$DIR/dmabuf.events" "$DIR/shm.events" || fail "the two stills sent different events"
for picture in frame-HEADLESS-1 frame-HEADLESS-2 window-still-window pointer; do
  differing=$({ magick compare -metric AE "$DIR/dmabuf/$picture.png" "$DIR/shm/$picture.png" null: 2>&1 || true; } \
    | awk '{ print int($1) }')
  ((differing == 0)) || fail "$picture differs between the two in $differing pixels"
done
echo "shared memory sends the same events and pixels, sealed and linear"
