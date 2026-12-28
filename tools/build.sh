#!/usr/bin/env bash
# Usage: tools/build.sh <command...>   e.g. tools/build.sh just build, tools/build.sh ninja -C shell/build-debug
# Runs heavy builds and tests machine-wide in two slots on cores 0-11 (12-15 stay free for the desktop and the
# sessions), each in its own memory-capped systemd scope, so systemd-oomd kills a build under memory pressure, not the
# terminal hosting the sessions. Builds run at normal priority (user, 2026-12-11: idle priority let any busy program
# stall them). A build that finds the other slot free takes all 12 cores: ninja runs 12 jobs, with more memory; one
# that shares runs 6, and cargo the same (CARGO_BUILD_JOBS). A caller's own -j wins.
# Sessions share build dirs: a `-C <dir>` command also holds a lock on that dir, so two ninjas never run in one dir, and
# a caller whose identical command was run and passed after it asked exits 0 at once (that run covered its request).
# --close keeps the locks off child processes, so an orphaned test helper cannot hold them.
# A nested call (tools/f7.sh inside this script) runs at once: the outer call holds the locks.
set -uo pipefail
# CI has no user systemd bus for the scopes, and no other sessions to share slots with.
if [ -n "${DESKTOP_BUILD_LOCKED:-}" ] || [ -n "${CI:-}" ]; then
  # A nested ninja (just test -> f7.sh) runs the slot's job count, not ninja's nproc+2 inside the slot's memory cap.
  if [ "${1:-}" = ninja ] && [ -n "${DESKTOP_BUILD_JOBS:-}" ] && [[ " $* " != *" -j"* ]]; then
    exec ninja "-j$DESKTOP_BUILD_JOBS" "${@:2}"
  fi
  exec "$@"
fi
# One cc1plus per core (user, 2026-11-19: 12 cores, 32 GB RAM; cores 12-15 stay free for the UI).
add_jobs=0
if [ "${1:-}" = ninja ] && [[ " $* " != *" -j"* ]]; then add_jobs=1; fi
# build.ninja calls bare cc/c++, so the ccache wrappers in PATH cache every build dir with no meson re-setup.
[ -d /usr/lib/ccache/bin ] && export PATH=/usr/lib/ccache/bin:$PATH
# Every worktree shares one cache: paths under the tree root hash as relative, the cwd does not. Debug info keeps the path of the tree that compiled first.
export CCACHE_BASEDIR=${CCACHE_BASEDIR:-$(cd "$(dirname "$0")/.." && pwd)} CCACHE_NOHASHDIR=1
# Without it ccache compiles every file that uses a precompiled header (quick shell builds) again.
export CCACHE_SLOPPINESS=${CCACHE_SLOPPINESS:-pch_defines,time_macros,include_file_mtime,include_file_ctime}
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
  cores=(0-11 0-11)
  last=$SECONDS
  while :; do
    for s in 0 1; do
      started=$(date +%s%N)
      # Alone: the whole 12 cores and room for 12 compiles. Sharing: half of each, so two builds fit in 32 GB.
      # A build that started alone is cut to the shared limits when the second one starts, so two never claim more.
      if flock -n "/tmp/desktop-build.$((1 - s)).lock" true 2> /dev/null; then
        jobs=12 high=16G max=20G
      else
        jobs=6 high=10G max=12G
        for unit in $(systemctl --user list-units --plain --no-legend "desktop-build-$((1 - s))-*.scope" 2> /dev/null | awk '{print $1}'); do
          systemctl --user set-property --runtime "$unit" MemoryHigh=10G MemoryMax=12G 2> /dev/null || true
        done
      fi
      cmd=("$@")
      ((add_jobs)) && cmd=(ninja "-j$jobs" "${@:2}")
      flock -n -E 75 --close "/tmp/desktop-build.$s.lock" \
        systemd-run --user --scope --quiet --collect --expand-environment=no --unit="desktop-build-$s-$$-$started" --description="build: ${*:1:3}" -p "MemoryHigh=$high" -p "MemoryMax=$max" -p MemorySwapMax=4G \
        --setenv=DESKTOP_BUILD_LOCKED=1 --setenv=DESKTOP_SCOPED=1 --setenv=DESKTOP_BUILD_JOBS="$jobs" --setenv=CARGO_BUILD_JOBS="${CARGO_BUILD_JOBS:-$jobs}" \
        taskset -c "${cores[$s]}" "${cmd[@]}"
      rc=$?
      if [ "$rc" -ne 75 ]; then
        echo "$started $rc" > "$state/$key"
        exit "$rc"
      fi
    done
    # A line per minute keeps stall watchdogs from stopping the wait.
    if ((SECONDS - last >= 60)); then
      echo "build: waiting for a build slot ($(date +%T))"
      last=$SECONDS
    fi
    flock -w 5 /tmp/desktop-build.0.lock true 2> /dev/null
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
