# Sourced by tests/growth.sh and tests/counts.sh: measuring one shell build in its own headless session. The caller sets
# ROOT; a session body also needs OUT, NOCTALIA, WINDOW_S and its own fail().

# need DESCRIPTION COMMAND...: sets missing=1 when COMMAND fails.
need() {
  "${@:2}" > /dev/null 2>&1 || { echo "missing: $1" >&2; missing=1; }
}
# need_build DIR TOOL...: the tools and files a session needs. Sets build and compositor to what it runs.
need_build() {
  local tool file
  build=$1
  for tool in jq awk grep sed dbus-daemon grim readlink "${@:2}"; do need "$tool on PATH" command -v "$tool"; done
  need "the shell build dir $build" test -d "$build"
  build=$(cd "$build" 2> /dev/null && pwd -P || echo "$build")
  # The compositor trusts only binaries under the repo, /usr/bin and the session's runtime dir.
  need "a build dir under $ROOT (got $build)" test "${build#"$ROOT"/}" != "$build"
  need "$build/andromeda-shell" test -x "$build/andromeda-shell"
  compositor=${ANDROMEDA:-$ROOT/compositor/build-debug/andromeda}
  need "the compositor $compositor (set ANDROMEDA)" test -x "$compositor"
  for file in tests/e2e/lib.sh tests/e2e/wait.sh tests/e2e/measure.sh tests/headless.sh tests/e2e/private-bus.conf \
    tools/scope.sh; do
    need "$ROOT/$file" test -r "$ROOT/$file"
  done
}

# measure_boot: a fresh $OUT and a compositor with one output.
measure_boot() {
  rm -rf "$OUT"
  # shellcheck source=tests/e2e/lib.sh
  source "$ROOT/tests/e2e/lib.sh"
  mkdir -p "$OUT"
  boot_headless 1
}
# measure_run BODY: run the function BODY beside the shell, with the helpers below.
measure_run() {
  export -f msg result lines check_shell profiles new_profile rest_window "$1"
  with_noctalia "$1"
}

msg() { "$NOCTALIA" msg "$@"; }
result() { echo "$1=$2" >> "$OUT/result"; }
lines() { wc -l < "$1"; }
# check_shell: sets shell to the process with_noctalia started last.
check_shell() {
  shell=$!
  [[ $(readlink "/proc/$shell/exe") == "$(readlink -f "$NOCTALIA")" ]] || fail "process $shell is not the shell"
}
profiles() { grep -cE 'idle profile [0-9.]+s: loops=' "$OUT/noctalia.log" || true; }
# The shell reports its idle profile on the first wake at least 10 s after the last report: ask until it does.
new_profile() {
  local before
  before=$(profiles)
  for _ in {1..15}; do
    msg status > /dev/null
    poll_for 1 log_since "$OUT/noctalia.log" 0 'idle profile [0-9.]+s: loops=' "$((before + 1))" && return 0
  done
  fail "the shell wrote no idle profile"
}
# rest_window SAMPLE: WINDOW_S seconds at rest, with `SAMPLE before` and `SAMPLE after` at their ends. Sets rest_frames
# (compositor frames) and rest_timers (poll time-outs of the shell's main loop).
rest_window() {
  # The window stays inside one clock minute, so that no run counts the minute tick another one misses.
  local second reports frames0
  while :; do
    second=$((10#$(date +%S)))
    if ((second < 1 || second > 37)); then
      sleep $(((61 - second) % 60))
      continue
    fi
    new_profile
    second=$((10#$(date +%S)))
    ((second >= 1 && second <= 37)) && break
  done
  sleep 0.5 # the request's own work
  reports=$(profiles)
  "$1" before
  frames0=$(lines "$OUT/frames.log")
  ((frames0 > 0)) || fail "the frame log is empty after start-up"
  sleep "$WINDOW_S"
  rest_frames=$(($(lines "$OUT/frames.log") - frames0))
  "$1" after
  new_profile
  # Poll time-outs of the main loop, without the zero-length ones, scaled from the reports' span to the window.
  rest_timers=$(grep -E 'idle profile [0-9.]+s: loops=' "$OUT/noctalia.log" | tail -n +"$((reports + 1))" |
    awk -v window="$WINDOW_S" '
      match($0, /idle profile [0-9.]+s/) { seconds += substr($0, RSTART + 13, RLENGTH - 14) }
      match($0, /poll\(fd\/timeout\/immediate\)=[0-9]+\/[0-9]+\/[0-9]+/) {
        split(substr($0, RSTART, RLENGTH), part, "="); split(part[2], n, "/"); wakes += n[2] - n[3] }
      END { if (seconds <= 0) exit 1; printf "%.0f", wakes * window / seconds }')
}
