#!/usr/bin/env bash
# Usage: tests/counts.sh [--dry-run] [--update] [--no-headers] <shell build dir>
# Counts of the shell that do not depend on the machine, against tests/counts-limits.tsv (name, limit, why): work at
# rest, frames and merged draw calls per scene, what opening and closing a window draws, and objects compiled after an edit of a header (from the build's last
# compile, nothing is built). Fails above a limit. Only counts with a line there are checked; the rest are printed.
# --update fills limits of "-" and lowers the others, except a "<=" ceiling, which leaves room for a count that varies; it writes nothing when a count rose. --dry-run checks tools and
# paths and starts nothing. --no-headers leaves out the objects compiled after an edit, which need a full build. Results and logs go to $OUT (default /var/tmp/agent/counts).
set -euo pipefail
SELF=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)/$(basename "${BASH_SOURCE[0]}")
ROOT=${SELF%/tests/*}
LIMITS=$ROOT/tests/counts-limits.tsv

WINDOW_S=20
REST_S=11 # past the shell's one-shot start-up work (the speaker offer runs 10 s after start)
QUIET_US=400000 # longer than a pause inside an open, over before an open field's caret first blinks
TICK_FROM_S=58 # the wait for rest ends in the last second of the minute: the bar's stats repaint every 4 s
# shellcheck source=tests/e2e/measure.sh
source "$ROOT/tests/e2e/measure.sh"

# Runs inside the session, beside the shell that with_noctalia started last.
session_body() {
  fail() { echo "FAIL: $*" >&2; exit 1; }
  check_shell

  shell_frames() { grep -c 'frame-stats ' "$OUT/noctalia.log" || true; }
  still() {
    local now
    now="$(lines "$OUT/frames.log") $(shell_frames)"
    [[ $now == "$seen" ]] || { seen=$now; since=${EPOCHREALTIME/[.,]/}; }
    ((${EPOCHREALTIME/[.,]/} - since >= QUIET_US))
  }
  quiet() { seen= since=0; wait_for "the screen did not come to rest" still; }
  snapshot() {
    quiet
    frames0=$(lines "$OUT/frames.log")
    shell0=$(shell_frames)
  }
  # The frame log writes a frame three builds later: a difference of line counts is still the frames drawn between.
  scene() { # NAME: what was drawn since the snapshot
    local draws frames
    quiet
    frames=$(($(lines "$OUT/frames.log") - frames0))
    ((frames > 0)) || fail "$1 drew nothing: the scene ended before it was there"
    result "${1}_frames" "$frames"
    result "${1}_shell_frames" "$(($(shell_frames) - shell0))"
    draws=$(grep 'frame-stats ' "$OUT/noctalia.log" | tail -n +"$((shell0 + 1))" |
      sed -nE 's/.* batched=[0-9]+\/([0-9]+) .*/\1/p' | sort -n | tail -n 1)
    result "${1}_draws" "${draws:-0}"
  }

  sleep "$REST_S"
  while :; do
    sleep $(((TICK_FROM_S - 10#$(date +%S) + 60) % 60))
    snapshot
    ((10#$(date +%S) >= TICK_FROM_S)) && break # else the screen came to rest after the minute
  done
  local minute
  minute=$(date +%H:%M)
  # Only a repaint of the new minute is the tick; a stats repaint before it is not.
  ticked() {
    [[ $(date +%H:%M) != "$minute" ]] && log_since "$OUT/noctalia.log" 0 "^$(date +%H:%M):00.*frame-stats "
  }
  WAIT_S=15 wait_for "the bar did not draw the clock tick" ticked
  scene tick

  rest_window :
  result rest_frames "$rest_frames"
  result rest_timeouts "$rest_timers"
  msg status > "$OUT/status.json"
  result rest_panels_built "$(jq '[.panelsBuilt[] | select(.)] | length' "$OUT/status.json")"

  minute=$(date +%H%M)
  opened() { [[ $(msg panel-state) == "$1"* ]] && (($(shell_frames) > shell0)); }
  closed() {
    [[ $(msg panel-state) == none ]] && "$ANDROMEDA" layers --json |
      jq -e '[.. | objects | select(.namespace? == "andromeda-panel" and .mapped == true)] | length == 0' > /dev/null
  }
  # The bar's stats repaint every 4 s at most, always at the same beat. One during an open keeps the scene going until
  # the search field's caret blinks: open right after the beat. The rest window before this has no other repaint.
  local panel stats_at
  stats_at=$(grep 'frame-stats 1280x' "$OUT/noctalia.log" | tail -n 1 | cut -c7-8,10-12)
  # Without a GPU a panel's first frame builds its programs for longer than QUIET_US, and the scene ended before the
  # panel was there: each opens once before it is counted.
  for panel in launcher control-center; do
    shell0=$(shell_frames)
    msg panel-open "$panel" > /dev/null
    wait_for "$panel did not open" opened "$panel"
    "$ANDROMEDA" settle > /dev/null
    msg panel-close > /dev/null
    wait_for "$panel did not close" closed
  done
  for panel in launcher control-center; do
    sleep "$(awk -v last="$stats_at" -v now="$(date +%S%3N)" 'BEGIN { printf "%.3f", ((last + 300 - now) % 4000 + 4000) % 4000 / 1000 }')"
    snapshot
    msg panel-open "$panel" > /dev/null
    wait_for "$panel did not open" opened "$panel"
    scene "${panel/-/_}"
    msg panel-close > /dev/null
    wait_for "$panel did not close" closed
  done

  dock_mapped() {
    "$ANDROMEDA" layers --json | jq -e 'any(.[]; .namespace == "andromeda-dock" and .mapped)' > /dev/null
  }
  dock_gone() { ! dock_mapped; }
  wait_for "there is no dock" dock_mapped
  msg dock-hide > /dev/null
  wait_for "the dock did not go" dock_gone
  snapshot
  msg dock-show > /dev/null
  wait_for "the dock did not come" dock_mapped
  scene dock

  # Two windows of apps the dock shows: focus moves between them, then the focused one changes its title.
  windows_are() { "$ANDROMEDA" windows --json | jq -e "$1" > /dev/null; }
  beside_bar() { # NAME: repaints since the snapshot of surfaces narrower than the screen: the dock, the island, panels
    result "${1}_beside_bar_frames" "$(grep 'frame-stats ' "$OUT/noctalia.log" | tail -n +"$((shell0 + 1))" |
      grep -vc 'frame-stats 1280x' || true)"
  }
  drawn() { # NAME: what the frames since the snapshot drew, in hundredths of the screen
    result "${1}_drawn" "$(tail -n +"$((frames0 + 1))" "$OUT/frames.log" | awk '{ n += $16 } END { printf "%d", n * 100 / 1280 / 720 }')"
  }
  local app
  local n=0 # the first window has the screen, the second moves it aside
  for app in Files Terminal; do
    n=$((n + 1))
    snapshot
    foot --config=/dev/null --app-id="dev.andromeda.$app" --title="$app" bash -c \
      'trap "printf \"\e]2;Renamed\a\"" USR1; echo $$ > "$1"; while :; do sleep 600 & wait; done' _ "$OUT/$app.pid" \
      > "$OUT/$app.log" 2>&1 &
    wait_for "$app did not open" windows_are "any(.[]; .title == \"$app\" and .active)"
    scene "window_open_$n"
    drawn "window_open_$n"
  done
  snapshot
  "$ANDROMEDA" msg window-focus-left > /dev/null
  wait_for "focus did not move" windows_are 'any(.[]; .title == "Files" and .active)'
  scene focus
  beside_bar focus
  snapshot
  kill -USR1 "$(< "$OUT/Files.pid")"
  wait_for "the title did not change" windows_are 'any(.[]; .title == "Renamed")'
  scene title
  beside_bar title
  snapshot
  kill "$(< "$OUT/Terminal.pid")"
  wait_for "the window did not close" windows_are 'all(.[]; .title != "Terminal")'
  scene window_close
  drawn window_close
  [[ $(date +%H%M) == "$minute" ]] || fail "the minute changed during the scenes"
}

if [[ ${1:-} == --session ]]; then
  export OUT=$COUNTS_OUT/session
  export ANDROMEDA_IDLE_PROFILE=1 ANDROMEDA_PROFILE=1
  export ANDROMEDA_FRAME_LOG=$OUT/frames.log
  export NOCTALIA=$COUNTS_BUILD/andromeda-shell
  export WINDOW_S REST_S QUIET_US TICK_FROM_S
  measure_boot
  printf '\n[dock]\nplace = "edge"\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
  # The machine's installed apps would change what the launcher and the dock draw: the session has its own.
  mkdir -p "$RUNTIME/data/applications"
  for entry in /usr/share/*; do
    [[ ${entry##*/} == applications ]] || ln -s "$entry" "$RUNTIME/data/"
  done
  for name in dev.andromeda.Files dev.andromeda.Terminal dev.andromeda.Settings counts-{01..40}; do
    printf '[Desktop Entry]\nType=Application\nName=%s\nExec=true\nIcon=application-x-executable\n' "$name" \
      > "$RUNTIME/data/applications/$name.desktop"
  done
  export XDG_DATA_DIRS=$RUNTIME/data
  measure_run session_body
  exit 0
