#!/usr/bin/env bash
# Usage: tools/build.sh <command...>   e.g. tools/build.sh just build, tools/build.sh ninja -C build
# Runs heavy builds and tests machine-wide in two slots on three quarters of the cores (the rest stays free for the
# desktop and the sessions), each in its own memory-capped systemd scope, so systemd-oomd kills a build under memory
# pressure, not the terminal hosting the sessions. Builds run at normal priority (user, 2026-12-11: idle priority let any
# busy program stall them). Both slots take their jobs from one pool and their memory from one limit, so a build uses
# what the other leaves: ninja, cargo and make read the pool from MAKEFLAGS. A caller's own -j wins and stays outside
# the pool. The pool has a job per core, fewer when the memory is too small for that many, and lends fewer while
# available memory is short (keep_pool).
# A build of a few files does not wait for a slot: while both are taken it runs beside them, one at a time, with two jobs
# of its own on the same cores and under the same memory limit (is_small).
# Sessions share build dirs: a `-C <dir>` command also holds a lock on that dir, so two ninjas never run in one dir, and
# a caller whose identical command was run and passed after it asked exits 0 at once (that run covered its request).
# --close keeps the locks off child processes, so an orphaned test helper cannot hold them.
# A nested call (tools/f7.sh inside this script) runs at once: the outer call holds the locks.
set -uo pipefail
# Ubuntu keeps the Rust of debian/control (cargo-1.97, rustc-1.97) outside PATH.
command -v cargo > /dev/null || PATH=/usr/lib/rust-1.97/bin:$PATH
meminfo=${DESKTOP_BUILD_MEMINFO:-/proc/meminfo}
mem_mb() { awk -v name="$1:" '$1 == name { print int($2 / 1024) }' "$meminfo"; }
# The largest files take 2 GB to compile with GCC and 1 GB with clang, the others less than job_mb. A build can start with
# the largest, and what runs together must fit below the limit: past it none of them gets on, so none ends and gives its
# memory back.
file_mb=${DESKTOP_BUILD_FILE_MB:-2000}
job_mb=900
total_mb=$(mem_mb MemTotal)
cgroup=${DESKTOP_BUILD_CGROUP:-/sys/fs/cgroup$(sed -n 's|^0::\(.*/desktop-build\.slice\)/.*|\1|p' /proc/self/cgroup)}
cores=${DESKTOP_BUILD_CORES:-$(nproc)}
cores=$((cores - cores / 4))
high_mb=$((total_mb / 2))
if ((high_mb < 2 * file_mb)); then
  jobs=$((high_mb / file_mb))
else
  jobs=$((2 + (high_mb - 2 * file_mb) / job_mb))
