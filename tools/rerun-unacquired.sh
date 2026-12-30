#!/usr/bin/env bash
# Re-runs a completed run that did no work: its failed jobs never got a runner (hosted capacity, mostly macOS arm64; such
# a job ends with no steps, after about 15 minutes of waiting), or, with --superseded, a newer push took its place in
# the queue before it started. Up to 20 attempts. Prints "rerun" when it started one.
#   tools/rerun-unacquired.sh RUN_ID [--superseded]
set -euo pipefail
id=$1
idle=$(gh run view "$id" --json status,conclusion,attempt,jobs | jq -r --arg mode "${2:-}" '
  [.jobs[] | select(.conclusion != "success" and .conclusion != "skipped")] as $left |
  if .status != "completed" or .attempt >= 20 or ($left | all(.steps | length == 0) | not) then ""
  elif .conclusion == "cancelled" and $mode == "--superseded" then "all"
  elif ($left | length) > 0 then "failed"
  else "" end')
case $idle in
  all) gh run rerun "$id" ;;
  failed) gh run rerun "$id" --failed ;;
  *) exit 0 ;;
esac
echo rerun
