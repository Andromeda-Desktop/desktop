#!/usr/bin/env bash
# Usage: tools/tests/player_package_test.sh andromeda-player.deb libmpv2.deb
set -euo pipefail

player=${1:?expected the Player deb}
library=${2:?expected the mpv shared library deb}
[[ $(dpkg-deb -f "$player" Package) == andromeda-player ]]
[[ $(dpkg-deb -f "$player" Architecture) == "$(dpkg-deb -f "$library" Architecture)" ]]
owner=$(dpkg-deb -f "$library" Package)
dpkg-deb --fsys-tarfile "$library" | tar tf - | grep -E '/libmpv\.so\.2$' > /dev/null
if ! dpkg-deb -f "$player" Depends | tr ',' '\n' | awk '{print $1}' | grep -Fx "$owner" > /dev/null; then
  echo "Player does not require $owner, the provider of libmpv.so.2" >&2
  exit 1
fi
echo "Player requires $owner"
