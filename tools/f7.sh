#!/usr/bin/env bash
# Usage: tools/f7.sh [ninja targets...]   (no targets = everything)
# One shared build/ for every session. Each caller queues its targets, then waits for the lock. The caller that
# gets the lock builds the targets of every queued caller in one ninja run; a caller whose request is older than the
# start of a passed build that covers its targets exits 0 at once, because that build already compiled its edits.
# Prints a line every 60 s while it waits, so stall watchdogs do not stop it. Exit = ninja's exit code.
set -uo pipefail
cd "$(dirname "$0")/.."
# A linked worktree has its own build/, so its queue, lock and last-ok record stay apart from the main tree's.
wt=
[ "$(git rev-parse --absolute-git-dir)" = "$(git rev-parse --path-format=absolute --git-common-dir)" ] || wt=-$(basename "$(git rev-parse --absolute-git-dir)")
# Another user's files in /tmp cannot be written (a build as root, then tests as a user).
[ ! -e "/tmp/f7-build$wt" ] || [ -O "/tmp/f7-build$wt" ] || wt+=-$UID
state=${F7_STATE:-/tmp/f7-build$wt}
mkdir -p "$state"
# The bash-guard hook reads this file and blocks any other ninja in this dir; wait for setup so build/ stays empty.
[ ! -f build/build.ninja ] || echo 'tools/f7.sh [targets] (from the repo root)' >build/.shared-build
lock=${F7_LOCK:-/tmp/build-f7$wt.lock}
targets=${*:-all}
mine=$(tr ' ' '\n' <<<"$targets" | sort -u | xargs)
requested=$(date +%s.%N)
echo "$targets" >>"$state/queue"

# covered <start> <built targets>: the passed build started after this request and built all of its targets.
covered() {
  [ -f "$state/last-ok" ] || return 1
  read -r start built <"$state/last-ok"
  awk -v s="$start" -v r="$requested" 'BEGIN { exit !(s > r) }' || return 1
  [ "$built" = all ] && return 0
  for t in $targets; do case " $built " in *" $t "*) ;; *) return 1 ;; esac; done
}

exec 9>"$lock" || { echo "f7: cannot open $lock" >&2; exit 1; }
until flock -w 60 9; do
  echo "f7: waiting for the build lock ($(date +%T))"
done
if covered; then
  echo "f7: a build that started after this request passed and covers [$targets]; nothing to do"
  exit 0
fi
# Take every queued request; "all" wins over target lists.
mv "$state/queue" "$state/queue.taken" 2>/dev/null || true
if grep -qx all "$state/queue.taken" 2>/dev/null; then
  union=all
else
  union=$(tr ' ' '\n' <"$state/queue.taken" 2>/dev/null | sort -u | xargs)
  union=${union:-$targets}
fi
rm -f "$state/queue.taken"
# An object with an empty deps record (a cut .ninja_deps) never rebuilds on a header change, and a stale struct
# layout crashes the shell at start. Delete such objects so this build compiles them again with their deps.
# `ninja -t deps` opens .ninja_deps and may recompact it: it runs under tools/build.sh's dir lock, or a running build's
# appends land in a rewritten log and corrupt it (every later build then recompiles everything).
dirlock=/tmp/desktop-build-dir.$(printf '%s' "$(realpath -m build)" | md5sum | cut -c1-16).lock
if [ -n "${DESKTOP_BUILD_DIR_HELD:-}" ]; then
  scan_deps() { ninja -C build -t deps; }
else
  scan_deps() { flock -w 600 --close "$dirlock" ninja -C build -t deps; }
fi
stale=$(scan_deps 2>/dev/null | awk '/#deps 0,/ { sub(/:$/, "", $1); print $1 }' || true)
for obj in $stale; do rm -f "build/$obj"; done
[ -z "$stale" ] || echo "f7: rebuilding $(wc -w <<<"$stale") object(s) with no deps record"
start=$(date +%s.%N)
echo "f7: building [$union] (log $state/last.log)"
# tools/build.sh queues this build behind any other heavy build on the machine.
if [ "$union" = all ]; then
  cmd=(tools/build.sh ninja ${F7_JOBS:+-j$F7_JOBS} -C build)
else
  read -r -a union_args <<<"$union"
  cmd=(tools/build.sh ninja ${F7_JOBS:+-j$F7_JOBS} -C build "${union_args[@]}")
fi
if [ "$union" = "$mine" ]; then
  "${cmd[@]}" 2>&1 | tee "$state/last.log"
  rc=${PIPESTATUS[0]}
  [ "$rc" -ne 0 ] || echo "$start $union" >"$state/last-ok"
  exit "$rc"
fi
"${cmd[@]}" -k0 >"$state/last.log" 2>&1
rc=$?
if [ "$rc" -eq 0 ]; then
  cat "$state/last.log"
  echo "$start $union" >"$state/last-ok"
  exit 0
fi
# A merged run can fail on another caller's target; re-run only this caller's targets.
retry_start=$(date +%s.%N)
read -r -a mine_args <<<"$mine"
tools/build.sh ninja ${F7_JOBS:+-j$F7_JOBS} -C build "${mine_args[@]}" 2>&1 | tee "$state/last.log"
rc=${PIPESTATUS[0]}
[ "$rc" -ne 0 ] || echo "$retry_start $mine" >"$state/last-ok"
exit "$rc"
