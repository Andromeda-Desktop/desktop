#!/usr/bin/env bash
# Synthetic counters/logs only. No display, GPU, root access or active session.
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/glass-metrics.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
expect() {
  [[ $1 == "$2" ]] || { echo "expected [$1], got [$2]" >&2; exit 1; }
}

RAPL=$tmp/energy_uj
expect n/a "$(glass_energy)"
for bad in '' -1 "0 1" '1.5' 'NaN' $'1\n2'; do
  echo "$bad" > "$RAPL"
  expect n/a "$(glass_energy)"
done
echo 0 > "$RAPL"
expect 0 "$(glass_energy)"
expect n/a "$(glass_energy false)"
expect 0.00 "$(glass_watts 0 0 1 2000000001)"
expect 1.50 "$(glass_watts 0 3000000 1 2000000001)"
expect n/a "$(glass_watts n/a 2000000 1 2000000001)"
expect n/a "$(glass_watts 42 n/a 1 2000000001)"
expect n/a "$(glass_watts 99 1 1 2000000001)"
expect n/a "$(glass_watts 0 1 1 1)"

cat > "$tmp/frames" <<'FRAMES'
10 out 1 3000000 1 2000 0 0 0 0 0 500000 2000000
11 out 1 -1 1 2000 0 0 0 0 0 -1 0
12 out 1 4000000 1 2000 0 0 0 0 0 500000 -1
13 out 1 bad
14 out 1 1000000 1 1000 0 0 0 0 0 500000 1
FRAMES
expect "4 3.000 3.000 4.000 0.500 0.500 0.000 0.000 2.000 n/a 2 2 2" "$(glass_frames "$tmp/frames" 10 14)"
expect "1 n/a n/a n/a n/a n/a n/a n/a n/a n/a 0 0 0" "$(glass_frames "$tmp/frames" 13 14)"
expect "0 n/a n/a n/a n/a n/a n/a n/a n/a n/a 0 0 0" "$(glass_frames "$tmp/frames" 1 10)"

echo 'idle 0 1 1 2.00' > "$tmp/off"
echo 'idle 0 1 1 n/a' > "$tmp/on"
expect 'power comparison: idle tinted vs off: n/a (off=2.00, tinted=n/a)' "$(glass_compare_power tinted "$tmp/off" "$tmp/on")"
echo 'idle 0 1 1 3.00' > "$tmp/on"
expect 'power warning: idle tinted 3.00 W vs off 2.00 W (+50 %)' "$(glass_compare_power tinted "$tmp/off" "$tmp/on")"
echo 'idle 0 1 1 0.00' > "$tmp/off"
expect 'power comparison: idle tinted vs off: n/a (off=0.00, tinted=3.00)' "$(glass_compare_power tinted "$tmp/off" "$tmp/on")"
# Shuffled builds, two interleaved outputs: pooled gaps are all <=25 ms.
# Present timestamps are zero for VRR (or absent on older logs).
cat > "$tmp/gaps" <<'FRAMES'
40000000 A 1 2 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 7 42
20000000 B 1 2
0 A 1 2
45000000 B 1 2
70000000 A 1 2
100000000 A 1 2
bad A 1 2
FRAMES
expect '2 n/a' "$(glass_build_gaps "$tmp/gaps" 0 0 100000000 100000000)"
expect '0 2' "$(glass_build_gaps "$tmp/gaps" 0 20000000 70000000 100000000)"
expect 'n/a n/a' "$(glass_build_gaps "$tmp/gaps" 0 0 40000000 40000000)"
echo "glass metrics: ok"