fi

usage="usage: tests/counts.sh [--dry-run] [--update] [--no-headers] <shell build dir>"
dry_run=0 update=0 headers=1 build=
while (($#)); do
  case $1 in
    --dry-run) dry_run=1 ;;
    --update) update=1 ;;
    --no-headers) headers=0 ;;
    -*) echo "$usage" >&2; exit 2 ;;
    *) [[ -z $build ]] || { echo "one build dir only" >&2; exit 2; }; build=$1 ;;
  esac
  shift
done
[[ -n $build ]] || { echo "$usage" >&2; exit 2; }

missing=0
need_build "$build" ninja sort
# The shell is one part of the root build, which holds the records of every part.
project=${build%/subprojects/*}
for file in compile_commands.json meson-info/intro-targets.json meson-info/meson-info.json; do
  need "$project/$file" test -r "$project/$file"
done
need "$LIMITS" test -r "$LIMITS"
((missing == 0)) || exit 1
if ((dry_run)); then
  echo "dry run: tools and paths are in place"
  exit 0
fi

export COUNTS_BUILD=$build COUNTS_OUT=${OUT:-/var/tmp/agent/counts} ANDROMEDA=$compositor
mkdir -p "$COUNTS_OUT"
SECONDS=0

# Prints "count header" for the headers of shell/src and andromeda-ui/src, over the objects of the static libraries and the
# installed programs and modules: test programs are compiled only on request, so a count with them would vary.
header_dependents() {
  local recorded
  recorded=$(jq -r .directories.build "$project/meson-info/meson-info.json")
  awk '
    FILENAME == ARGV[1] { target[$0] = 1; next }
    FILENAME == ARGV[2] {
      dir = $0; if (sub(/\.p\/.*/, ".p", dir) && dir in target && !/features_growth/) wanted[$0] = 1
      next
    }
    /^[^ ].*: #deps / { object = $0; sub(/: #deps .*/, "", object); keep = object in wanted; if (keep) seen[object] = 1; next }
    keep && /^    \.\.\/subprojects\/(shell|andromeda-ui)\/src\/.*\.h$/ {
      header = $1
      if (sub(/^\.\.\/subprojects\//, "", header))
        if (!((object, header) in counted)) { counted[object, header] = 1; dependents[header]++ }
    }
    END {
      for (object in wanted) if (!(object in seen)) absent++
      if (absent) { printf "counts: %d objects of the build were never compiled; build it first\n", absent > "/dev/stderr"; exit 1 }
      for (header in dependents) print dependents[header], header
    }' \
    <(jq -r --arg build "$recorded/" '.[]
        | select(.filename[0] | test("/subprojects/(shell|andromeda-ui|andromeda-services)/"))
        | select((.type == "static library" and .build_by_default) or (.installed and (.type | test("executable|shared"))))
        | (.filename[0] | ltrimstr($build)) + ".p"' "$project/meson-info/intro-targets.json") \
    <(jq -r '.[].output' "$project/compile_commands.json") \
    <(cd "$project" && ninja -t deps)
}
: > "$COUNTS_OUT/headers"
((!headers)) || header_dependents | LC_ALL=C sort -k1,1nr -k2 > "$COUNTS_OUT/headers"

"$SELF" --session > "$COUNTS_OUT/session.log" 2>&1 || {
  echo "counts: the session failed; logs in $COUNTS_OUT" >&2
  tail -n 15 "$COUNTS_OUT/session.log" >&2
  exit 1
}

# A limit of a rank holds for whichever header is there now.
declare -A measured=() note=()
while IFS='=' read -r name value; do measured[$name]=$value; done < "$COUNTS_OUT/session/result"
rank=0
while read -r value header; do
  rank=$((rank + 1))
  if ((rank <= 15)); then
    printf -v name 'deps_rank_%02d' "$rank"
    measured[$name]=$value note[$name]=$header
  fi
  case $header in
    shell/src/config/config_types.h) measured[deps_config_types_h]=$value ;;
    shell/src/shell/panel/panel.h) measured[deps_panel_h]=$value ;;
    andromeda-ui/src/ui/builders.h) measured[deps_builders_h]=$value ;;
  esac
