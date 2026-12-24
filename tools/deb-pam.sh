#!/usr/bin/env bash
# Debian's PAM stacks in staged packages: common-* replace Arch's system-login, system-local-login and system-auth.
# A unit released alone may ship no PAM file.
#   tools/deb-pam.sh DIR   (DIR holds one staged root per package)
set -euo pipefail
shopt -s nullglob
pams=("${1:?usage: $0 DIR}"/*/etc/pam.d/*)
[[ ${#pams[@]} -gt 0 ]] || exit 0
sed -Ei \
  -e 's/^(account|password|session)\s+include\s+system-login$/@include common-\1/' \
  -e 's/^(auth|account|password|session)\s+include\s+system-(local-login|auth)$/@include common-\1/' "${pams[@]}"
