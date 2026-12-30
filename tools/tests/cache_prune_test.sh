#!/usr/bin/env bash
# Checks tools/cache-prune.sh grouping and deletion for ccache-* and rust-pkg-* keys with a mock gh.
set -euo pipefail
tool=$(cd "$(dirname "$0")/.." && pwd)/cache-prune.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mkdir -p "$tmp/bin"
export PATH=$tmp/bin:$PATH GITHUB_REPOSITORY=org/repo CALLS=$tmp/calls

cat > "$tmp/bin/gh" <<'GH'
#!/usr/bin/env bash
set -euo pipefail
if [[ ${1:-} == api && ${2:-} == -X && ${3:-} == DELETE ]]; then
  echo "$4" >> "$CALLS"
  exit 0
fi
url=$3
if [[ $url == *"key=ccache-"* ]]; then
  printf '%s\n' \
    '{"id":1,"key":"ccache-release-arch-10","size_in_bytes":100000000,"created_at":"2026-01-01T00:00:00Z"}' \
    '{"id":2,"key":"ccache-release-arch-20","size_in_bytes":110000000,"created_at":"2026-01-02T00:00:00Z"}' \
    '{"id":3,"key":"ccache-deb-26.04-10","size_in_bytes":90000000,"created_at":"2026-01-01T00:00:00Z"}' \
    '{"id":4,"key":"ccache-deb-26.04-20","size_in_bytes":95000000,"created_at":"2026-01-01T00:00:00Z"}' \
    '{"id":5,"key":"Linux-cargo-abc","size_in_bytes":50000000,"created_at":"2026-01-01T00:00:00Z"}'
elif [[ $url == *"key=rust-pkg-"* ]]; then
  printf '%s\n' \
    '{"id":10,"key":"rust-pkg-arch-aaaaaaaaaaaaaaaa-1111111111111111","size_in_bytes":200000000,"created_at":"2026-01-01T00:00:00Z"}' \
    '{"id":11,"key":"rust-pkg-arch-bbbbbbbbbbbbbbbb-2222222222222222","size_in_bytes":210000000,"created_at":"2026-01-03T00:00:00Z"}' \
    '{"id":12,"key":"rust-pkg-deb-26.04-aaaaaaaaaaaaaaaa-1111111111111111","size_in_bytes":220000000,"created_at":"2026-01-01T00:00:00Z"}' \
    '{"id":13,"key":"rust-pkg-deb-26.04-aaaaaaaaaaaaaaaa-3333333333333333","size_in_bytes":230000000,"created_at":"2026-01-02T00:00:00Z"}' \
    '{"id":14,"key":"rust-pkg-deb-testing-aaaaaaaaaaaaaaaa-1111111111111111","size_in_bytes":240000000,"created_at":"2026-01-01T00:00:00Z"}' \
    '{"id":15,"key":"rust-pkg-malformed","size_in_bytes":1000000,"created_at":"2026-01-01T00:00:00Z"}'
fi
GH
chmod +x "$tmp/bin/gh"

: > "$CALLS"
out=$("$tool" --dry-run)
[[ ! -s $CALLS ]] || { echo "FAIL: dry-run deleted caches" >&2; cat "$CALLS"; exit 1; }
grep -q 'rust-pkg-arch-aaaaaaaaaaaaaaaa-1111111111111111' <<< "$out" || { echo "FAIL: missing old rust arch" >&2; exit 1; }
grep -q 'rust-pkg-deb-26.04-aaaaaaaaaaaaaaaa-1111111111111111' <<< "$out" || { echo "FAIL: missing old rust deb-26.04" >&2; exit 1; }
! grep -q 'rust-pkg-deb-testing-' <<< "$out" || { echo "FAIL: pruned sole deb-testing cache" >&2; exit 1; }
echo "pass dry-run"

: > "$CALLS"
"$tool" > /dev/null
got=$(sort "$CALLS" | tr '\n' ' ')
want="repos/org/repo/actions/caches/1 repos/org/repo/actions/caches/10 repos/org/repo/actions/caches/12 repos/org/repo/actions/caches/3 "
[[ $got == "$want" ]] || { echo "FAIL: got '$got', want '$want'" >&2; exit 1; }
echo "pass deletes only older copies per ccache and rust-pkg group"

cat > "$tmp/bin/gh" <<'GH'
#!/usr/bin/env bash
exit 0
GH
chmod +x "$tmp/bin/gh"
"$tool" > /dev/null
echo "pass empty response"