done < "$COUNTS_OUT/headers"

failed=0
declare -A limited=()
rows=()
while IFS= read -r row || [[ -n $row ]]; do
  if [[ -z $row || $row == \#* ]]; then
    rows+=("$row")
    continue
  fi
  IFS=$'\t' read -r name limit why <<< "$row"
  limited[$name]=1
  value=${measured[$name]:-}
  shown="$name ${value:-?}${note[$name]:+ (${note[$name]})}"
  if ((!headers)) && [[ $name == deps_* ]]; then
    :
  elif [[ -z $value ]]; then
    echo "FAIL $name: nothing measured"
    failed=1
  elif [[ $limit == - ]]; then
    if ((update)); then limit=$value; else
      echo "FAIL $shown: no limit yet, run --update"
      failed=1
    fi
  elif [[ ! ${limit#<=} =~ ^[0-9]+$ ]]; then
    echo "FAIL $name: '$limit' is not a limit; columns are separated by tabs"
    failed=1
  elif ((value > ${limit#<=})); then
    echo "FAIL $shown, limit $limit: $why"
    failed=1
  else
    echo "ok   $shown (limit $limit)"
    ((!update)) || [[ $limit == '<='* ]] || limit=$value
  fi
  rows+=("$name"$'\t'"$limit"$'\t'"$why")
done < "$LIMITS"
for name in "${!measured[@]}"; do
  [[ -n ${limited[$name]:-} ]] || echo "info $name ${measured[$name]}${note[$name]:+ (${note[$name]})}"
done | sort

if ((update && failed == 0)); then
  printf '%s\n' "${rows[@]}" > "$LIMITS"
  echo "counts: limits written to $LIMITS"
elif ((update)); then
  echo "counts: limits left as they are"
fi
echo "counts: took ${SECONDS} s; results in $COUNTS_OUT"
exit "$failed"
