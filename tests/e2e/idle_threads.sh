#!/usr/bin/env bash
# Counts the shell's threads on an idle desktop (a headless Andromeda, a clock-only bar), 5 s after it answers IPC and
# again 40 s later, once on-demand workers have had time to exit. Named pools (disk I/O, render) grow and shrink on
# their own, so the check is on unnamed "andromeda-shell" threads: at most MAX_WORKERS, the main thread and the one
# sleeping pool thread librsvg starts with its first SVG. Without a GPU, Mesa draws on the processor and starts two
# pools with a thread per CPU, one of them unnamed; LP_NUM_THREADS=0 makes it draw on the thread that asks. Writes
# threads.txt (counts and per-name tally) to $OUT (default ./artifacts/idle-threads).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/idle-threads}
MAX_WORKERS=${MAX_WORKERS:-2}
source "$(dirname "$0")/lib.sh"
boot_headless 1

BEFORE_NOCTALIA='export LP_NUM_THREADS=0' with_noctalia '
  pid=$(pgrep -f "^$NOCTALIA\$" | head -1)
  count() { awk "/^Threads:/ {print \$2}" /proc/$pid/status; }
  sleep 5; early=$(count)
  sleep 40; late=$(count) # real time: past the 30 s idle exit of on-demand workers
  { echo "early=$early late=$late"; cat /proc/$pid/task/*/comm | sort | uniq -c | sort -rn; } > "$OUT/threads.txt"
'
cat "$OUT/threads.txt"
workers=$(awk '$2 == "andromeda-shell" {print $1}' "$OUT/threads.txt")
(( workers <= MAX_WORKERS )) || { echo "FAIL: $workers unnamed worker threads idle > $MAX_WORKERS"; exit 1; }
echo "PASS; artifacts: $OUT"
