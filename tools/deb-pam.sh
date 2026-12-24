#!/usr/bin/env bash
# Debian's PAM stacks in staged packages: common-* replace Arch's system-login, system-local-login and system-auth.
# A unit released alone may ship no PAM file: a FILE that does not exist, such as a pattern without a match, is skipped.
#   tools/deb-pam.sh FILE...
set -euo pipefail
for file in "$@"; do
  [[ -f $file ]] || continue
  sed -Ei \
    -e 's/^(account|password|session)\s+include\s+system-login$/@include common-\1/' \
    -e 's/^(auth|account|password|session)\s+include\s+system-(local-login|auth)$/@include common-\1/' "$file"
done