fi
((jobs <= cores)) || jobs=$cores
((jobs >= 1)) || jobs=1
# room_mb: the memory left for more jobs. The machine keeps an eighth of its own, and the builds one job's worth below
# the limit of their slice: past it the kernel slows every compiler down.
room_mb() {
  local room high used
  room=$(($(mem_mb MemAvailable) - total_mb / 8))
  high=$(cat "$cgroup/memory.high" 2> /dev/null)
  if [[ $high == [0-9]* ]]; then
    used=$(awk '$1 == "anon" { print int($2 / 1048576) }' "$cgroup/memory.stat")
    high=$((high / 1048576 - used - job_mb))
    ((high >= room)) || room=$high
  fi
  echo "$room"
}
# at_work: the processes of the pool's builds that have no children, each thread of a rustc for itself. A job in use has
# one or more of them, so there are never more jobs in use than this.
at_work() {
  ps -e -o pid=,ppid=,nlwp=,comm= | awk -v users="$(tr '\n' ' ' < "$pool.users")" -v keepers="$(tr '\n' ' ' < "$pool.keepers")" '
    BEGIN { split(users, u, " "); for (i in u) ours[u[i]] = 1; split(keepers, k, " "); for (i in k) keeper[k[i]] = 1 }
    { parent[$1] = $2; threads[$1] = $4 == "rustc" ? $3 : 1; if (!($1 in keeper)) child[$2] = 1 }
    END {
      for (p in parent) {
        if (p in child || p in ours) continue
        for (q = p; q in parent && !(q in ours) && !(q in keeper); q = parent[q]) {}
        if (q in ours) n += threads[p]
      }
      print n + 0
    }'
}
# find_lost: a build that was killed took its jobs along. Jobs that are neither free, held nor at work in three looks
# are lost: new ones take their place. Needs the lock of the pool, and sets seen and lost for the next look.
find_lost() {
  local size free=0 missing
  size=$(cat "$pool.size" 2> /dev/null) || return 0
  while read -r -N 1 -t 0.01 -u 8 _; do ((++free)); done
  ((free == 0)) || printf '%*s' "$free" '' | tr ' ' + >&8
  missing=$((size - free - $(cat "$pool.held") - $(at_work)))
  if ((missing <= 0)); then
    seen=0
    return
  fi
  ((seen > 0 && lost < missing)) || lost=$missing
  ((++seen < 3)) && return
  printf '%*s' "$lost" '' | tr ' ' + >&8
  seen=0
}
# keep_pool BUILD: while BUILD lives and there is no room, holds back every job that ends, and gives one back a second
# once there is room for it again. Jobs that run go on.
# One build does it for all. What it holds stands in $pool.held, so the next one goes on from there, and every build
# keeps the one job that needs no pool.
keep_pool() {
  local build=$1 room held taken until seen=0 lost=0 pass=0
  echo "$BASHPID" >> "$pool.keepers"
  exec 9> "$pool.keeper" 8<> "$pool"
  until flock -w 1 9; do kill -0 "$build" 2> /dev/null || return 0; done
  while kill -0 "$build" 2> /dev/null; do
    room=$(room_mb)
    taken=0
    if ((room < 0)); then
      # Nothing else between two reads: ninja waits for the same jobs.
      until=$((${EPOCHREALTIME/[.,]/} + 500000))
      while ((${EPOCHREALTIME/[.,]/} < until)); do
        read -r -N 1 -t 0.5 -u 8 _ && ((++taken))
      done
    else
      sleep 1
    fi
    flock 7
    # Without this build the pool may be new, filled by the next one: it has these jobs again.
    kill -0 "$build" 2> /dev/null || return 0
    held=$(($(cat "$pool.held") + taken))
    if ((held > 0 && room > job_mb)); then
      held=$((held - 1))
      printf + >&8
    fi
    echo "$held" > "$pool.held"
    ((++pass % 3)) || find_lost
    flock -u 7
  done
}
# Last stage, in its slot: joins the pool and becomes the command. The first one in a pool that no live build uses fills
# it anew. ninja, cargo and make run one job each without asking.
if [ -n "${DESKTOP_BUILD_POOL:-}" ]; then
  pool=$DESKTOP_BUILD_POOL
  unset DESKTOP_BUILD_POOL
  exec 7> "$pool.lock"
  flock 7
  [ -p "$pool" ] || mkfifo "$pool"
  exec 8<> "$pool"
  touch "$pool.users"
  live=()
  while read -r pid; do
    [ "$pid" = $$ ] || ! kill -0 "$pid" 2> /dev/null || live+=("$pid")
  done < "$pool.users"
  if [ "${#live[@]}" -eq 0 ]; then
    while read -r -N 1 -t 0.01 -u 8 _; do :; done
    for ((i = 1; i < jobs; i++)); do printf + >&8; done
    echo 0 > "$pool.held"
    echo $((jobs - 1)) > "$pool.size"
    : > "$pool.keepers"
  fi
  touch "$pool.keepers"
  # A pool that an older copy of this script made has no size yet.
  [ -s "$pool.size" ] || echo $((jobs - 1)) > "$pool.size"
  printf '%s\n' "${live[@]}" $$ | sed '/^$/d' > "$pool.users"
  flock -u 7
  keep_pool $$ < /dev/null > /dev/null 2>&1 &
  exec 7>&-
  # makepkg puts its own MAKEFLAGS in place: pkg/PKGBUILD takes the second name.
  export MAKEFLAGS=" -j$jobs --jobserver-auth=fifo:$pool"
  export DESKTOP_BUILD_MAKEFLAGS=$MAKEFLAGS
  exec "$@"
fi
# CI has no user systemd bus for the scopes, and no other sessions to share slots with.
if [ -n "${DESKTOP_BUILD_LOCKED:-}" ] || [ -n "${CI:-}" ]; then
  exec "$@"
fi
# build.ninja calls bare cc/c++, so the ccache wrappers in PATH cache every build dir with no meson re-setup.
[ -d /usr/lib/ccache/bin ] && export PATH=/usr/lib/ccache/bin:$PATH
# Every worktree shares one cache: paths under the tree root hash as relative, the cwd does not. Debug info keeps the path of the tree that compiled first.
export CCACHE_BASEDIR=${CCACHE_BASEDIR:-$(cd "$(dirname "$0")/.." && pwd)} CCACHE_NOHASHDIR=1
# Without it ccache compiles every file that uses a precompiled header (quick shell builds) again.
export CCACHE_SLOPPINESS=${CCACHE_SLOPPINESS:-pch_defines,time_macros,include_file_mtime,include_file_ctime}
slots_at=${DESKTOP_BUILD_SLOTS:-/tmp/desktop-build}
small_files=20
state=/tmp/desktop-build-state
mkdir -p "$state"
asked=$(date +%s%N)

