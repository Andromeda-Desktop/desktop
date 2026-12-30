#!/usr/bin/env bash
# Which commit of main tools/release-ready.sh gives free, in a small repository and with a list of runs in place of
# GitHub. Needs git and jq.
set -euo pipefail
tools=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
export RUNS=$work/runs PATH=$work/bin:$PATH
mkdir -p "$work/bin" "$work/repo/tools" "$work/repo/.github/workflows"
cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env bash
if [[ "$1 $2" == "run list" ]]; then jq -s . "$RUNS"; else echo "$*" >> "$RUNS.asked"; fi
GH
chmod +x "$work/bin/gh"
cd "$work/repo"
cp "$tools/release-ready.sh" tools/
printf '#!/usr/bin/env bash\necho "$*" >> %s/reruns\n[[ ! -f %s/noroom ]] || echo rerun\n' "$work" "$work" > tools/rerun-unacquired.sh
chmod +x tools/*.sh
for name in check-packages check-a check-b; do echo "name: $name" > ".github/workflows/$name.yml"; done
git init -q -b main .
git remote add origin "$work/repo"
commit() { echo "$1" > "$2"; git add -A; git commit -qm "$1"; git rev-parse HEAD; }
released=$(commit released code)
git tag v2026.1.1
one=$(commit one code) two=$(commit two code) three=$(commit three code)
n=0
runs() { # <commit> <workflow> <status> [conclusion] ...
  : > "$RUNS"
  while (($#)); do
    n=$((n + 1))
    jq -n --argjson id "$n" --arg sha "$1" --arg name "$2" --arg status "${3%%/*}" --arg end "${3#*/}" \
      '{databaseId: $id, workflowName: $name, status: $status, conclusion: (if $status == "completed" then $end else "" end),
        headSha: $sha, createdAt: "2026-01-01T00:00:00Z"}' >> "$RUNS"
    shift 3
  done
}
expect() { # <what> <commit or nothing>
  local got
  got=$(tools/release-ready.sh 2> "$work/why")
  [[ $got == "$2" ]] || { echo "FAIL: $1: got '$got', not '$2'"; cat "$work/why"; exit 1; }
  echo "pass $1"
}
ok=completed/success gone=completed/cancelled bad=completed/failure
runs "$one" check-packages $ok "$one" check-a $ok "$one" check-b $ok
expect "a commit that passed everything" "$one"
runs "$one" check-packages $ok "$one" check-a $ok "$one" check-b $ok \
  "$two" check-packages $gone "$two" check-a $ok "$two" check-b $gone \
  "$three" check-packages in_progress/ "$three" check-a queued/ "$three" check-b queued/
expect "a later merge does not push it back" "$one"
runs "$one" check-packages $ok "$one" check-a $ok "$one" check-b $ok \
  "$three" check-packages $ok "$three" check-a $ok "$three" check-b $ok
expect "the newest one goes first" "$three"
runs "$released" check-b $ok "$one" check-packages $ok "$one" check-a $ok
expect "a check that a push does not touch speaks from an earlier commit" "$one"
runs "$released" check-b $bad "$one" check-packages $ok "$one" check-a $ok
expect "also when it failed there" ""
runs "$one" check-packages $ok "$one" check-a $ok "$one" check-b $bad "$three" check-b $ok
expect "a later pass does not speak for an earlier commit" ""
runs "$one" check-packages $ok "$one" check-a $ok "$one" check-b $bad
touch "$work/noroom"
expect "a check without a runner is asked again" ""
grep -q requeued "$work/why" || { echo "FAIL: the re-run was not seen"; exit 1; }
runs "$one" check-packages $ok "$one" check-a $ok "$one" check-b $gone \
  "$two" check-packages $ok "$two" check-a $gone "$two" check-b $ok
rm "$work/reruns"
expect "a check that a newer push took out of the queue is asked again" ""
[[ $(cat "$work/reruns") == "$((n - 1)) --superseded" ]] || { echo "FAIL: re-runs asked: $(cat "$work/reruns")"; exit 1; }
rm "$work/noroom"
runs "$one" check-a $ok "$one" check-b $ok
expect "a commit without packages" ""
runs "$released" check-packages $ok "$released" check-a $ok "$released" check-b $ok
expect "a commit that is released already" ""
words=$(commit words README.md)
git tag v2026.1.2 "$three"
runs "$words" check-packages $ok "$words" check-a $ok "$words" check-b $ok
expect "a commit that changed no shipped file" ""
