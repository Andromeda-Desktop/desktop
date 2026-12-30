#!/usr/bin/env bash
# Re-runs the failed jobs of a completed run when none of them got a runner (hosted capacity, mostly macOS arm64): such
# a job ends with no steps, after about 15 minutes of waiting. Up to 20 attempts. Prints "rerun" when it started one.
#   tools/rerun-unacquired.sh RUN_ID
set -euo pipefail
id=$1
unacquired=$(gh run view "$id" --json status,attempt,jobs --jq '.status == "completed" and .attempt < 20
  and ([.jobs[] | select(.conclusion != "success" and .conclusion != "skipped")] | length > 0 and all(.steps | length == 0))')
if [[ $unacquired == true ]]; then
  gh run rerun "$id" --failed
  echo rerun
fi
