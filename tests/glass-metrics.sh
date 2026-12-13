#!/usr/bin/env bash
# Shared by the glass reports. RAPL is package energy, not whole-machine draw.
glass_energy() {
  local value
  if value=$("$@" cat "$RAPL" 2>/dev/null) && [[ $value =~ ^[0-9]+$ ]]; then
    echo "$value"
  else
    echo n/a
  fi
}

# Start/end microjoules and monotonic nanoseconds. Two samples cannot distinguish
# a rollover from a reset. Keep equal valid counters distinct from failed reads.
glass_watts() {
  awk -v a="$1" -v b="$2" -v start="$3" -v end="$4" 'BEGIN {
    if (a !~ /^[0-9]+$/ || b !~ /^[0-9]+$/ || start !~ /^[0-9]+$/ || end !~ /^[0-9]+$/ ||
        b + 0 < a + 0 || end + 0 <= start + 0) print "n/a"
    else printf "%.2f\n", (b - a) * 1000 / (end - start)
  }'
}

# Count frames independently of available timers. Columns 4 (submit through GPU
# completion), 12 (record), and 13 (GPU execution) can fail independently.
# Keep the reports' existing floor-rank convention; the last three columns are
# valid sample counts, each out of the full frame count, not additional frames.
glass_frames() {
  python3 - "$@" <<'PY'
import sys

path, start, end = sys.argv[1:]
start, end = int(start), int(end)
if end <= start:
    sys.exit("invalid frame interval")
frames = 0
submit, record, execution, blur = [], [], [], []
with open(path, "rb") as log:
    for line in log:
        row = line.split()
        if not row or not row[0].isdigit() or not start <= int(row[0]) < end:
            continue
        frames += 1
        for col, values in ((4, submit), (12, record), (13, execution), (6, blur)):
            if len(row) >= col and row[col - 1].isdigit():
                values.append(int(row[col - 1]))


def stats(values):
    if not values:
        return ("n/a",) * 3
    values.sort()
    return tuple(f"{values[max(1, len(values) * rank // 100) - 1] / 1e6:.3f}"
                 for rank in (50, 99, 100))


print(frames, *stats(submit), *stats(record)[:2], *stats(execution),
      f"{sum(blur) / frames / 1000:.0f}" if frames and len(blur) == frames else "n/a",
      len(submit), len(record), len(execution))
PY
}

# Same-build glass-on vs glass-off, not a comparison across builds. A zero
# reference is a valid reading but has no percentage change.
glass_compare_power() {
  awk -v m="$1" '
    FILENAME == ARGV[1] {w[$1] = $5; next}
    w[$1] !~ /^[0-9]+[.][0-9]+$/ || $5 !~ /^[0-9]+[.][0-9]+$/ || w[$1] == 0 {
      printf "power comparison: %s %s vs off: n/a (off=%s, %s=%s)\n", $1, m, w[$1], m, $5
      next
    }
    $5 > w[$1] * 1.10 {
      printf "power warning: %s %s %.2f W vs off %.2f W (+%.0f %%)\n", $1, m, $5, w[$1], ($5 / w[$1] - 1) * 100
    }' "$2" "$3"
}

# Fixed duration, not a refresh-rate estimate. The frame log is asynchronous,
# and field 1 timestamps a build, not a presentation. Group by output before
# sorting to avoid hiding a gap on one monitor behind builds on another.
glass_build_gaps() {
  python3 - "$@" <<'PY'
import sys

path, *bounds = sys.argv[1:]
start, a, b, end = map(int, bounds)
outputs = {}
with open(path, "rb") as log:
    for line in log:
        row = line.split(None, 2)
        if len(row) >= 2 and row[0].isdigit() and start <= (t := int(row[0])) < end:
            outputs.setdefault(row[1], []).append(t)

steady = setup = None
for times in outputs.values():
    times.sort()
    for left, right in zip(times, times[1:]):
        gap = right - left > 25_000_000
        if a <= left and right < b:
            steady = (steady or 0) + gap
        else:
            setup = (setup or 0) + gap
print(*(n if n is not None else "n/a" for n in (steady, setup)))
PY
}
