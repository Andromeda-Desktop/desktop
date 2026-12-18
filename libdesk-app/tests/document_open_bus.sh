#!/usr/bin/env bash
# Admit only the fixture service on a private bus, not installed desktop services.
set -euo pipefail
scratch=$(mktemp -d /tmp/andromeda-document-open.XXXXXX)
trap 'rm -rf "$scratch"' EXIT
mkdir "$scratch/services"
# The fixture binary may live under a checkout path with spaces. The service sees
# a simple path while Bash applies shell quoting only to the known test binary.
{
  printf '#!/usr/bin/env bash\n'
  printf '%q --document-open-service\n' "$1"
  printf 'printf "%%s\\n" "$?" > %q\n' "$scratch/peer.exit"
} > "$scratch/run-peer"
cat > "$scratch/services/dev.andromeda.DocumentOpenTest.service" <<EOF
[D-BUS Service]
Name=dev.andromeda.DocumentOpenTest
Exec=/bin/bash $scratch/run-peer
EOF
sed "/<type>session<\\/type>/a\\  <servicedir>$scratch/services</servicedir>" \
  "$(dirname "$0")/isolated-bus.conf" > "$scratch/bus.conf"
dbus-run-session --config-file="$scratch/bus.conf" -- bash -euc '
  "$1" --document-open-client
  # The client got its Finish reply, not proof the service finished joining its
  # event loop. Keep the bus alive until the activated process has exited.
  for (( i = 0; i < 100; ++i )); do
    if [[ -s $2 ]]; then
      read -r rc < "$2"
      if [[ $rc == 0 ]]; then exit 0; fi
      echo "document Open service exited $rc" >&2
      exit 1
    fi
    sleep 0.05
  done
  echo "document Open service did not exit on the private bus" >&2
  exit 1
' _ "$1" "$scratch/peer.exit"
