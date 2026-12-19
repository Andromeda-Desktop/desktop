#!/usr/bin/env bash
# Signs every Mach-O in APP; install-name changes broke their old signatures. With MACOS_SIGN_IDENTITY (a release, see
# .github/actions/macos-sign) macOS knows each update by Andromeda's certificate and keeps the app's privacy grants;
# an ad-hoc signature is known by its hash, so every update would lose them. A Mac has codesign, Linux rcodesign.
#   tools/macos/sign.sh APP [BUNDLE...]   BUNDLE: nested apps whose requirement is checked too
set -euo pipefail
app=$1
name=$(basename "$app" .app)
if [ -n "${MACOS_SIGN_IDENTITY:-}" ]; then
  codesign --force --deep --sign "$MACOS_SIGN_IDENTITY" "$app"
  for bundle in "$@"; do
    requirement=$(codesign -d -r- "$bundle" 2>&1)
    [[ $requirement == *"designated => identifier"*" and certificate "* ]] || { echo "sign.sh: $bundle has no certificate requirement: $requirement" >&2; exit 1; }
  done
  echo "sign.sh: $name signed by Andromeda's certificate"
elif command -v rcodesign > /dev/null; then
  rcodesign sign "$app" 2>&1 | grep -c 'signing Mach-O' | sed "s/^/sign.sh: $name: ad-hoc signed Mach-O files: /"
else
  codesign --force --deep --sign - "$app"
  echo "sign.sh: $name ad-hoc signed"
fi
