#!/usr/bin/env bash
# The shell's report-save, which Super+Alt+B runs, writes one text file and opens it. Fails when the file:
#   - is not written or not opened,
#   - lacks a crash report of the last hour, with its modules, or the log of the shell, also from under its old name, or
#   - names a file of the user that an older version wrote into the crash report.
# The file is $OUT/report.txt (default ./artifacts/report-save).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/report-save}
source "$(dirname "$0")/lib.sh"
unset ANDROMEDA_LOG_PRIVATE # as on a user's PC
rm -rf "$OUT"; mkdir -p "$OUT/bin"
ln -s "$ANDROMEDA" "$OUT/bin/andromeda"
printf '#!/bin/sh\necho "$1" >> "%s/opened"\n' "$OUT" > "$OUT/bin/xdg-open"
chmod +x "$OUT/bin/xdg-open"
export PATH="$OUT/bin:$PATH"
boot_headless 1

CRASHES=$RUNTIME/home/.local/state/andromeda/crashes
mkdir -p "$CRASHES"
cat > "$CRASHES/andromeda-player-$(date -u +%Y%m%dT%H%M%SZ)-4242.txt" << REPORT
component: andromeda-player
version: 2026.12.1
pid: 4242
signal: SIGSEGV (11)
fault_address: 0x0
time: $(date -u +%Y-%m-%dT%H:%M:%SZ)
backtrace:
#0 0x55d0 /usr/bin/andromeda-player+0x1234
modules:
/usr/bin/andromeda-player 5d046dfee907094a64197cd83d1e638a0c3a77d0
log:
10:00:00.000 I [player] play /home/asha/Tax video.mkv from 0.0 s
REPORT
SHELL_LOGS=$RUNTIME/home/.cache/andromeda/shell
mkdir -p "$SHELL_LOGS"
echo "$(date '+%Y-%m-%d %H:%M:%S').000 [INF] [app] a line from before the update" > "$SHELL_LOGS/noctalia.log"

with_noctalia '
  opened() { [[ -s "$OUT/opened" ]]; }
  settle_shell
  "$NOCTALIA" msg report-save > /dev/null
  wait_for "report-save opened no report" opened
'
file=$(head -n 1 "$OUT/opened")
cp "$file" "$OUT/report.txt"
fail() { echo "FAIL: $*" >&2; exit 1; }
[[ $file == "$RUNTIME/home/.local/state/andromeda/crash-reports/"*.txt ]] || fail "opened $file"
for text in "== Summary ==" "--- andromeda-player-" "/usr/bin/andromeda-player 5d046dfee907094a64197cd83d1e638a0c3a77d0"; do
  grep -qF -- "$text" "$OUT/report.txt" || fail "the report lacks '$text'"
done
awk '$0 == "== Log shell/shell.log ==" {inside = 1; next} /^== / {inside = 0} inside' "$OUT/report.txt" > "$OUT/shell-log.txt"
grep "^20" "$OUT/shell-log.txt" | grep -qv "before the update" || fail "the report has no lines of the shell's log"
grep -q "a line from before the update" "$OUT/shell-log.txt" || fail "the log from before the update is lost"
[[ ! -e $SHELL_LOGS/noctalia.log ]] || fail "the log keeps its old name"
! grep -n "Tax" "$OUT/report.txt" || fail "the report names the user's file"
echo PASS
