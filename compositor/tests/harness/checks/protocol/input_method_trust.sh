#!/usr/bin/env bash
# The input method reads every key, so its manager is privileged: an untrusted copy of input-method-client cannot take
# the keyboard grab, while the trusted one can and receives the key.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly INPUT_METHOD="${ANDROMEDA_INPUT_METHOD_CLIENT:-./build-debug/tests/input-method-client}"
readonly UNTRUSTED_LOG="$ANDROMEDA_RUNTIME_DIR/untrusted-input-method.log"
readonly TRUSTED_LOG="$ANDROMEDA_RUNTIME_DIR/trusted-input-method.log"
readonly KEY_A=30
# Outside the runtime dir: headless starts trust binaries there.
UNTRUSTED_DIR=$(mktemp -d /tmp/untrusted.XXXXXX)
trap 'rm -rf "$UNTRUSTED_DIR"' EXIT
readonly UNTRUSTED="$UNTRUSTED_DIR/untrusted-input-method-client"
cp "$INPUT_METHOD" "$UNTRUSTED"

"$UNTRUSTED" listen-only > "$UNTRUSTED_LOG" 2>&1 &
untrusted_pid=$!
await_log_count "$UNTRUSTED_LOG" '^grabbed$\|missing a required Wayland global$' 1
if grep -q '^grabbed$' "$UNTRUSTED_LOG"; then
  "$ANDROMEDA" seat-key-test tap "$KEY_A" > /dev/null
  await_log_count "$UNTRUSTED_LOG" "^key code=$KEY_A state=1$" 1
  echo "an untrusted client took the input method grab and read a key"
  exit 1
fi
wait "$untrusted_pid" || true

"$INPUT_METHOD" listen-only > "$TRUSTED_LOG" 2>&1 &
await_log_count "$TRUSTED_LOG" '^grabbed$' 1
"$ANDROMEDA" seat-key-test tap "$KEY_A" > /dev/null
await_log_count "$TRUSTED_LOG" "^key code=$KEY_A state=1$" 1

echo "only a trusted client can take the input method grab"
