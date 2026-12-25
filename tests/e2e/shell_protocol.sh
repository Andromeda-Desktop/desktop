#!/usr/bin/env bash
# dsk_shell_v1 end to end: a compositor `shell:` action opens a shell panel without starting a process, Caps Lock
# set as compositor lock state (harness command) reaches the shell over dsk_shell_v1, and the idle shell's wakeups are counted
# with the lock-keys OSD enabled (it polled LEDs every 200 ms before). Writes result.txt to $OUT (default
# ./artifacts/shell-protocol).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/shell-protocol}
source "$(dirname "$0")/lib.sh"
boot_headless 1

with_noctalia '
  layer_present() { "$ANDROMEDA" layers | grep -q "$1"; }
  "$ANDROMEDA" msg "shell:panel-open launcher" > /dev/null
  WAIT_S=5 wait_for "shell action did not open the launcher panel" layer_present andromeda-panel
  "$NOCTALIA" msg panel-close > /dev/null

  pid=$(pgrep -f "^$NOCTALIA\$" | head -1)
  # The stats pill draws once a second. A test has no graphics card, so each of its frames wakes the software renderer'"'"'s
  # threads (llvmpipe) some ten times: they are left out, they do not exist on a computer with a card.
  wakeups() { cat /proc/"$pid"/task/*/status | awk "/^Name:/ {n = \$2} /^voluntary_ctxt_switches/ && n !~ /^llvmpipe/ {s += \$2} END {print s}"; }
  # Startup work ends with the panel prewarm, which waits for the launcher to close, and the launcher text warm-up, which starts 3 s after startup.
  WAIT_S=15 wait_for "the panel prewarm did not finish" grep -q "panel prewarm done" "$OUT/noctalia.log"
  WAIT_S=20 wait_for "the launcher text warm-up did not finish" grep -q "text warm-up done" "$OUT/noctalia.log"
  before=$(wakeups)
  sleep 5 # real time: idle measurement window
  idle=$(( ($(wakeups) - before) / 5 ))
  echo "idle shell wakeups/s: $idle" | tee "$OUT/result.txt"
  ((idle <= 10)) || { echo "FAIL: idle shell woke $idle times per second"; exit 1; }

  # Lock state comes from physical keyboards only, and headless has none: the harness command sets it.
  # The OSD shows in the center island (andromeda-osd is only the fallback for outputs without one).
  grim -g "440,0 400x64" "$OUT/island-before.png"
  "$ANDROMEDA" lock-keys-test caps > /dev/null
  shown=0
  island_changed() { grim -g "440,0 400x64" "$OUT/island-caps.png"; ! cmp -s "$OUT/island-before.png" "$OUT/island-caps.png"; }
  poll_for 5 island_changed && shown=1
  ((shown)) || layer_present andromeda-osd || { echo "FAIL: Caps Lock did not reach the shell"; exit 1; }
'
echo "PASS; artifacts: $OUT"
