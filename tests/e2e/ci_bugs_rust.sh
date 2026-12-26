#!/usr/bin/env bash
# Only on this test branch: format, clippy and unit tests of the Rust crates that the joined fixes touch, on GitHub.
set -euo pipefail
export PATH=/usr/lib/rust-1.97/bin:$PATH
cd "$(dirname "$0")/../../system"
crates=(-p andromeda-fileops -p andromeda-system -p andromeda-update-helper)
failed=0
cargo clippy "${crates[@]}" --all-targets -- -D warnings || { echo "FAIL clippy"; failed=1; }
cargo test --no-fail-fast "${crates[@]}" || { echo "FAIL cargo test"; failed=1; }
exit "$failed"
