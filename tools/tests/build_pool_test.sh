#!/usr/bin/env bash
# Two builds share one pool of 12 jobs, and a killed build does not keep its share.
set -euo pipefail
build=$(cd "$(dirname "$0")/.." && pwd)/build.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
project() { # <dir> <jobs>
  mkdir "$1"
  {
    printf 'rule j\n  command = echo 1 >> %s/log; sleep 0.3; echo -1 >> %s/log; touch $out\n' "$work" "$work"
    for ((i = 0; i < $2; i++)); do echo "build o$i: j"; done
  } > "$1/build.ninja"
}
most() { awk '{ n += $1; if (n > m) m = n } END { print m + 0 }' log; }
run() { DESKTOP_BUILD_POOL=$work/pool "$build" ninja -C "$1" > "$1.out" 2>&1; }

project a 60; project b 60
run a & run b & wait
got=$(most)
((got >= 11 && got <= 13)) || { echo "FAIL: two builds ran $got jobs at once"; exit 1; }

project c 200
: > log
run c & sleep 0.6
kill -9 $(cat pool.users)
wait || true
sleep 0.5
project d 36
: > log
run d
got=$(most)
((got == 12)) || { echo "FAIL: after a killed build only $got jobs run at once"; exit 1; }
echo "PASS: one pool of 12 jobs"
