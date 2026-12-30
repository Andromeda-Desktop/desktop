#!/usr/bin/env bash
# Usage: tools/quiet.sh build <module> [--force]
#        tools/quiet.sh test <module> [filter] [--force]
#        tools/quiet.sh check   tests each module that differs from its green record
#        tools/quiet.sh configure <module>   sets up the module's build dir under its dir lock
#        tools/quiet.sh dir <module>   prints "meson <build dir>" or "cargo <crate dir>"
# Runs the job with its full output in /tmp/andromeda-{build,test}/<module>.log and prints only a short summary.
# A linked worktree uses /tmp/andromeda-<worktree>-{build,test}, and a build dir it lacks is set up first.
# When nothing changed since the last run, prints that run's summary as "cached:" lines; --force reruns.
# A failing test with a line in tests/known-failing.tsv prints as "known" and does not fail the run.
# A full test pass on a clean tree makes HEAD the module's green record (refs/green/<module>); a failed run prints a
# "baseline:" line with what changed since that record.
# Module "fake" (tests only) runs $QUIET_FAKE with its sources in $QUIET_FAKE_SRC.
# The parse-* subcommands take a saved log, for tools/tests/quiet_test.sh.
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
ledger_file=${QUIET_LEDGER:-tests/known-failing.tsv}

# main-tree: the main worktree's root; fails when this tree is the main worktree.
main_tree() {
  local common
  common=$(git rev-parse --path-format=absolute --git-common-dir)
  [ "$common" != "$(git rev-parse --absolute-git-dir)" ] && dirname "$common"
}
tmp=${QUIET_TMP:-/tmp/andromeda$(main_tree > /dev/null && echo "-${root##*/}")}