dir=
args=("$@")
for ((i = 0; i < ${#args[@]} - 1; i++)); do
  [ "${args[$i]}" = -C ] && dir=$(realpath -m "${args[$((i + 1))]}")
done
# meson setup and configure take the build dir as their first argument, not -C.
if [ "${1:-}" = meson ] && [[ "${2:-}" =~ ^(setup|configure)$ ]] && [[ -n "${3:-}" && "$3" != -* ]]; then
  dir=$(realpath -m "$3")
fi
# A new build dir with debug info gets the light kind: files, functions and lines for traces, no variables. An object
# then takes a fifth of the space in ccache and its compiler a quarter less memory. CFLAGS=-g CXXFLAGS=-g gives all of it.
if [ "${1:-} ${2:-}" = "meson setup" ] && [[ " $* " != *" --buildtype=plain "* && " $* " != *" --buildtype=release "* && " $* " != *" -Ddebug=false "* ]]; then
  export CFLAGS=${CFLAGS:--g1} CXXFLAGS=${CXXFLAGS:--g1}
fi
key=$(printf '%s\0' "$PWD" "$@" | md5sum | cut -c1-16)

# is_small COMMAND...: a ninja build of at most small_files files, two slots or more on this machine, and no -j of its own.
# A build that first configures itself again is not small. The Rust programs are steps of every build, as cargo itself
# finds what changed: they do not count, and get the same two jobs.
is_small() {
  local steps
  ((${#slots[@]} > 1)) && [ "$1" = ninja ] && [ -n "$dir" ] && [[ " $* " != *" -j"* && " $* " != *" -t "* ]] || return 1
  steps=$(ninja -n "${@:2}" 2> /dev/null) || return 1
  [[ $steps != *"Regenerating build files"* ]] || return 1
  (($(grep -cE '\] (Compiling|Precompiling) ' <<< "$steps") <= small_files))
}

# Inner stage: holds the dir lock (if any), skips a covered request, then takes the first free slot.
if [ -n "${DESKTOP_BUILD_DIR_HELD:-}" ]; then
  asked=$DESKTOP_BUILD_DIR_HELD
  if [ -f "$state/$key" ]; then
    read -r started rc < "$state/$key"
    if [ "$rc" = 0 ] && [ "$started" -gt "$asked" ]; then
      echo "build: covered by a passed run of the same command that started after this request"
      exit 0
    fi
  fi
  systemctl --user set-property --runtime desktop-build.slice MemoryHigh=${high_mb}M MemoryMax=$((total_mb * 5 / 8))M MemorySwapMax=$((total_mb / 8))M 2> /dev/null || true
  last=$SECONDS
  if [ -n "$dir" ] && grep -qs 'clang++' "$dir/build.ninja"; then file_mb=1000; fi
  # Too few jobs to share: builds take turns.
  slots=(0 1)
  ((jobs >= 6)) || slots=(0)
  # in_slot SLOT COMMAND...: 75 when the slot is taken; else ends with the command.
  in_slot() {
    local slot=$1 pool=(--setenv=DESKTOP_BUILD_POOL=/tmp/desktop-build.pool)
    shift
    [ "$slot" != small ] || pool=(--setenv=CARGO_BUILD_JOBS=2)
    started=$(date +%s%N)
    flock -n -E 75 --close "$slots_at.$slot.lock" \
      systemd-run --user --scope --quiet --collect --expand-environment=no --slice=desktop-build.slice --unit="desktop-build-$slot-$$-$started" --description="build: ${*:1:3}" \
      --setenv=DESKTOP_BUILD_LOCKED=1 --setenv=DESKTOP_SCOPED=1 "${pool[@]}" --setenv=DESKTOP_BUILD_FILE_MB="$file_mb" \
      taskset -c "0-$((cores - 1))" "$0" "$@"
    rc=$?
    [ "$rc" -ne 75 ] || return 75
    echo "$started $rc" > "$state/$key"
    exit "$rc"
  }
  small=
  while :; do
    for s in "${slots[@]}"; do in_slot "$s" "$@"; done
    # Asked once: nobody else changes the build dir while this build holds its lock.
    [ -n "$small" ] || { is_small "$@" && small=yes || small=no; }
    if [ "$small" = yes ] && (($(room_mb) > 2 * file_mb)); then
      in_slot small ninja -j2 "${@:2}"
    fi
    # A line per minute keeps stall watchdogs from stopping the wait.
    if ((SECONDS - last >= 60)); then
      echo "build: waiting for a build slot ($(date +%T))"
      last=$SECONDS
    fi
    flock -w 5 "$slots_at.0.lock" true 2> /dev/null
  done
fi

if [ -z "$dir" ]; then
  DESKTOP_BUILD_DIR_HELD=$asked exec "$0" "$@"
fi
dirlock=/tmp/desktop-build-dir.$(printf '%s' "$dir" | md5sum | cut -c1-16).lock
while :; do
  # 75 = dir lock not free within 60 s.
  flock -w 60 -E 75 --close "$dirlock" env DESKTOP_BUILD_DIR_HELD="$asked" "$0" "$@"
  rc=$?
  [ "$rc" -eq 75 ] || exit "$rc"
  echo "build: waiting for $dir ($(date +%T))"
done
