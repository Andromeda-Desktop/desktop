#!/usr/bin/env bash
# Usage: tests/growth.sh [--dry-run] [--serial] <shell build dir>
# What a closed feature costs the shell as their number grows: private memory, threads, timer wake-ups and frames
# at rest with 0, 10 and 50 test panels, then memory after opening one. The build dir lies in this repo and is
# configured with -Dgrowth_test=true. Results and logs go to $OUT (default /var/tmp/agent/growth).
# --serial runs one session at a time instead of two. --dry-run checks tools and paths and starts nothing.
set -euo pipefail
SELF=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)/$(basename "${BASH_SOURCE[0]}")
ROOT=${SELF%/tests/*}

# A closed panel is an id in a map and a factory: a few hundred bytes. The limit is one page per feature, which is
# above the allocator noise between two sessions spread over 50 features (200 KB) and far below a built panel.
LIMIT_FEATURE_BYTES=4096
WINDOW_S=20
REST_S=11 # past the shell's one-shot start-up work (the speaker offer runs 10 s after start)
REST_CLOSED_S=8 # past the allocator's 1 s + 5 s decay (kJemallocConf in shell/src/main.cpp)
# Two reads of the same shell differ by a few hundred KB of allocator slack; the test panel's own cache is 4 MB.
NOISE_BYTES=524288
REOPENS=10

# Runs inside the session, beside the shell that with_noctalia started last.
session_body() {
  shell=$!
  fail() { echo "FAIL: count $COUNT $KIND: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  result() { echo "$1=$2" >> "$OUT/result"; }
  [[ $(readlink "/proc/$shell/exe") == "$(readlink -f "$NOCTALIA")" ]] || fail "process $shell is not the shell"

  # Clean pages do not count: the shell's own code is private while no second shell maps it, 50 MB that come and go.
  memory() { # NAME: written private bytes and proportional bytes of the shell
    local private pss
    read -r private pss <<< "$(awk '/^Private_Dirty:/ {p += $2} /^Pss:/ {s = $2}
      END {printf "%.0f %.0f", p * 1024, s * 1024}' "/proc/$shell/smaps_rollup")"
    result "${1}_private" "$private"
    result "${1}_pss" "$pss"
  }
  switches() { # FILE: thread id, name and switches so far
    local task name
    for task in /proc/"$shell"/task/*; do
      { read -r name < "$task/comm" &&
        echo "${task##*/} ${name// /_} $(awk '/^voluntary_ctxt_switches/ {print $2}' "$task/status")"; } 2> /dev/null || true
    done | sort > "$1"
  }
  lines() { wc -l < "$1"; }
  profiles() { grep -cE 'idle profile [0-9.]+s: loops=' "$OUT/noctalia.log" || true; }
  # The shell reports its idle profile on the first wake at least 10 s after the last report: ask until it does.
  new_profile() {
    local before
    before=$(profiles)
    for _ in {1..15}; do
      msg status > /dev/null
      poll_for 1 log_since "$OUT/noctalia.log" 0 'idle profile [0-9.]+s: loops=' "$((before + 1))" && return 0
    done
    fail "the shell wrote no idle profile"
  }

  msg status > "$OUT/status.json"
  result registered "$(jq '[.panelsBuilt | keys[] | select(startswith("growth-"))] | length' "$OUT/status.json")"
  [[ $(grep '^registered=' "$OUT/result") == "registered=$COUNT" ]] ||
    fail "the shell has $(grep '^registered=' "$OUT/result" | cut -d= -f2) growth panels, not $COUNT: is it built with -Dgrowth_test=true?"
  sleep "$REST_S"

  # The window stays inside one clock minute, so that no run counts the minute tick another one misses.
  local second
  while :; do
    second=$((10#$(date +%S)))
    if ((second < 1 || second > 37)); then
      sleep $(((61 - second) % 60))
      continue
    fi
    new_profile
    second=$((10#$(date +%S)))
    ((second >= 1 && second <= 37)) && break
  done
  sleep 0.5 # the request's own work
  local reports frames0
  reports=$(profiles)
  switches "$OUT/switches-before"
  frames0=$(lines "$OUT/frames.log")
  ((frames0 > 0)) || fail "the frame log is empty after start-up"
  sleep "$WINDOW_S"
  switches "$OUT/switches-after"
  # Only threads that live through the whole window; a pool thread that ends would take its count with it.
  result threads "$(wc -l < "$OUT/switches-after")"
  result switches "$(join "$OUT/switches-before" "$OUT/switches-after" | awk '{s += $5 - $3} END {print s + 0}')"
  result frames "$(($(lines "$OUT/frames.log") - frames0))"
  memory rest
  msg status > "$OUT/status.json"
  result built "$(jq '[.panelsBuilt | to_entries[] | select((.key | startswith("growth-")) and .value)] | length' "$OUT/status.json")"
  new_profile
  # Poll time-outs of the main loop, without the zero-length ones, scaled from the reports' span to the window.
  result timers "$(grep -E 'idle profile [0-9.]+s: loops=' "$OUT/noctalia.log" | tail -n +"$((reports + 1))" |
    awk -v window="$WINDOW_S" '
      match($0, /idle profile [0-9.]+s/) { seconds += substr($0, RSTART + 13, RLENGTH - 14) }
      match($0, /poll\(fd\/timeout\/immediate\)=[0-9]+\/[0-9]+\/[0-9]+/) {
        split(substr($0, RSTART, RLENGTH), part, "="); split(part[2], n, "/"); wakes += n[2] - n[3] }
      END { if (seconds <= 0) exit 1; printf "%.0f", wakes * window / seconds }')"
  result ready_ms "$(sed -nE 's/.*first frame at ([0-9]+) ms after process start.*/\1/p' "$OUT/noctalia.log" | head -n 1)"

  ((COUNT > 0)) || return 0
  drawn() { (($(grep -c 'panel "growth-0" open to first frame' "$OUT/noctalia.log" || true) > $1)); }
  opened() { [[ $(msg panel-state) == growth-0 ]]; }
  closed() {
    [[ $(msg panel-state) == none ]] && "$ANDROMEDA" layers --json |
      jq -e '[.. | objects | select(.namespace? == "andromeda-panel" and .mapped == true)] | length == 0' > /dev/null
  }
  open_close() {
    local before
    before=$(grep -c 'panel "growth-0" open to first frame' "$OUT/noctalia.log" || true)
    msg panel-open growth-0 > /dev/null
    wait_for "count $COUNT $KIND: growth-0 did not open" opened
    wait_for "count $COUNT $KIND: growth-0 did not draw" drawn "$before"
    [[ -n ${1:-} ]] && memory "$1"
    msg panel-close growth-0 > /dev/null
    wait_for "count $COUNT $KIND: growth-0 did not close" closed
  }
  open_close open
  result open_ms "$(sed -nE 's/.*panel "growth-0" open to first frame ([0-9.]+) ms.*/\1/p' "$OUT/noctalia.log" | head -n 1)"
  sleep "$REST_CLOSED_S"
  memory closed
  for ((i = 0; i < REOPENS; i++)); do open_close; done
  sleep "$REST_CLOSED_S"
  memory reopened
}

# One fresh session: COUNT KIND NAME.
if [[ ${1:-} == --session ]]; then
  export COUNT=$2 KIND=$3
  export OUT=$GROWTH_OUT/$4
  export ANDROMEDA_GROWTH_COUNT=$COUNT ANDROMEDA_GROWTH_KIND=$KIND ANDROMEDA_IDLE_PROFILE=1
  export ANDROMEDA_FRAME_LOG=$OUT/frames.log
  export NOCTALIA=$GROWTH_BUILD/andromeda-shell
  export WINDOW_S REST_S REST_CLOSED_S REOPENS
  rm -rf "$OUT"
  # shellcheck source=tests/e2e/lib.sh
  source "$ROOT/tests/e2e/lib.sh"
  mkdir -p "$OUT"
  boot_headless 1
  export -f session_body
  with_noctalia session_body
  exit 0
fi

dry_run=0 jobs=2 build=
while (($#)); do
  case $1 in
    --dry-run) dry_run=1 ;;
    --serial) jobs=1 ;;
    -*) echo "usage: tests/growth.sh [--dry-run] [--serial] <shell build dir>" >&2; exit 2 ;;
    *) [[ -z $build ]] || { echo "one build dir only" >&2; exit 2; }; build=$1 ;;
  esac
  shift
done
[[ -n $build ]] || { echo "usage: tests/growth.sh [--dry-run] [--serial] <shell build dir>" >&2; exit 2; }

missing=0
need() { # DESCRIPTION COMMAND...
  "${@:2}" > /dev/null 2>&1 || { echo "missing: $1" >&2; missing=1; }
}
for tool in jq awk grep sed dbus-daemon grim readlink; do need "$tool on PATH" command -v "$tool"; done
need "the shell build dir $build" test -d "$build"
build=$(cd "$build" 2> /dev/null && pwd -P || echo "$build")
# The compositor trusts only binaries under the repo, /usr/bin and the session's runtime dir.
need "a build dir under $ROOT (got $build)" test "${build#"$ROOT"/}" != "$build"
need "$build/andromeda-shell" test -x "$build/andromeda-shell"
need "a build dir configured with -Dgrowth_test=true" \
  jq -e '.[] | select(.name == "growth_test") | .value == true' "$build/meson-info/intro-buildoptions.json"
compositor=${ANDROMEDA:-$ROOT/compositor/build-debug/andromeda}
need "the compositor $compositor (set ANDROMEDA)" test -x "$compositor"
for file in tests/e2e/lib.sh tests/e2e/wait.sh tests/headless.sh tests/e2e/private-bus.conf tools/scope.sh; do
  need "$ROOT/$file" test -r "$ROOT/$file"
done
((missing == 0)) || exit 1
if ((dry_run)); then
  echo "dry run: tools and paths are in place"
  exit 0
fi

export GROWTH_BUILD=$build GROWTH_OUT=${OUT:-/var/tmp/agent/growth} ANDROMEDA=$compositor
mkdir -p "$GROWTH_OUT"
SECONDS=0
# name count kind; zero-1..3 give the spread.
sessions=("zero-1 0 empty" "zero-2 0 full" "zero-3 0 empty" "empty-10 10 empty" "empty-50 50 empty"
  "full-10 10 full" "full-50 50 full")
broken=0 running=0
declare -A name_of=()
reap() {
  local pid status=0
  wait -n -p pid || status=$?
  running=$((running - 1))
  ((status == 0)) && return 0
  echo "FAIL: session ${name_of[$pid]} ended with $status:" >&2
  tail -n 15 "$GROWTH_OUT/${name_of[$pid]}.log" >&2
  broken=1
}
for session in "${sessions[@]}"; do
  read -r name count kind <<< "$session"
  ((running < jobs)) || reap
  "$SELF" --session "$count" "$kind" "$name" > "$GROWTH_OUT/$name.log" 2>&1 &
  name_of[$!]=$name
  running=$((running + 1))
done
while ((running > 0)); do reap; done
((broken == 0)) || { echo "growth: a session did not finish after ${SECONDS} s; logs in $GROWTH_OUT" >&2; exit 1; }

value() { # NAME KEY
  local v
  v=$(sed -n "s/^$2=//p" "$GROWTH_OUT/$1/result")
  [[ -n $v ]] || { echo "FAIL: session $1 has no $2" >&2; exit 1; }
  echo "$v"
}
# KEY: sets median and spread (max - min) of the three runs of 0.
zero() {
  local sorted
  sorted=$(for run in 1 2 3; do value "zero-$run" "$1"; done | sort -n)
  median=$(sed -n 2p <<< "$sorted")
  spread=$(($(sed -n 3p <<< "$sorted") - $(sed -n 1p <<< "$sorted")))
  [[ $1 != *_private ]] || ((spread >= NOISE_BYTES)) || spread=$NOISE_BYTES
}
failed=0
check() { # COUNT KIND WHAT VALUE LIMIT
  if (($4 <= $5)); then
    echo "ok   count $1 $2: $3 $4 (limit $5)"
  else
    echo "FAIL count $1 $2: $3 $4, limit $5"
    failed=1
  fi
}

printf '%-9s %11s %11s %9s %7s %7s %8s %8s\n' session private pss switches timers frames ready_ms open_ms
for session in "${sessions[@]}"; do
  read -r name count kind <<< "$session"
  open_ms=-
  ((count == 0)) || open_ms=$(value "$name" open_ms)
  printf '%-9s %11s %11s %9s %7s %7s %8s %8s\n' "$name" "$(value "$name" rest_private)" "$(value "$name" rest_pss)" \
    "$(value "$name" switches)" "$(value "$name" timers)" "$(value "$name" frames)" "$(value "$name" ready_ms)" "$open_ms"
  check "$count" "$kind" "panels built at rest" "$(value "$name" built)" 0
done

for kind in empty full; do
  for metric in timers frames; do
    zero "$metric"
    check 50 "$kind" "$metric in ${WINDOW_S} s" "$(value "$kind-50" "$metric")" $((median + spread))
  done
  zero threads
  check 50 "$kind" "threads at rest" "$(value "$kind-50" threads)" $((median + spread))
  # Not judged: one read of the temperature sensor counts as 1 or 17, by the core it runs on.
  echo "info count 50 $kind: switches in ${WINDOW_S} s $(value "$kind-50" switches)"
  zero rest_private
  check 50 "$kind" "private bytes per closed feature" $((($(value "$kind-50" rest_private) - median) / 50)) \
    "$LIMIT_FEATURE_BYTES"
  for count in 10 50; do
    name=$kind-$count
    retained=$(($(value "$name" closed_private) - $(value "$name" rest_private)))
    # Any first open leaves shared one-time memory behind; what `full` keeps beyond `empty` is its own.
    if [[ $kind == full ]]; then
      plain=$(($(value "empty-$count" closed_private) - $(value "empty-$count" rest_private)))
      check "$count" "$kind" "private bytes kept after close, beyond an empty panel" $((retained - plain)) "$spread"
    fi
    echo "info count $count $kind: private bytes kept after close $retained"
    check "$count" "$kind" "private bytes climbed over $REOPENS more opens" \
      $(($(value "$name" reopened_private) - $(value "$name" closed_private))) "$spread"
    echo "info count $count $kind: private bytes while open $(($(value "$name" open_private) - $(value "$name" rest_private))) above rest"
  done
done
echo "growth: took ${SECONDS} s; results in $GROWTH_OUT"
exit "$failed"
