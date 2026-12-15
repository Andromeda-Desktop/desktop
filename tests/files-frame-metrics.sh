#!/usr/bin/env bash
# Read DESK_FRAME_STATS after a log mark. The legacy missed count includes estimates, not hardware deadlines.
files_frame_metrics() {
  python3 - "$1" "${2:-0}" "${3:-sum}" <<'PY'
import re
import sys

path, mark, reducer = sys.argv[1:]
start = int(mark)
values, cpu = [], []
unknown = untimed = False
with open(path, errors="replace") as log:
    for line_number, line in enumerate(log, 1):
        if line_number <= start:
            continue
        if re.search(r"\bincomplete .* swap_attempts .* pending ", line):
            unknown = True
            continue
        match = re.search(r"\banim .* (frames .*)", line)
        if not match:
            continue
        fields = match[1].split()
        row = dict(zip(fields[::2], fields[1::2]))
        timing = row.get("p99_cpu_ms", "")
        if re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", timing):
            cpu.append(timing)
        missed = row.get("missed", "")
        frames = row.get("frames", "")
        incomplete = any(row.get(k, "0") != "0" for k in ("missing_output", "unknown_pairs", "unavailable"))
        if not frames.isdecimal() or (int(frames) < 2 and missed == "0"):
            unknown = True
            continue
        if not missed.isdecimal() or incomplete:
            if not incomplete and row.get("untimed_pairs", "0") != "0":
                untimed = True
            else:
                unknown = True
            missed = row.get("known_missed", missed)
        if missed.isdecimal():
            values.append(int(missed))

if values:
    status = "partial" if unknown else "untimed" if untimed else "complete"
    print(status, (max if reducer == "max" else sum)(values), end=" ")
else:
    print("unknown" if unknown else "no-data", "n/a", end=" ")
print(max(cpu, key=float, default="n/a"))
PY
}

# Only the two benchmarks supply report(), for their numeric budgets in numbers.txt.
files_check_frames() { # label log [mark] [sum|max] [report|log] [warn]
  local row status known cpu
  row=$(files_frame_metrics "$2" "${3:-0}" "${4:-sum}") || return 1
  read -r status known cpu <<< "$row" || return 1
  if [[ ${5:-} == report && $cpu != n/a ]]; then
    report "$1 p99 CPU per frame" "$cpu" 16.7 ms
  fi
  if [[ $status == untimed ]]; then
    # The compositor sent no refresh or sequence (headless, VRR): only discarded frames are known misses.
    local message="$1 missed frames n/a (untimed; discarded $known, CPU p99 $cpu ms)"
    echo "$message"
    if [[ ${5:-} == report ]]; then echo "$message" >> "$OUT/numbers.txt"; fi
    if [[ $known != 0 && ${6:-} == warn ]]; then
      echo "WARN: $1 discarded frames (debug build)"
      return 0
    fi
    [[ $known == 0 ]]
    return
  fi
  if [[ $status != complete ]]; then
    local message="$1 missed frames n/a ($status; known lower bound $known, CPU p99 $cpu ms)"
    echo "$message"
    if [[ ${5:-} == report ]]; then echo "$message" >> "$OUT/numbers.txt"; fi
    return 1
  fi
  if [[ ${5:-} == report ]]; then
    report "$1 missed frames" "$known" 0 ""
    if [[ $cpu == n/a ]]; then
      echo "$1 CPU timing unavailable"
      return 1
    fi
  else
    echo "$1 missed frames $known"
  fi
  if [[ $known != 0 && ${6:-} == warn ]]; then
    echo "WARN: $1 missed frames (debug build)"
    return 0
  fi
  [[ $known == 0 ]]
}
