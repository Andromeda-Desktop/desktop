#!/usr/bin/env bash
# Usage: tools/build.sh <command...>   e.g. tools/build.sh just build, tools/build.sh ninja -C shell/build-debug
# Runs heavy builds and tests machine-wide in two slots on cores 0-11 (12-15 stay free for the desktop and the
# sessions), each in its own memory-capped systemd scope, so systemd-oomd kills a build under memory pressure, not the
# terminal hosting the sessions. Builds run at normal priority (user, 2026-12-11: idle priority let any busy program
# stall them). Both slots take their jobs from one pool of 12 and their memory from one limit, so a build uses what the
# other leaves: ninja, cargo and make read the pool from MAKEFLAGS. A caller's own -j wins and stays outside the pool.
# Sessions share build dirs: a `-C <dir>` command also holds a lock on that dir, so two ninjas never run in one dir, and
# a caller whose identical command was run and passed after it asked exits 0 at once (that run covered its request).
# --close keeps the locks off child processes, so an orphaned test helper cannot hold them.
# A nested call (tools/f7.sh inside this script) runs at once: the outer call holds the locks.
set -uo pipefail
# Last stage, in its slot: joins the pool and becomes the command. A build that was killed took its jobs along, so the
# first one in a pool that no live build uses fills it anew. ninja, cargo and make run one job each without asking.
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
    printf '+++++++++++' >&8
  fi
  printf '%s\n' "${live[@]}" $$ | sed '/^$/d' > "$pool.users"
  exec 7>&-
  # makepkg puts its own MAKEFLAGS in place: pkg/PKGBUILD takes the second name.
  export MAKEFLAGS=" -j12 --jobserver-auth=fifo:$pool"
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
  systemctl --user set-property --runtime desktop-build.slice MemoryHigh=16G MemoryMax=20G MemorySwapMax=4G 2> /dev/null || true
  last=$SECONDS
  while :; do
    for s in 0 1; do
      started=$(date +%s%N)
      flock -n -E 75 --close "/tmp/desktop-build.$s.lock" \
        systemd-run --user --scope --quiet --collect --expand-environment=no --slice=desktop-build.slice --unit="desktop-build-$s-$$-$started" --description="build: ${*:1:3}" \
        --setenv=DESKTOP_BUILD_LOCKED=1 --setenv=DESKTOP_SCOPED=1 --setenv=DESKTOP_BUILD_POOL=/tmp/desktop-build.pool \
        taskset -c 0-11 "$0" "$@"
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