# rel <base> <path>: the path relative to the repo root; <base> is the directory the tool printed it from.
rel() {
  local p=$2
  [[ $p == /* ]] || p=$1/$p
  realpath -m --relative-to="$root" "$p"
}

strip_ansi() { sed 's/\x1b\[[0-9;]*[A-Za-z]//g' "$1"; }

# parse-build <log> <base>: the first 3 compiler or linker errors as file:line: message.
parse_build() {
  local log=$1 base=$2 f l m
  strip_ansi "$log" | awk '
    function out(f, l, m) { k = f SUBSEP l SUBSEP m; if (k in seen) return; seen[k] = 1; print f "\037" l "\037" m; if (++n >= 3) exit }
    function flush(  p) { p = pend; pend = ""; if (p != "") out("", "", p) }
    /^error(\[E[0-9]+\])?: / {
      flush()
      if ($0 ~ /could not compile|aborting due to|Some errors have/) next
      pend = $0; sub(/^error(\[E[0-9]+\])?: /, "", pend); next
    }
    pend != "" && /^ *--> / { loc = $0; sub(/^ *--> /, "", loc); split(loc, a, ":"); p = pend; pend = ""; out(a[1], a[2], p); next }
    /^[^ :]+:[0-9]+:[0-9]+: (fatal )?error: / {
      split($0, a, ":"); m = substr($0, index($0, "error: ") + 7); out(a[1], a[2], m); next
    }
    /^([^ ]*ld[^ ]*: )?[^ :]+:([0-9]+:)?\([^)]*\): / {
      s = $0; sub(/^[^ ]*ld[^ ]*: /, "", s); split(s, a, ":"); l = (a[2] ~ /^[0-9]+$/) ? a[2] : ""
      m = substr(s, index(s, "): ") + 3); out(a[1], l, m); next
    }
    /^[^ ]*(mold|lld|ld): error: / { m = substr($0, index($0, "error: ") + 7); out("", "", m); next }
    END { flush() }
  ' | while IFS=$'\037' read -r f l m; do
    if [ -z "$f" ]; then
      echo "$m"
    else
      echo "$(rel "$base" "$f")${l:+:$l}: $m"
    fi
  done
}

# fallback <log>: the ninja FAILED line or the last 3 lines, when no error line matched.
fallback() {
  local hit
  hit=$(strip_ansi "$1" | grep -m1 '^FAILED: ' | cut -c1-200)
  if [ -n "$hit" ]; then echo "$hit"; else strip_ansi "$1" | grep -v -e '^\s*$' -e 'waiting' | tail -n 3 | cut -c1-200; fi
}

# first_line <text on stdin>: the first line with file:line, else the first line that is not a log record.
first_line() {
  awk '
    /^[[:space:]]*$/ { next }
    /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]/ { next }
    !other { other = $0 }
    /[A-Za-z0-9_.\/-]+\.[A-Za-z0-9]+:[0-9]+/ { print; found = 1; exit }
    END { if (!found) print (other == "" ? "(no output)" : other) }
  ' | cut -c1-200
}

# parse-meson <testlog.json>: one line per failing test, then "N passed, M failed".
parse_meson() {
  local json=$1 name
  while IFS= read -r name; do
    printf '%s: %s\n' "${name#*:}" "$(jq -r --arg n "$name" 'select(.name == $n) | (.stdout // "") + "\n" + (.stderr // "")' "$json" \
      | sed 's/\x1b\[[0-9;]*[A-Za-z]//g' | first_line)"
  done < <(jq -r 'select(.is_fail) | .name' "$json")
  jq -s -r '"\(map(select(.result == "OK" or .result == "EXPECTEDFAIL")) | length) passed, \(map(select(.is_fail)) | length) failed"' "$json"
}

# parse-cargo <log> <base>: one line per failing test with its panic location, then "N passed, M failed".
parse_cargo() {
  local name loc
  strip_ansi "$1" | awk '
    /^test .* \.\.\. FAILED$/ { n = substr($0, 6, length($0) - 16); if (!(n in seen)) { seen[n] = 1; order[++k] = n } next }
    /^---- .* stdout ----$/ { cur = substr($0, 6, length($0) - 17); want = 0; next }
    /^test result: / { split($0, w, " "); for (i = 1; i <= NF; i++) { if (w[i] ~ /^passed/) p += w[i-1]; if (w[i] ~ /^failed/) f += w[i-1] } cur = ""; next }
    cur == "" { next }
    want { msg[cur] = loc ": " $0; want = 0; next }
    / panicked at .*:[0-9]+:[0-9]+:$/ && !(cur in msg) { loc = $0; sub(/.* panicked at /, "", loc); sub(/:[0-9]+:$/, "", loc); want = 1; next }
    / panicked at .*, [^ ]+:[0-9]+:[0-9]+$/ && !(cur in msg) {
      s = $0; sub(/.* panicked at /, "", s); l = s; sub(/.*, /, "", l); sub(/:[0-9]+$/, "", l); sub(/, [^ ]+$/, "", s); msg[cur] = l ": " s; next
    }
    !(cur in msg) && !/^[[:space:]]*$/ && !(cur in first) { first[cur] = $0 }
    END {
      for (i = 1; i <= k; i++) { n = order[i]; print n "\037" ((n in msg) ? msg[n] : ((n in first) ? first[n] : "(no output)")) }
      print "\037" (p + 0) " passed, " (f + 0) " failed"
    }
  ' | while IFS=$'\037' read -r name loc; do
    if [ -z "$name" ]; then echo "$loc"; continue; fi
    if [[ $loc =~ ^([^\ :]+\.rs):([0-9]+):\ (.*)$ ]]; then
      loc="$(rel "$2" "${BASH_REMATCH[1]}"):${BASH_REMATCH[2]}: ${BASH_REMATCH[3]}"
    fi
    printf '%s: %s\n' "$name" "${loc:0:200}"
  done
}

# run <label> <log> <cmd...>: runs the command into the log; prints a line each minute so stall watchdogs see output.
run() {
  local label=$1 log=$2 pid tick rc
  shift 2
  # Each in its own process group, so one kill stops the job's ninja/cargo/meson children too.
  setsid "$@" > "$log" 2>&1 &
  pid=$!
  setsid bash -c 'n=0; while sleep 60; do n=$((n + 60)); echo "$0: still running (${n}s)"; done' "$label" &
  tick=$!
  # The process as well as its group: right after the fork the group does not exist yet.
  trap 'kill -- "$pid" -"$pid" "$tick" -"$tick" 2> /dev/null; exit 130' INT TERM
  wait "$pid"
  rc=$?
  kill -- "$tick" -"$tick" 2> /dev/null
  trap - INT TERM
  return "$rc"
}

cargo_dir() { case $1 in system) echo system ;; link) echo link ;; *) return 1 ;; esac; }
is_app() { [[ " $apps " == *" $1 "* && -n $1 ]]; }
meson_dir() {
  case $1 in
    shell | portal | andromeda-preview) echo build ;;
    compositor) echo compositor/build-debug ;;
    andromeda-app-kit | indexer) echo "$1/build" ;;
    *) is_app "$1" && echo build ;;
  esac
}
if [[ -n ${QUIET_FAKE:-} ]]; then
  apps= modules=fake
else
  apps=$(python3 tools/app_definition.py build-apps) || exit 1
  modules="compositor shell portal $apps andromeda-app-kit andromeda-preview indexer system link"
fi

# configure <module>: sets up the module's build dir once under its dir lock in a tree that has none.
configure() {
  local m=$1 dir dirlock asked main vt=andromeda-term/libghostty-vt
  dir=$(meson_dir "$m") || return 0
  [ ! -f "$dir/build.ninja" ] || return 0
  dirlock=/tmp/desktop-build-dir.$(printf '%s' "$(realpath -m "$dir")" | md5sum | cut -c1-16).lock
  asked=$(date +%s%N)
  (
    flock -w 600 9 || exit 1
    [ ! -f "$dir/build.ninja" ] || exit 0
    # libghostty-vt's build prefix is not in git; a linked worktree takes the main tree's, with the stamp that says
    # which version it is.
    if [ ! -d $vt/prefix ] && main=$(main_tree) && [ -f "$main/$vt/.version" ]; then
      mkdir -p $vt && cp -a --reflink=auto "$main/$vt/prefix" "$main/$vt/.version" $vt/
    fi
    # A new build dir links with mold when it is installed, as tools/module.just does for debug dirs.
    [[ -n ${CC_LD:-} ]] || ! command -v mold > /dev/null || export CC_LD=mold CXX_LD=mold
    case $m in
      compositor) (cd "$m" && DESKTOP_BUILD_DIR_HELD=$asked just configure debug) ;;
      andromeda-app-kit | indexer) DESKTOP_BUILD_DIR_HELD=$asked tools/build.sh meson setup "$dir" "$m" ;;
      *)
        # clang takes a third more time for the shell's files and half of GCC's memory (shell/meson.build). Below 12 GB
        # tools/build.sh can run so few GCC jobs that clang is faster.
        # The compiler holds for every part of the folder, so each module that can set it up picks the same one.
        if [[ -z ${CC:-}${CXX:-} ]] && command -v clang++ > /dev/null &&
          (($(awk '$1 == "MemTotal:" { print int($2 / 1024) }' /proc/meminfo) < 12000)); then
          export CC=clang CXX=clang++
        fi
        tools/build-libghostty.sh && DESKTOP_BUILD_DIR_HELD=$asked tools/build.sh meson setup "$dir" --buildtype=debugoptimized -Dtests=enabled
        ;;
    esac 9>&-
  ) 9>"$dirlock"
}

# build-step <label> <log> <module> [targets...]: builds the module (no targets = every target) into the log.
build_step() {
  local label=$1 log=$2 m=$3 dir
  shift 3
  configure "$m" > "$log" 2>&1 || return 1
  case $m in
    system | link) run "$label" "$log" tools/build.sh bash -c 'cd "$1" && cargo build --color never' _ "$m" ;;
    fake) run "$label" "$log" bash -c "${QUIET_FAKE:?}" ;;
    *)
      dir=$(meson_dir "$m") || return 1
      if [ "$dir" = build ]; then
        run "$label" "$log" tools/f7.sh "$@"
      else
        run "$label" "$log" tools/build.sh ninja -C "$dir" "$@"
      fi
      ;;
  esac
}

# narrow <label> <log> <module> app|test [filter]: sets `targets` to what the job needs; empty means no matching target.
narrow() {
  local label=$1 log=$2 m=$3 job=$4 filter=${5:-} dir rc mod_args=()
  targets=()
  configure "$m" > "$log" 2>&1 || return 1
  dir=$(meson_dir "$m")
  [ "$dir" != build ] || mod_args=(--module "$m")
  mapfile -t targets < <(python3 tools/build-targets.py "$job" "$dir" "${mod_args[@]}" ${filter:+"$filter"}; echo "rc=$?")
  rc=${targets[-1]#rc=}
  unset 'targets[-1]'
  if [ "$rc" -eq 3 ]; then
    build_step "$label" "$log" "$m" build.ninja || return 1
    mapfile -t targets < <(python3 tools/build-targets.py "$job" "$dir" "${mod_args[@]}" ${filter:+"$filter"}; echo "rc=$?")
    rc=${targets[-1]#rc=}
    unset 'targets[-1]'
  fi
  [ "$rc" -eq 0 ]
}

# build-errors <log> <base>: the first errors of a failed build.
build_errors() {
  local errs
  errs=$(parse_build "$1" "$2")
  [ -n "$errs" ] || errs=$(fallback "$1")
  echo "$errs"
}

cmd_build() {
  local m=${1:?module} log=$tmp-build/${1}.log base
  mkdir -p "$tmp-build"
  SECONDS=0
  case $m in
    shell) base=build; build_step "build $m" "$log" "$m" subprojects/shell/andromeda-shell subprojects/shell/andromeda-shell.so subprojects/shell/andromeda-greeter.so ;;
    system | link) base=$m; build_step "build $m" "$log" "$m" ;;
    fake) base=.; build_step "build $m" "$log" "$m" ;;
    *)
      base=$(meson_dir "$m") || { echo "build: unknown module '$m' ($modules)"; exit 2; }
      narrow "build $m" "$log" "$m" app && [ ${#targets[@]} -gt 0 ] && build_step "build $m" "$log" "$m" "${targets[@]}"
      ;;
  esac
  if [ $? -eq 0 ]; then
    echo "build $m: ok (${SECONDS}s) log=$log"
    return 0
  fi
  build_errors "$log" "$base"
  echo "build $m: FAILED log=$log"
  return 1
}

cmd_test() {
  local m=${1:?module} filter=${2:-} log=$tmp-test/${1}.log dir rc out json targets=() suite_args=() need_build=1
  mkdir -p "$tmp-test"
  SECONDS=0
  # meson test runs with --no-rebuild (a rebuild in build/ must go through f7.sh), so build first: what the picked
  # tests need, or for a standalone dir with no filter every target and every test executable.
  if dir=$(meson_dir "$m"); then
    if [ "$dir" = build ]; then
      if ! narrow "test $m: build" "$tmp-test/$m.build.log" "$m" test "$filter"; then
        build_errors "$tmp-test/$m.build.log" "$dir"
        echo "test $m: FAILED (build failed) log=$tmp-test/$m.build.log"
        return 1
      fi
      mapfile -t suite_args < <(python3 tools/build-targets.py suite-args "$dir" "$m")
      # Never fall back to all meson-test-prereq in the shared build dir.
      [ ${#targets[@]} -gt 0 ] || need_build=0
    elif [ -n "$filter" ]; then
      if ! narrow "test $m: build" "$tmp-test/$m.build.log" "$m" test "$filter"; then
        build_errors "$tmp-test/$m.build.log" "$dir"
        echo "test $m: FAILED (build failed) log=$tmp-test/$m.build.log"
        return 1
      fi
      [ ${#targets[@]} -gt 0 ] || targets=(all meson-test-prereq)
    else
      targets=(all meson-test-prereq)
    fi
    if [ "$need_build" -eq 1 ] && ! build_step "test $m: build" "$tmp-test/$m.build.log" "$m" "${targets[@]}"; then
      build_errors "$tmp-test/$m.build.log" "$dir"
      echo "test $m: FAILED (build failed) log=$tmp-test/$m.build.log"
      return 1
    fi
  fi
  full_run=$([ -z "$filter" ] && echo 1 || echo 0)
  if [ "$m" = fake ]; then
    run "test $m" "$log" bash -c "${QUIET_FAKE:?}"
    report_cargo "$m" "$log" $? .
    return
  elif dir=$(cargo_dir "$m"); then
    # $$ keeps tools/build.sh from answering with another session's passed run: the report reads this run's log.
    run "test $m" "$log" tools/build.sh bash -c 'cd "$1" && cargo test --color never ${2:+"$2"}' _ "$dir" "$filter" "$$"
    report_cargo "$m" "$log" $? "$dir"
    return
  elif dir=$(meson_dir "$m"); then
    # A logbase per run keeps a parallel meson test in the same dir from overwriting this run's results.
    run "test $m" "$log" meson test -C "$dir" --no-rebuild --logbase "quiet-$$" "${suite_args[@]}" ${filter:+"$filter"}
    rc=$?
    json=$dir/meson-logs/quiet-$$.json
    if [ ! -s "$json" ]; then
      fallback "$log"
      echo "test $m: FAILED (no test ran) log=$log"
      return 1
    fi
    out=$(parse_meson "$json")
    rm -f "$dir/meson-logs/quiet-$$".{json,txt,junit.xml}
  else
    echo "test: unknown module '$m' ($modules)"
    exit 2
  fi
  summarize "$m" "$log" "$rc" "$out" "$dir"
}

# report-cargo <module> <log> <rc> <base>: the summary of a cargo test run.
report_cargo() {
  local m=$1 log=$2 rc=$3 base=$4
  if [ "$rc" -ne 0 ] && ! grep -q '^test result: ' "$log"; then
    parse_build "$log" "$base" | grep . || fallback "$log"
    echo "test $m: FAILED (no test ran) log=$log"
    return 1
  fi
  summarize "$m" "$log" "$rc" "$(parse_cargo "$log" "$base")" "$base"
}

# ledger <module> <test>: kind, since and reason (tab-separated) of the test's line in the known-failing ledger; fails with no line.
ledger() {
  [ -f "$ledger_file" ] || return 1
  awk -F'\t' -v m="$1" -v t="$2" '
    $1 == m && $2 == t && $3 ~ /^(flaky|env|broken)$/ && $5 != "" { print $3 "\t" $4 "\t" $5; found = 1; exit }
    END { exit !found }' "$ledger_file"
}

# summarize <module> <log> <rc> <parsed> <base>: failing tests (ledger hits as "known"), the errors of a failed run with no
# failing test, the count. Result 0 when every failing test has a ledger line.
summarize() {
  local m=$1 log=$2 rc=$3 out=$4 base=$5 count line name hit kind since reason failed listed=0 known=0 names=
  count=$(tail -n 1 <<< "$out")
  while IFS= read -r line; do
    listed=$((listed + 1))
    name=${line%%: *}
    names+=$name$'\n'
    if hit=$(ledger "$m" "$name"); then
      known=$((known + 1))
      IFS=$'\t' read -r kind since reason <<< "$hit"
      echo "known ($kind, since $since): $name: $reason"
    else
      echo "$line"
    fi
  done < <(sed '$d' <<< "$out")
  if [ "$rc" -ne 0 ] && [[ $count == *" 0 failed" ]]; then
    parse_build "$log" "$base" | grep . || fallback "$log"
  fi
  if [ "${full_run:-0}" -eq 1 ] && [ -f "$ledger_file" ]; then
    awk -F'\t' -v m="$m" -v file="$ledger_file" -v names="$names" '
      BEGIN { n = split(names, a, "\n"); for (i = 1; i <= n; i++) failing[a[i]] = 1 }
      $1 == m && $3 == "broken" && !($2 in failing) { print "ledger: " $2 " did not fail: delete its line in " file }
    ' "$ledger_file"
  fi
  failed=${count##*, }
  failed=${failed% failed}
  if [ "$known" -eq 0 ]; then
    echo "test $m: $count log=$log"
    return $((rc != 0))
  fi
  echo "test $m: ${count%%,*}, $((failed - known)) failed, $known known-failing log=$log"
  # A count above the listed names means a failure this summary could not name.
  return $((rc != 0 && (known != listed || failed != listed)))
}

module_dirs() {
  case $1 in
    compositor) echo compositor protocol ;;
    shell) echo shell andromeda-ui andromeda-services protocol ;;
    portal) echo portal protocol ;;
    files | player | viewer | editor) echo "apps/$1" andromeda-preview andromeda-app-kit andromeda-services andromeda-ui protocol ;;
    markup) echo "apps/$1" libdesk-markup andromeda-app-kit andromeda-services andromeda-ui protocol ;;
    andromeda-app-kit) echo andromeda-app-kit andromeda-services andromeda-ui protocol motion ;;
    andromeda-preview) echo andromeda-preview andromeda-app-kit andromeda-services andromeda-ui protocol motion ;;
    indexer) echo indexer ;;
    system | link) echo "$1" ;;
    fake) echo "${QUIET_FAKE_SRC:?}" ;;
    *) is_app "$1" && echo "apps/$1" andromeda-app-kit andromeda-services andromeda-ui protocol ;;
  esac
}

out_dir() {
  case $1 in
    system | link) echo "$1/target/debug" ;;
    fake) echo "$QUIET_FAKE_SRC/build" ;;
    *) meson_dir "$1" ;;
  esac
}

# src-stamp <dirs...>: index entries, working-tree diff and untracked file contents. Git runs inside each dir: link is a submodule.
src_stamp() {
  local d
  for d; do
    echo "== $d"
    git -C "$d" ls-files -s -- .
    git -C "$d" diff HEAD -- . 2> /dev/null
    (cd "$d" && git ls-files -z -o --exclude-standard -- . | xargs -0 -r sha1sum)
  done
}

# out-stamp <module> [build|test]: the build dir's options and the module's outputs with mtimes. Fails with no build dir.
out_stamp() {
  local d
  d=$(out_dir "$1") && [ -d "$d" ] || return 1
  sha1sum "$d/meson-info/intro-buildoptions.json" 2> /dev/null
  # The shared build/ hashes only this module's targets and transitive deps, not build.ninja or other modules.
  if [ "$d" = build ]; then
    [ -f "$d/meson-info/intro-targets.json" ] && [ -f "$d/meson-info/intro-tests.json" ] || return 1
    python3 tools/build-targets.py stamp "$d" --module "$1" --kind "${2:-test}"
    return
  fi
  stat -c '%n %Y' "$d/build.ninja" 2> /dev/null
  # Cargo's build/ and incremental/ hold no outputs the tests use.
  find "$d" -maxdepth "$([ -f "$d/build.ninja" ] && echo 99 || echo 2)" -path "$d/meson-logs" -prune -o -type f -perm -u+x \
    -printf '%P %T@\n' 2> /dev/null | sort
}

# stamp <source hash> <module> [build|test]: the source hash with the module's current outputs; fails with no build dir.
stamp() {
  local o
  o=$(out_stamp "$2" "${3:-test}") || return 1
  printf '%s\n%s\n' "$1" "$o" | sha256sum | cut -d' ' -f1
}

# record-green <module>: with no uncommitted change in the module's dirs, HEAD becomes the module's green record.
record_green() {
  local dirs d
  dirs=$(module_dirs "$1")
  # shellcheck disable=SC2086 # dirs is a word list
  set -- "$1" $dirs
  for d in "${@:2}"; do
    [ -z "$(git -C "$d" status --porcelain -- . 2> /dev/null)" ] || return 0
  done
  git -C "$2" update-ref "refs/green/$1" HEAD 2> /dev/null
}

# green-of <module>: the commit of the module's green record; fails with none.
green_of() {
  local dirs
  dirs=$(module_dirs "$1")
  git -C "${dirs%% *}" rev-parse -q --verify "refs/green/$1^{commit}" 2> /dev/null
}

# uncommitted <module>: the module's files with an uncommitted change.
uncommitted() {
  local d
  for d in $(module_dirs "$1"); do git -C "$d" status --porcelain -- . | cut -c4-; done
}

# delta <module> <commit>: the module's files that differ from the commit, uncommitted and untracked ones included.
delta() {
  local d
  {
    for d in $(module_dirs "$1"); do git -C "$d" diff --name-only "$2" -- .; done
    uncommitted "$1"
  } | sort -u
}

# baseline <module>: what differs in the module's dirs from its green record, so a failure needs no rerun on another tree.
baseline() {
  local m=$1 d green files commits
  if ! green=$(green_of "$m"); then
    echo "baseline: $m has no green record; a full 'just test $m' pass on a clean tree writes one"
    return
  fi
  files=$(delta "$m" "$green")
  if [ -z "$files" ]; then
    echo "baseline: $m was green at ${green:0:9} and no file of it differs now: environment or flaky." \
      "Run it once more with --force; when it passes, add the test to $ledger_file"
    return
  fi
  commits=$(for d in $(module_dirs "$m"); do git -C "$d" log --format=%h "$green..HEAD" -- .; done | awk '!seen[$0]++')
  echo "baseline: $m was green at ${green:0:9}. Differs now in $(wc -l <<< "$files") files ($(head -n 6 <<< "$files" | xargs));" \
    "commits since: $(xargs <<< "${commits:-none}"); uncommitted: $(uncommitted "$m" | xargs -r | grep . || echo none)"
}

# check: tests each module that differs from its green record or has none; a module with no difference is not built.
cmd_check() {
  local m green rc=0
  for m in $modules; do
    if [ "$m" = link ] && [ ! -e link/.git ]; then
      echo "test link: skipped (the submodule is not checked out)"
    elif green=$(green_of "$m") && [ -z "$(delta "$m" "$green")" ]; then
      echo "test $m: green at ${green:0:9}, no file differs"
    else
      cached test "$m" || rc=1
    fi
  done
  return "$rc"
}

# cached <build|test> <args...>: prints the saved summary when the sources and the build dir did not change since the last
# run of the same command. --force reruns. Only results 0 and 1 are saved. The outputs are stamped after the run, as the
# run left them, so a run that rebuilt something still lets the next identical run reuse it.
cached() {
  local kind=$1 force=0 a args=() m dirs state src now out rc
  shift
  for a; do
    case $a in --force) force=1 ;; '') ;; *) args+=("$a") ;; esac
  done
  m=${args[0]:-}
  dirs=$(module_dirs "$m")
  [ -n "$dirs" ] || { "cmd_$kind" "${args[@]}"; return; }
  state=$tmp-$kind/$m.last
  # shellcheck disable=SC2086 # dirs is a word list
  src=$({
    echo "$kind ${args[*]} ${QUIET_FAKE:-}"
    [ ! -f "$ledger_file" ] || sha1sum "$ledger_file"
    src_stamp $dirs
  } | sha256sum | cut -d' ' -f1)
  if [ "$force" -eq 0 ] && now=$(stamp "$src" "$m" "$kind") && [ "$(head -n 1 "$state" 2> /dev/null)" = "$now" ]; then
    tail -n +3 "$state" | sed 's/^/cached: /'
    rc=$(sed -n 2p "$state")
  else
    mkdir -p "${state%/*}"
    out=$(mktemp)
    "cmd_$kind" "${args[@]}" | tee "$out"
    rc=${PIPESTATUS[0]}
    rm -f "$state"
    if [ "$rc" -le 1 ] && now=$(stamp "$src" "$m" "$kind"); then
      { echo "$now"; echo "$rc"; grep -v ': still running (' "$out"; } > "$state.tmp" && mv "$state.tmp" "$state"
    fi
    rm -f "$out"
  fi
  if [ "$rc" -eq 1 ]; then
    baseline "$m"
  elif [ "$rc" -eq 0 ] && [ "$kind" = test ] && [ "${#args[@]}" -eq 1 ]; then
    record_green "$m"
  fi
  return "$rc"
}

case ${1:-} in
  build) cached build "${@:2}" ;;
  test) cached test "${@:2}" ;;
  check) cmd_check ;;
  configure) configure "${2:?module}" ;;
  dir) if d=$(meson_dir "${2:-}"); then echo "meson $d"; elif d=$(cargo_dir "${2:-}"); then echo "cargo $d"; fi ;;
  modules) echo "$modules" ;;
  parse-build) parse_build "$2" "$3" ;;
  parse-meson) parse_meson "$2" ;;
  parse-cargo) parse_cargo "$2" "$3" ;;
  report-meson)
    json=$3 log=$4 rc=$5
    [ -s "$json" ] || { fallback "$log"; echo "test $2: FAILED (no test ran) log=$log"; exit 1; }
    out=$(parse_meson "$json")
    full_run=1 summarize "$2" "$log" "$rc" "$out" "${6:-.}"
    ;;
  report-cargo) report_cargo "$2" "$3" "$4" "$5" ;;
  *) echo "usage: tools/quiet.sh build|test <module> [filter] [--force] | check | configure <module>"; exit 2 ;;
esac
