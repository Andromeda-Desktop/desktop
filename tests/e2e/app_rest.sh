#!/usr/bin/env bash
# Usage: tests/e2e/app_rest.sh [app...]
# Every app of the registry (tools/app_definition.py), or the named ones, each alone and in focus in a headless session
# of its own, against tests/app-rest-limits.tsv: wake-ups, processor time and the frames it causes while nothing
# changes, in sight and on another workspace, and its memory. Fails above a limit, for an app without limits, and for
# one that opens no window.
# A limit starts at what the app does today; it only falls, and it rises only with the reason in its last column.
# JOBS: sessions at a time (default: one per processor). Results and logs: $OUT (default /var/tmp/agent/app-rest).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd -P)
export OUT=${OUT:-/var/tmp/agent/app-rest}
REST_S=15 WINDOW_S=20 WAIT_S=40

if [[ ${1:-} != --one ]]; then
  mkdir -p "$OUT"
  (($#)) || read -ra all <<< "$(python3 "$ROOT/tools/app_definition.py" build-apps)"
  apps=("${@:-${all[@]}}")
  for app in "${apps[@]}"; do rm -rf "${OUT:?}/$app"; done
  printf '%s\n' "${apps[@]}" | xargs -P "${JOBS:-$(nproc)}" -I{} sh -c '"$0" --one {} > "$OUT/{}.out" 2>&1' "$0" || true
  failed=0
  {
  for app in "${apps[@]}"; do
    if [[ ! -s $OUT/$app/values ]]; then
      echo "FAIL $app: $(tail -n 1 "$OUT/$app.out")"
      failed=1
      continue
    fi
    while read -r what value; do
      IFS=$'\t' read -r _ _ limit why <<< "$(grep -P "^$app\t$what\t" "$ROOT/tests/app-rest-limits.tsv" || true)"
      if [[ -z ${limit:-} ]]; then
        echo "FAIL $app $what $value: no limit in tests/app-rest-limits.tsv"
        failed=1
      elif ((value > limit)); then
        echo "FAIL $app $what $value, limit $limit${why:+: $why}"
        failed=1
      else
        echo "ok   $app $what $value (limit $limit)"
      fi
    done < "$OUT/$app/values"
  done
  } > "$OUT/results"
  cat "$OUT/results"
  # Again at the end: a run on GitHub shows the last lines only.
  grep '^FAIL' "$OUT/results" || true
  exit "$failed"
fi

app=$2
OUT=$OUT/$app
# shellcheck source=tests/e2e/lib.sh
source "$ROOT/tests/e2e/lib.sh"
fail() { echo "$*"; exit 1; }
id=$(sed -n 's/^id = "\(.*\)"$/\1/p' "$ROOT/apps/$app/app.toml")
name=$(sed -n 's/^Exec=\([^ ]*\).*/\1/p' "$ROOT/apps/$app/data/$id.desktop" | head -n 1)
program=$(find "$ROOT/build/subprojects" -maxdepth 2 -type f -executable -name "$name" | head -n 1)
[[ -n $program ]] || fail "not built: tools/f7.sh"
mkdir -p "$OUT"
export ANDROMEDA_FRAME_LOG=$OUT/frames.log
boot_headless 1
# What an app is at rest with: much of what people open in it.
content=()
case $app in
  editor)
    content=("$RUNTIME/home/large.txt")
    awk 'BEGIN { for (i = 0; i < 1400000; i++) print "a plain line of words" }' > "${content[0]}"
    ;;
  files)
    content=("$RUNTIME/home/many")
    mkdir "${content[0]}"
    (cd "${content[0]}" && seq -f "file %g.txt" 5000 | xargs -d '\n' touch)
    ;;
  viewer) content=("$ROOT/andromeda-ui/assets/andromeda-wallpaper.png") ;;
  # It has no window of its own: the shell hands it a picture.
  markup) content=(--service) ;;
esac
bus=(env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS")
spawn "${bus[@]}" "$program" "${content[@]}" > "$OUT/app.log" 2>&1
if [[ $app == markup ]]; then
  on_bus() { gdbus introspect --address "$BUS_ADDRESS" -d "$id" -o /dev/andromeda/Markup > /dev/null 2>&1; }
  wait_for "it is not on the bus" on_bus
  spawn "${bus[@]}" python3 "$ROOT/tests/e2e/markup_open.py" > "$OUT/open.log" 2>&1
fi
has_window() { run "$ANDROMEDA" windows --json | jq -e --arg id "$id" 'any(.. | objects; .app_id? == $id)' > /dev/null; }
wait_for "it opened no window" has_window
pid=
for process in $(pgrep -u "$UID" -f "^$program"); do
  # Another run on this machine has the same program.
  [[ $(readlink "/proc/$process/exe") != "$program" ]] || ! grep -qzF "$RUNTIME" "/proc/$process/environ" || pid=$process
done
[[ -n $pid ]] || fail "it has a window but no process"

threads() { awk '/^Pid:/ { t = $2 } /^voluntary_ctxt_switches/ { print t, $2 }' /proc/"$pid"/task/*/status 2> /dev/null | sort; }
cpu_ms() { sed 's/.*) //' "/proc/$pid/stat" | awk -v hz="$(getconf CLK_TCK)" '{ print ($12 + $13) * 1000 / hz }'; }
frames() { cat "$ANDROMEDA_FRAME_LOG" 2> /dev/null | wc -l; }
measure() { # PHASE
  sleep "$REST_S"
  local cpu frame
  threads > "$OUT/before"
  cpu=$(cpu_ms) frame=$(frames)
  sleep "$WINDOW_S"
  [[ -d /proc/$pid ]] || fail "it ended by itself"
  threads > "$OUT/after"
  # A thread that ended took its count along: it woke up at least once.
  echo "$1_wakes $(join -a 1 -a 2 -e 0 -o 1.2,2.2 "$OUT/before" "$OUT/after" | awk '{ n += $2 ? $2 - $1 : 1 } END { print n + 0 }')"
  echo "$1_ms $(($(cpu_ms) - cpu))"
  echo "$1_frames $(($(frames) - frame))"
}
{
  measure seen
  run grim "$OUT/seen.png"
  run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  measure hidden
  # Its own memory: a share of the libraries would change with what else runs. Without a GPU the pictures are in it.
  memory=memory_mib
  ! grep -q 'renderer="llvmpipe' "$OUT/app.log" || memory=memory_no_gpu_mib
  awk -v name=$memory '/^(Private_Dirty|SwapPss):/ { kib += $2 } END { printf "%s %d\n", name, kib / 1024 }' "/proc/$pid/smaps_rollup"
} > "$OUT/measured"
mv "$OUT/measured" "$OUT/values"
