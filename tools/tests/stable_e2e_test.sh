#!/usr/bin/env bash
set -euo pipefail
find_run=$(cd "$(dirname "$0")/.." && pwd)/stable-e2e.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export PATH=$work:$PATH GITHUB_REPOSITORY=test/desktop SHA=1111111111111111111111111111111111111111
cat > "$work/gh" <<'SH'
#!/usr/bin/env bash
set -euo pipefail
case $1:$2 in
  api:--paginate)
    [[ $3 == *"/artifacts?name=e2e-complete-$SHA&"* ]]
    if [[ ${PROOF:-full} != named ]]; then echo 17; fi ;;
  api:*/runs/17)
    jq -n --arg branch "${BRANCH:-main}" --arg path "${WORKFLOW:-e2e}.yml" --arg head "${HEAD_REPO:-test/desktop}" \
      --arg result "${RESULT:-success}" --arg status "${STATUS:-completed}" '
      {event:"workflow_dispatch", repository:{full_name:"test/desktop"}, head_repository:{full_name:$head},
       path:(".github/workflows/" + $path), head_branch:$branch, status:$status, conclusion:$result, run_attempt:2}' ;;
  run:download)
    [[ $3 == 17 && $7 == "e2e-complete-$SHA" && $8 == -D ]]
    printf '%s %s\n' "${PROOF_SHA:-$SHA}" "${ATTEMPT:-2}" > "$9/e2e-complete" ;;
  *) exit 1 ;;
esac
SH
chmod +x "$work/gh"

[[ $("$find_run" "$SHA") == 17 ]]
reject() {
  if env "$@" "$find_run" "$SHA"; then
    echo "FAIL: accepted $*" >&2
    exit 1
  fi
}
reject RESULT=failure
reject STATUS=in_progress
reject PROOF=named
reject ATTEMPT=1
reject PROOF_SHA=2222222222222222222222222222222222222222
reject WORKFLOW=promote-stable
reject BRANCH=topic
reject HEAD_REPO=fork/desktop
echo 'pass only a full successful E2E run on main for the exact commit and attempt qualifies'
