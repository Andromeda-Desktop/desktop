# Sourced: one run at a time for a shared part of a release, across workflows. An atomic ref create is the lock; it holds
# no pending run back as a concurrency group does, which cancels all waiting runs but one.
#   publish_lock NAME      waits for refs/locks/NAME and takes it; ends the script after 45 min
#   publish_unlock         gives it back; the caller runs it from its EXIT trap
# Env: GH_TOKEN, repo (OWNER/NAME).
publish_lock_ref=
publish_lock_sha=

# A one-file tree: a copy of the run's tree carries workflow files, and once main's differ the workflow token may
# not create a ref to it (HTTP 403).
publish_lock_commit() {
  local tree
  tree=$(gh api "repos/$repo/git/trees" -f 'tree[][path]=lock' -f 'tree[][mode]=100644' -f 'tree[][type]=blob' \
    -f "tree[][content]=run ${GITHUB_RUN_ID:-local}, process $$" -q .sha)
  gh api "repos/$repo/git/commits" -f message="publish lock, run ${GITHUB_RUN_ID:-local}" -f tree="$tree" "$@" -q .sha
}

publish_unlock() {
  [[ -n $publish_lock_sha && $(gh api "repos/$repo/git/ref/$publish_lock_ref" -q .object.sha 2> /dev/null) == "$publish_lock_sha" ]] \
    && gh api -X DELETE "repos/$repo/git/refs/$publish_lock_ref" > /dev/null || true
}

publish_lock() {
  local ref=locks/$1 mine next err held born
  mine=$(publish_lock_commit)
  # 45 min of waits: longer than the 30 min after which a lock is stale (a cancelled run never unlocks), so a waiter
  # takes a dead lock instead of giving up just before it may.
  for _ in $(seq 180); do
    if err=$(gh api "repos/$repo/git/refs" -f ref="refs/$ref" -f sha="$mine" 2>&1 > /dev/null); then
      publish_lock_ref=$ref publish_lock_sha=$mine
      return 0
    fi
    if ! held=$(gh api "repos/$repo/git/ref/$ref" -q .object.sha 2> /dev/null); then
      echo "publish-lock: cannot take or read $ref: $err" >&2
      sleep 15
      continue
    fi
    born=$(gh api "repos/$repo/git/commits/$held" -q .committer.date)
    if (($(date +%s) - $(date -d "$born" +%s) > 1800)); then
      # A child of the dead lock's commit, moved to without force: of two waiters only one gets it.
      next=$(publish_lock_commit -f "parents[]=$held")
      if gh api -X PATCH "repos/$repo/git/refs/$ref" -f sha="$next" -F force=false > /dev/null 2>&1; then
        echo "publish-lock: took the stale lock $ref from $born" >&2
        publish_lock_ref=$ref publish_lock_sha=$next
        return 0
      fi
      continue
    fi
    echo "publish-lock: $ref is held, waiting" >&2
    sleep 15
  done
  echo "::error::publish-lock: $ref still held after 45 min" >&2
  exit 1
}
