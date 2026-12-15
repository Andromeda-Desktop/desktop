#!/usr/bin/env bash
# Re-runs the failed jobs of a completed run when none of them got a runner (hosted capacity, mostly macOS arm64): such
# a job ends with no steps. Up to 3 attempts. Prints "rerun" when it started one.
#   tools/rerun-unacquired.sh RUN_ID
set -euo pipefail
id=$1
unacquired=$(gh run view "$id" --json status,attempt,jobs --jq '.status == "completed" and .attempt < 3
  and ([.jobs[] | select(.conclusion != "success" and .conclusion != "skipped")] | length > 0 and all(.steps | length == 0))')
if [[ $unacquired == true ]]; then
  gh run rerun "$id" --failed
  echo rerun
fi
