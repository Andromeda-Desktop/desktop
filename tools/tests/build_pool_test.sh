#!/usr/bin/env bash
# Two builds share one pool of jobs, sized from the machine; a killed build does not keep its share; short memory holds
# jobs back until there is room again.
set -euo pipefail
build=$(cd "$(dirname "$0")/.." && pwd)/build.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
project() { # <dir> <jobs>
  mkdir "$1"
  {
    printf 'rule j\n  command = echo 1 >> %s/log; sleep 0.3; echo -1 >> %s/log; touch $out\n' "$PWD" "$PWD"
    for ((i = 0; i < $2; i++)); do echo "build o$i: j"; done
  } > "$1/build.ninja"
}
most() { awk '{ n += $1; if (n > m) m = n } END { print m + 0 }' log; }
machine() { # <cores> <total MB> <available MB>
  export DESKTOP_BUILD_MEMINFO=$PWD/mem DESKTOP_BUILD_CORES=$1
  printf 'MemTotal: %d kB\nMemAvailable: %d kB\n' $(($2 * 1024)) $(($3 * 1024)) > mem.new
  mv mem.new mem
}
run() { DESKTOP_BUILD_POOL=$PWD/pool "$build" ninja -C "$1" > "$1.out" 2>&1; }
held() { # <jobs>: waits until the pool holds this many back
  for ((i = 0; i < 200; i++)); do
    [[ $(cat pool.held 2> /dev/null) != "$1" ]] || return 0
    sleep 0.1
  done
  echo "FAIL: $(cat pool.held) jobs are held, not $1"
  return 1
}

shared() {
  machine 16 32000 20000
  project a 60; project b 60
  run a & run b & wait
  got=$(most)
  ((got >= 11 && got <= 13)) || { echo "FAIL: two builds ran $got jobs at once"; return 1; }
}

killed() {
  machine 16 32000 20000
  project c 200
  run c & sleep 0.6
  kill -9 $(cat pool.users)
  wait || true
  sleep 0.5
  project d 36
  : > log
  run d
  got=$(most)
  ((got == 12)) || { echo "FAIL: after a killed build only $got jobs run at once"; return 1; }
}

sized() { # <cores> <total MB> <jobs>
  machine "$1" "$2" "$(($2 / 2))"
  project a 30
  run a
  got=$(most)
  ((got == $3)) || { echo "FAIL: $1 cores and $2 MB run $got jobs at once, not $3"; return 1; }
}

env_sized() { # <MB of the largest file> <sized arg...>
  export DESKTOP_BUILD_FILE_MB=$1
  sized "${@:2}"
}

slice() { # <MB the builds use>
  echo "anon $(($1 * 1048576))" > stat.new
  mv stat.new memory.stat
}
short() { # <function that takes the room away> <number of its arguments> <arg...>
  machine 8 32000 20000
  export DESKTOP_BUILD_CGROUP=$PWD
  echo $((16000 * 1048576)) > memory.high
  slice 2000
  project e 260
  run e & running=$!
  sleep 0.5
  "$1" "${@:3:$2}"
  held 5
  sleep 0.5
  from=$(wc -l < log)
  sleep 1.5
  got=$(tail -n "+$((from + 1))" log | grep -c '^1$')
  ((got >= 1 && got <= 6)) || { echo "FAIL: with short memory $got jobs started in 1.5 s, not the 5 of one at a time"; return 1; }
  machine 8 32000 20000
  slice 2000
  held 0
  sleep 0.5
  got=$(awk '{ n += $1 } END { print n }' log)
  ((got >= 5)) || { echo "FAIL: with memory again only $got jobs run"; return 1; }
  wait "$running"
}

parts=()
part() { # <name> <function> [arg...]
  mkdir "$work/$1"
  (cd "$work/$1" && "${@:2}") &
  parts+=($!)
}
part shared shared
part killed killed
part small sized 4 8000 2
part middle sized 16 16000 6
part little_memory sized 16 8000 2
part little_memory_clang env_sized 1000 16 8000 4
part least sized 2 2000 1
part short_memory short machine 3 8 32000 1000
part near_the_limit short slice 1 15500
failed=0
for p in "${parts[@]}"; do wait "$p" || failed=1; done
((failed == 0)) || exit 1
echo "PASS: the pool fits the machine and its free memory"
