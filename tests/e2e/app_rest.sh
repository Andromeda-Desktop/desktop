#!/usr/bin/env bash
# Usage: tests/e2e/app_rest.sh [app...]
# Every app of the registry (tools/app_definition.py), or the named ones, each alone and in focus in a headless session
# of its own, against tests/app-rest-limits.tsv: wake-ups, processor time and the frames it causes while nothing
# changes, in sight and on another workspace, and its memory; the processor time of its start until it rests, of two scrolls, typing and a
# drag in it, and the rest and memory it comes back to. Fails above a limit, for an app without limits, and for one that opens
# no window. $OUT/<app>/use.txt has the frames of each use, and pictures before and after it lie beside it.
# A limit starts at what the app does today; it only falls, and it rises only with the reason in its last column.
# JOBS: sessions at a time (default: one per processor). Results and logs: $OUT (default /var/tmp/agent/app-rest).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd -P)
export OUT=${OUT:-/var/tmp/agent/app-rest}
REST_S=15 WINDOW_S=20 LOAD_S=5 ROLL_S=2 WAIT_S=40

if [[ ${1:-} != --one ]]; then
  mkdir -p "$OUT"
  (($#)) || read -ra all <<< "$(python3 "$ROOT/tools/app_definition.py" build-apps)"
  apps=("${@:-${all[@]}}")
  for app in "${apps[@]}"; do rm -rf "${OUT:?}/$app"; done
  printf '%s\n' "${apps[@]}" | xargs -P "${JOBS:-$(nproc)}" -I{} sh -c '"$0" --one {} > "$OUT/{}.out" 2>&1' "$0" || true
  faults=()
  fault() { faults+=("FAIL $*") && echo "FAIL $*"; }
  # ubuntu-e2e.sh takes the pictures of a failed script from here, all into one folder.
  pictures=$ROOT/artifacts/app-rest
  for app in "${apps[@]}"; do
    mkdir -p "$pictures"
    for picture in "$OUT/$app"/*.png; do
      [[ ! -e $picture ]] || cp "$picture" "$pictures/$app-${picture##*/}"
    done
    if [[ ! -s $OUT/$app/values ]]; then
      fault "$app: $(tail -n 1 "$OUT/$app.out")"
      continue
    fi
    while read -r what value; do
      row=$(grep -P "^$app\t$what\t" "$ROOT/tests/app-rest-limits.tsv" || true)
      # A limit of its own where the processor draws is for what costs more there.
      [[ -n $row ]] || row=$(grep -P "^$app\t${what/_no_gpu/}\t" "$ROOT/tests/app-rest-limits.tsv" || true)
      IFS=$'\t' read -r _ _ limit why <<< "$row"
      if [[ -z ${limit:-} ]]; then
        fault "$app $what $value: no limit in tests/app-rest-limits.tsv"
      elif ((value > limit)); then
        fault "$app $what $value, limit $limit${why:+: $why}"
      else
        echo "ok   $app $what $value (limit $limit)"
      fi
    done < "$OUT/$app/values"
  done
  # GitHub's log has only the end of this.
  ((!${#faults[@]})) || { printf '%s\n' "" "${faults[@]}" && exit 1; }
  exit 0
fi

app=$2
OUT=$OUT/$app
# shellcheck source=tests/e2e/lib.sh
source "$ROOT/tests/e2e/lib.sh"
fail() { echo "$*" >&2; exit 1; }
set -E
trap 'echo "line $LINENO failed: $BASH_COMMAND" >&2' ERR
id=$(sed -n 's/^id = "\(.*\)"$/\1/p' "$ROOT/apps/$app/app.toml")
name=$(sed -n 's/^Exec=\([^ ]*\).*/\1/p' "$ROOT/apps/$app/data/$id.desktop" | head -n 1)
program=$(find "$ROOT/build/subprojects" -maxdepth 2 -type f -executable -name "$name" | head -n 1)
[[ -n $program ]] || fail "not built: tools/f7.sh"
mkdir -p "$OUT"
export ANDROMEDA_FRAME_LOG=$OUT/frames.log DESK_FRAME_STATS=1
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
bus=(env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS")
home=$RUNTIME/home
# The shell, for an app that shows what the shell has. Its own frames are on the screen then, so the app's are not counted.
shell=
start_shell() { # CONFIG
  shell=1
  printf '\n[weather]\nenabled = false\n%s\n' "$1" >> "$home/.config/andromeda/shell/config.toml"
  spawn "${bus[@]}" DBUS_SYSTEM_BUS_ADDRESS="$BUS_ADDRESS" "$NOCTALIA" > "$OUT/shell.log" 2>&1
  shell_answers() { run "$NOCTALIA" msg status > /dev/null 2>&1; }
  wait_for "the shell does not answer" shell_answers
  run "$ANDROMEDA" settle > /dev/null
}
# What an app is at rest and in use with: much of what people open in it.
content=()
case $app in
  editor)
    content=("$home/large.txt")
    awk 'BEGIN { for (i = 0; i < 1400000; i++) printf "%07d line of words\n", i }' > "${content[0]}"
    ;;
  files)
    content=("$home/many")
    mkdir "${content[0]}"
    (cd "${content[0]}" && seq -f "file %g.txt" 5000 | xargs -d '\n' touch)
    ;;
  notes)
    mkdir -p "$home/Documents/Notes"
    awk -v folder="$home/Documents/Notes" 'BEGIN {
      for (n = 1; n <= 1000; n++) {
        file = sprintf("%s/Note %04d.md", folder, n)
        printf "---\nid: rest-%d\ncreated: 2026-12-01T10:00:00+01:00\n---\n# Note %d\n", n, n > file
        for (i = 0; i < 60; i++) printf "- plain line %d of words\n\n", i > file
        close(file)
      }
    }'
    ;;
  player)
    mkdir -p "$home/Music/Album"
    printf 'XDG_MUSIC_DIR="%s"\n' "$home/Music" > "$home/.config/user-dirs.dirs"
    ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=440:duration=5" -metadata album=Album "$RUNTIME/song.flac"
    for n in {1..1000}; do cp "$RUNTIME/song.flac" "$home/Music/Album/Song $n.flac"; done
    ;;
  store)
    mkdir -p "$RUNTIME/store/applications"
    touch "$RUNTIME/store/many"
    spawn "${bus[@]}" python3 -I "$ROOT/tests/e2e/store_stub.py" "$RUNTIME/store" > "$OUT/stub.log" 2>&1
    stub_answers() { busctl --address="$BUS_ADDRESS" status org.andromeda.Store1 > /dev/null 2>&1; }
    wait_for "the store's service is not on the bus" stub_answers
    ;;
  terminal)
    content=(-e bash -c 'seq -f "line %g of a long output" 100000; exec bash --norc')
    ;;
  time)
    mkdir -p "$RUNTIME/calendars/day"
    # A day with 100, then eight a day; none today, where the hour of the run decides how many are left to list.
    tomorrow=$(date -d tomorrow\ 00:00 +%s)
    for n in {0..199}; do
      if ((n < 100)); then at=$((n % 24 * 3600)); else at=$(((n / 8 - 11) * 86400 + (8 + n % 8) * 3600)); fi
      start=$(date -u -d "@$((tomorrow + at))" +%Y%m%dT%H%M%SZ)
      printf '%s\r\n' BEGIN:VCALENDAR VERSION:2.0 PRODID:-//rest//EN BEGIN:VEVENT "UID:$n@local" "DTSTAMP:$start" \
        "DTSTART:$start" DURATION:PT45M "SUMMARY:Event $n" END:VEVENT END:VCALENDAR > "$RUNTIME/calendars/day/$n.ics"
    done
    start_shell "$(printf '[calendar]\nenabled = true\n[calendar.account.local]\ntype = "vdir"\npath = "%s"' "$RUNTIME/calendars")"
    ;;
  viewer) content=("$ROOT/andromeda-ui/assets/andromeda-wallpaper.png") ;;
  wallpaper)
    mkdir "$RUNTIME/walls"
    # The pictures installed on this machine stay out of the list.
    export ANDROMEDA_PACKAGED_WALLPAPERS_DIR=$RUNTIME/packaged-wallpapers
    for n in {1..100}; do printf '%s\0' "$n"; done | xargs -0 -P 4 -I{} \
      magick -size 1920x1080 "gradient:hsl({},60%,30%)-hsl({},60%,70%)" "$RUNTIME/walls/{}.jpg"
    start_shell "$(printf '[wallpaper]\nenabled = true\ndirectory = "%s"' "$RUNTIME/walls")"
    ;;
  # It has no window of its own: the shell hands it a picture.
  markup) content=(--service) ;;
