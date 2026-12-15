#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/files-frame-metrics.sh"
OUT=$(mktemp -d)
log=$OUT/files.log
trap 'rm -f "$log" "$OUT/numbers.txt"; rmdir "$OUT"' EXIT
report() { echo "$1 = $2"; }

expect() {
  local result
  result=$(files_frame_metrics "$log" "${2:-0}" "${3:-sum}")
  [[ $result == "$1" ]] || { echo "expected [$1], got [$result]"; exit 1; }
}

reject() {
  local message
  if message=$(files_check_frames "scroll" "$log" 0 sum report); then
    echo "unexpected pass: $message"
    exit 1
  fi
  [[ $message == *"$1"* ]] || { echo "missing [$1] in [$message]"; exit 1; }
}

zero='[frame-stats] anim Files #1 frames 5 p99_cpu_ms 0.00 missed 0 discarded 0'
miss='anim Files#2 frames 8 p99_cpu_ms 1.25 missed 2 discarded 1'
unknown='anim Files#3 frames 0 p99_cpu_ms 3.50 missed n/a discarded 0 unavailable 4'
echo 'unrelated event' > "$log"
expect 'no-data n/a n/a'
reject 'no-data'
echo "$zero" >> "$log"
expect 'complete 0 0.00'
files_check_frames "browse" "$log" > /dev/null
echo "$miss" >> "$log"
echo "$miss" >> "$log"
expect 'complete 4 1.25'
expect 'complete 2 1.25' 0 max
reject 'scroll missed frames = 4'
files_check_frames "scroll" "$log" 0 max report warn | grep -q "WARN:"
echo "$unknown" >> "$log"
expect 'unknown n/a 3.50' 4
expect 'partial 4 3.50'
reject 'known lower bound 4'
grep -q 'n/a (partial; known lower bound 4' "$OUT/numbers.txt"
if files_check_frames "scroll" "$log" 0 max report warn > /dev/null; then
  echo "partial coverage passed in debug mode"
  exit 1
fi
reject 'scroll p99 CPU per frame = 3.50'
printf '%s\n' "$unknown" "$zero" > "$log"
expect 'partial 0 3.50'
reject 'partial'
expect 'complete 0 0.00' 1
echo "$unknown" > "$log"
reject 'unknown'
echo 'anim Files#1 frames 3 p99_cpu_ms 1.25 missed n/a discarded 0 unknown_pairs 1 known_missed 2' > "$log"
expect 'partial 2 1.25'
reject 'known lower bound 2'
echo "$zero unknown_pairs 1" > "$log"
reject 'partial'
echo "$zero" > "$log"
echo 'incomplete Files#4 swap_attempts 4 pending 1 missed n/a' >> "$log"
reject 'partial'
echo 'anim Files#5 frames 2 p99_cpu_ms n/a missed 0 discarded 0' > "$log"
expect 'complete 0 n/a'
reject 'CPU timing unavailable'
echo 'anim Files#6 frames 3 p99_cpu_ms 4.00 missed 2x discarded 0' > "$log"
expect 'unknown n/a 4.00'
echo 'anim Files#7 frames 0 p99_cpu_ms 0.00 missed 0 discarded 0' > "$log"
expect 'unknown n/a 0.00'
untimed='anim Files#8 frames 6 p99_cpu_ms 2.00 missed n/a discarded 0 unavailable 0 missing_output 0 unknown_pairs 0 untimed_pairs 5 known_missed 0'
echo "$untimed" > "$log"
expect 'untimed 0 2.00'
files_check_frames "browse" "$log" | grep -q 'n/a (untimed; discarded 0'
echo "${untimed/known_missed 0/known_missed 1}" > "$log"
expect 'untimed 1 2.00'
reject 'untimed; discarded 1'
files_check_frames "scroll" "$log" 0 max report warn | grep -q "WARN:"
printf '%s\n' "$untimed" "$unknown" > "$log"
expect 'partial 0 3.50'
echo "${untimed/unknown_pairs 0/unknown_pairs 1}" > "$log"
expect 'partial 0 2.00'
echo 'Files frame metrics: ok'
