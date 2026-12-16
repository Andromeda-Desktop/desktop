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
  printf 'exec %q --document-open-service\n' "$1"
} > "$scratch/run-peer"
cat > "$scratch/services/dev.andromeda.DocumentOpenTest.service" <<EOF
[D-BUS Service]
Name=dev.andromeda.DocumentOpenTest
Exec=/bin/bash $scratch/run-peer
EOF
sed "/<type>session<\\/type>/a\\  <servicedir>$scratch/services</servicedir>" \
  "$(dirname "$0")/isolated-bus.conf" > "$scratch/bus.conf"
dbus-run-session --config-file="$scratch/bus.conf" -- "$1" --document-open-client
