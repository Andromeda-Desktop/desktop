#!/usr/bin/env bash
# The tests of the Rust crates in andromeda-preview (the helper, the thumbnailer, the PDF engine) and of the engine for
# Word files in andromeda-office, in the build image of
# tools/ubuntu-build.sh. Nothing else on GitHub runs them: meson builds the crates and knows none of their tests.
# Usage: tools/ubuntu-preview-test.sh [ubuntu-version]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=${1:-26.04}
IMAGE=andromeda-preview-test:ubuntu-$VERSION
# The fonts that the pages of the tests are set in, and what makes and plays the clips of the video tests.
docker build -q -t "$IMAGE" - << EOF
FROM andromeda-build:ubuntu-$VERSION
RUN apt-get -o Acquire::Retries=5 update && apt-get install -y -qq --no-install-recommends \
  fonts-dejavu-core fonts-liberation fonts-noto-core ffmpeg gstreamer1.0-plugins-base gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad gstreamer1.0-plugins-ugly gstreamer1.0-libav
EOF
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e CARGO_TARGET_DIR=/tmp/target -e CARGO_PROFILE_DEV_DEBUG=0 \
  -v "$ROOT:/src:ro" -w /src "$IMAGE" bash -c '
    failed=0
    for crate in andromeda-preview/*/Cargo.toml; do
      crate=${crate%/*}
      echo "== ${crate#*/}"
      # Every suite runs, whatever the one before it said. A test that skips says why.
      (cd "$crate" && cargo test --locked --no-fail-fast -- --show-output) || failed=1
    done
    echo "== office"
    (cd andromeda-office && cargo test --locked --no-fail-fast --workspace --lib --tests -- --quiet) || failed=1
    exit "$failed"'
