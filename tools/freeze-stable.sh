#!/usr/bin/env bash
set -euo pipefail
here=$(dirname "$(realpath "$0")")
mode=$1 system=$2 sha=$3
if [[ $mode == verify && $system == all ]]; then
  exec "$here/repo-publish.sh" apt repo --stable-ready "$sha"
fi
case $mode in promote|rollback) ;; *) exit 2 ;; esac
case $system in
  arch) kind=arch early=repo ;;
  ubuntu) kind=apt early=repo ;;
  debian) kind=apt early=debian ;;
  *) exit 2 ;;
esac
if "$here/repo-publish.sh" "$kind" "$early" "--$mode" "$sha"; then
  message="$system: $mode $sha succeeded"
  status=0
else
  message="$system: $mode $sha failed"
  status=1
fi
echo "$message"
if [[ -n ${GITHUB_STEP_SUMMARY:-} ]]; then echo "$message" >> "$GITHUB_STEP_SUMMARY"; fi
exit "$status"
