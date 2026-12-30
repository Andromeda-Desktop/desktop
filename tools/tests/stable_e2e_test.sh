#!/usr/bin/env bash
set -euo pipefail
find_run=$(cd "$(dirname "$0")/.." && pwd)/stable-e2e.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export PATH=$work:$PATH GITHUB_REPOSITORY=test/desktop SHA=1111111111111111111111111111111111111111
cat > "$work/gh" <<'SH'
#!/usr/bin/env bash
set -euo pipefail
[[ $1 == api ]]
case $* in
  *"/artifacts?name=e2e-complete-$SHA&"*) if [[ -n ${PROOF:-} ]]; then echo 17; fi ;;
  *'/runs/17')
    jq -n --arg branch "$PROOF" '{event:"workflow_dispatch", repository:{full_name:"test/desktop"},
      head_repository:{full_name:"test/desktop"}, path:".github/workflows/promote-stable.yml", head_branch:$branch,
      status:"completed", conclusion:"failure"}' ;;
  *"/workflows/e2e.yml/runs?head_sha=$SHA&event=workflow_dispatch&status=success&"*)
    if [[ -n ${HISTORICAL:-} ]]; then echo 43; fi ;;
  *'/runs/43/jobs?'*) echo 64 ;;
  *'/jobs/64/logs')
    if [[ $HISTORICAL == expired ]]; then exit 1; fi
    names=
    if [[ $HISTORICAL == named ]]; then names=dock_basic; fi
    printf '2000-01-01T00:00:00Z ##[group]Run UBUNTU_BUILD_CPUS=...\n'
    printf '2000-01-01T00:00:00Z \033[36;1m  NAMES: %s\033[0m\r\n' "$names"
    printf '2000-01-01T00:00:00Z ##[endgroup]\n' ;;
  *) exit 1 ;;
esac
SH
chmod +x "$work/gh"

[[ $(PROOF=main "$find_run" "$SHA") == 17 ]]
[[ -z $(PROOF=topic "$find_run" "$SHA") ]]
echo 'pass E2E reuses the same-commit proof from a completed promotion on main'
[[ $(HISTORICAL=full "$find_run" "$SHA") == 43 ]]
[[ -z $(HISTORICAL=named "$find_run" "$SHA") ]]
[[ -z $(HISTORICAL=expired "$find_run" "$SHA") ]]
echo 'pass historical E2E reuse requires a verifiable run without chosen names'