esac
spawn "${bus[@]}" "$program" "${content[@]}" > "$OUT/app.log" 2>&1
if [[ $app == markup ]]; then
  on_bus() { gdbus introspect --address "$BUS_ADDRESS" -d "$id" -o /dev/andromeda/Markup > /dev/null 2>&1; }
  wait_for "it is not on the bus" on_bus
  spawn "${bus[@]}" python3 "$ROOT/tests/e2e/markup_open.py" > "$OUT/open.log" 2>&1
fi
has_window() { run "$ANDROMEDA" windows --json | jq -e --arg id "$id" 'any(.. | objects; .app_id? == $id)' > /dev/null; }
wait_for "it opened no window" has_window
pid=
for process in $(pgrep -u "$UID" -f "^$program"); do
  # Another run on this machine has the same program.
  [[ $(readlink "/proc/$process/exe") != "$program" ]] || ! grep -qzF "$RUNTIME" "/proc/$process/environ" || pid=$process
done
[[ -n $pid ]] || fail "it has a window but no process"

# A thread can end between the listing and the reading.
threads() {
  { cat /proc/"$pid"/task/*/status 2> /dev/null || true; } \
    | awk '/^Pid:/ { t = $2 } /^voluntary_ctxt_switches/ { print t, $2 }' | sort
}
cpu_ms() { sed 's/.*) //' "/proc/$pid/stat" | awk -v hz="$(getconf CLK_TCK)" '{ print ($12 + $13) * 1000 / hz }'; }
frames() { cat "$ANDROMEDA_FRAME_LOG" 2> /dev/null | wc -l; }
# Its own memory: a share of the libraries would change with what else runs. Without a GPU the pictures are in it.
memory() { # NAME
  awk -v name="$1$no_gpu" '/^(Private_Dirty|SwapPss):/ { kib += $2 } END { printf "%s_mib %d\n", name, kib / 1024 }' "/proc/$pid/smaps_rollup"
}
use() { # PHASE POINTER_COMMAND...
  local phase=$1 cpu frame
  shift
  run "$ANDROMEDA" settle > /dev/null
  run grim "$OUT/$phase-before.png"
  cpu=$(cpu_ms) frame=$(frames)
  run "$POINTER" 1280 720 "$@" > /dev/null
  # The content rolls on after the last notch, which the compositor does not know of.
  sleep "$ROLL_S"
  run "$ANDROMEDA" settle > /dev/null
  [[ -d /proc/$pid ]] || fail "it ended by itself: $phase"
  # Without a GPU the processor draws the pictures too.
  echo "$phase${no_gpu}_ms $(($(cpu_ms) - cpu))"
  echo "$phase $(($(frames) - frame)) frames" >> "$OUT/use.txt"
  run grim "$OUT/$phase-after.png"
}
# A limit on the cost of a scroll says nothing when the content stands still. A short page is back at its top after
# the scroll, so a few notches more show whether it moves.
scrolls() {
  run "$POINTER" 1280 720 "${notches[@]}" > /dev/null
  sleep "$ROLL_S"
  run "$ANDROMEDA" settle > /dev/null
  run grim "$OUT/scroll-more.png"
  python3 - "$OUT/scroll-after.png" "$OUT/scroll-more.png" << 'PYTHON'
import sys
from PIL import Image, ImageChops
before, after = (Image.open(path).convert("L") for path in sys.argv[1:])
moved = ImageChops.difference(before, after).point(lambda step: 255 * (step > 8))
# How much of the window changes, not how many pixels: numbered lines differ in a digit each. A scroll reaches 6 % and
# more of these squares, a clock, a caret and a scroll bar together less than 2 %.
squares = [
    moved.crop((x, y, min(x + 40, moved.width), min(y + 40, moved.height))).getbbox() is not None
    for y in range(0, moved.height, 40)
    for x in range(0, moved.width, 40)
]
sys.exit(sum(squares) < 0.03 * len(squares))
PYTHON
}
measure() { # PHASE
  sleep "$REST_S"
  local cpu frame
  threads > "$OUT/before"
  cpu=$(cpu_ms) frame=$(frames)
  [[ $1 != seen ]] || echo "start${no_gpu}_ms $cpu"
  sleep "$WINDOW_S"
  [[ -d /proc/$pid ]] || fail "it ended by itself"
  threads > "$OUT/after"
  # A thread that ended took its count along: it woke up at least once.
  echo "$1${no_gpu}_wakes $(join -a 1 -a 2 -e 0 -o 1.2,2.2 "$OUT/before" "$OUT/after" | awk '{ n += $2 ? $2 - $1 : 1 } END { print n + 0 }')"
  echo "$1${no_gpu}_ms $(($(cpu_ms) - cpu))"
  [[ -n $shell ]] || echo "$1_frames $(($(frames) - frame))"
}
no_gpu=
! grep -q 'renderer="llvmpipe' "$OUT/app.log" || no_gpu=_no_gpu
# The compositor is late with an answer while a session starts on a busy machine. Without the place of the window every
# click and scroll after this misses it.
window_place() {
  read -r x y w h <<< "$(run "$ANDROMEDA" windows --json \
    | jq -r --arg id "$id" '[.. | objects | select(.app_id? == $id)][0] | "\(.x) \(.y) \(.w) \(.h)"')"
  [[ $h =~ ^[0-9]+$ ]]
}
wait_for "the place of its window is not known" window_place
# Where its content is: the songs, the text of the note, the button that makes a picture larger than its window.
times=1
case $app in
  player) click=(64 184) ;;
  notes) click=(700 150) ;;
  viewer) click=(592 32) times=6 ;;
  *) click=() ;;
esac
if ((${#click[@]})); then
  run "$ANDROMEDA" settle > /dev/null
  clicks=(move $((x + click[0])) $((y + click[1])))
  for ((i = 0; i < times; i++)); do clicks+=(click 272 pause 100); done
  run "$POINTER" 1280 720 "${clicks[@]}" > /dev/null
fi
scroll=(move $((x + w * 2 / 3)) $((y + h * 3 / 4)))
notches=("${scroll[@]}")
for _ in {1..10}; do notches+=(notch 1 pause 16); done
for _ in {1..90}; do scroll+=(notch 1 pause 16); done
for _ in {1..30}; do scroll+=(notch -1 pause 16); done
# Evdev codes: letters where there is text to write, digits to calculate with, else the arrows.
case $app in
  editor | notes | terminal | files | store) keys=(30 31 32 33 57) ;;
  calculator) keys=(2 3 4 5 6) ;;
  *) keys=(106 108 105 103) ;;
esac
type=(keyboard-only)
for i in {0..79}; do type+=(tap "${keys[i % ${#keys[@]}]}" pause 25); done
drag=(move $((x + w * 2 / 5)) $((y + h * 2 / 5)) press 272 pause 50)
for i in {1..60}; do drag+=(move $((x + w * 2 / 5 + w * i / 200)) $((y + h * 2 / 5 + h * i / 200)) pause 16); done
drag+=(release 272)
{
  measure seen
  run grim "$OUT/seen.png"
  run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  measure hidden
  memory memory
  run "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  use scroll "${scroll[@]}"
  # These two have nothing to scroll.
  [[ $app == calculator || $app == markup ]] || scrolls || fail "a scroll moves nothing: $OUT/scroll-more.png"
  sleep "$LOAD_S"
  # What the first scroll loaded is still there for the second.
  use again "${scroll[@]}"
  use type "${type[@]}"
  use drag "${drag[@]}"
  measure after
  memory after_memory
} > "$OUT/measured"
# The app's own frames while it was used; a number for a real screen, so without a limit here.
grep -oE "anim .*" "$OUT/app.log" >> "$OUT/use.txt" || true
mv "$OUT/measured" "$OUT/values"
