#!/usr/bin/env bash
# Checks tools/rust-cache.sh: key sensitivity, incomplete cache checks, and workspace trimming.
set -euo pipefail
tool=$(cd "$(dirname "$0")/.." && pwd)/rust-cache.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

pass() { echo "pass $1"; }
fail() { echo "FAIL $1" >&2; exit 1; }

root=$tmp/root
mkdir -p "$root/system" "$root/andromeda-preview/helper" "$root/andromeda-preview/pdf" \
  "$root/andromeda-preview/thumbnailer" "$root/indexer/extract" "$root/pkg" "$root/session/greetd/patches"
for lock in system/Cargo.lock andromeda-preview/helper/Cargo.lock andromeda-preview/pdf/Cargo.lock \
  andromeda-preview/thumbnailer/Cargo.lock indexer/extract/Cargo.lock; do
  printf 'version = 4\n' > "$root/$lock"
done
printf 'source=("desktop::git+x"\n  "greetd::git+https://example.invalid/greetd#commit=aaa111")\n' > "$root/pkg/PKGBUILD"
printf 'patch-1\n' > "$root/session/greetd/patches/0001-a.patch"

get_kv() {
  local out
  out=$("$tool" key "$1" "$root" <<< "$2")
  printf '%s\n' "$out"
}

base=$(get_kv deb-26.04 "rustc 1.97.0")
base_key=$(grep '^key=' <<< "$base")
[[ $base_key =~ ^key=rust-pkg-deb-26\.04-[0-9a-f]{16}-[0-9a-f]{16}$ ]] || fail "key format: $base_key"
[[ $(get_kv deb-26.04 "rustc 1.97.0") == "$base" ]] || fail "key not deterministic"
pass "key format and determinism"

flag_chg=$(get_kv deb-26.04 "rustc 1.97.0 CFLAGS=-O2")
[[ $(grep '^key=' <<< "$flag_chg") != "$base_key" ]] || fail "flags change kept key"
pass "key changes on flag change"

echo '[[package]]' >> "$root/system/Cargo.lock"
lock_chg=$(get_kv deb-26.04 "rustc 1.97.0")
[[ $(grep '^key=' <<< "$lock_chg") != "$base_key" ]] || fail "lock change kept key"
base=$lock_chg base_key=$(grep '^key=' <<< "$base")
pass "key changes on Cargo.lock change"

sed -i 's/aaa111/bbb222/' "$root/pkg/PKGBUILD"
pin_chg=$(get_kv deb-26.04 "rustc 1.97.0")
[[ $(grep '^key=' <<< "$pin_chg") != "$base_key" ]] || fail "greetd pin change kept key"
base=$pin_chg base_key=$(grep '^key=' <<< "$base")
pass "key changes on greetd commit pin change"

printf 'patch-2\n' > "$root/session/greetd/patches/0001-a.patch"
patch_chg=$(get_kv deb-26.04 "rustc 1.97.0")
[[ $(grep '^key=' <<< "$patch_chg") != "$base_key" ]] || fail "greetd patch change kept key"
pass "key changes on greetd patch change"

if "$tool" key deb-26.04 "$root" < /dev/null 2> /dev/null; then fail "empty flags accepted"; fi
if "$tool" key bad/distro "$root" <<< "rustc 1.97.0" 2> /dev/null; then fail "invalid distro accepted"; fi
pass "key rejects empty flags and invalid distro"

"$tool" check "$tmp/missing"
mkdir -p "$tmp/empty"
"$tool" check "$tmp/empty"
[[ -d $tmp/empty ]] || fail "check deleted empty dir"

mkdir -p "$tmp/valid/release/.fingerprint" "$tmp/valid/release/build" "$tmp/valid/release/deps"
"$tool" check "$tmp/valid"
[[ -d $tmp/valid/release/deps ]] || fail "check deleted valid dir"

mkdir -p "$tmp/partial/release/.fingerprint" "$tmp/partial/release/build"
"$tool" check "$tmp/partial" 2> /dev/null
[[ ! -e $tmp/partial ]] || fail "check kept partial dir"

mkdir -p "$tmp/sym/release/.fingerprint" "$tmp/sym/release/build"
ln -s /tmp "$tmp/sym/release/deps"
"$tool" check "$tmp/sym" 2> /dev/null
[[ ! -e $tmp/sym ]] || fail "check kept symlinked deps dir"
pass "check handles missing, empty, valid, partial and symlinked dirs"

lock=$tmp/Cargo.lock
cat > "$lock" <<'TOML'
version = 4

[[package]]
name = "my-app"
version = "0.1.0"

[[package]]
name = "serde"
version = "1.0.0"
source = "registry+https://github.com/rust-lang/crates.io-index"

[[package]]
name = "foo-sys"
version = "0.5.0"
source = "registry+https://github.com/rust-lang/crates.io-index"
TOML

t=$tmp/target
mkdir -p "$t/debug" "$t/release/incremental" "$t/release/examples"
h_ext=1111111111111111
h_sys=2222222222222222
h_sys_run=3333333333333333
h_loc=4444444444444444
h_old=5555555555555555
mkdir -p "$t/release/.fingerprint/serde-$h_ext" \
  "$t/release/.fingerprint/foo-sys-$h_sys" \
  "$t/release/.fingerprint/foo-sys-$h_sys_run" \
  "$t/release/.fingerprint/my-app-$h_loc" \
  "$t/release/.fingerprint/old-crate-$h_old"
mkdir -p "$t/release/build/foo-sys-$h_sys" \
  "$t/release/build/foo-sys-$h_sys_run/out" \
  "$t/release/build/my-app-$h_loc" \
  "$t/release/build/old-crate-$h_old"
mkdir -p "$t/release/deps"
touch "$t/release/my-app" "$t/release/my-app.d" \
  "$t/release/.fingerprint/serde-$h_ext/lib-serde" \
  "$t/release/build/foo-sys-$h_sys/build-script-build" \
  "$t/release/build/foo-sys-$h_sys_run/out/gen.rs" \
  "$t/release/deps/libserde-$h_ext.rlib" \
  "$t/release/deps/libserde-$h_ext.rmeta" \
  "$t/release/deps/serde-$h_ext.d" \
  "$t/release/deps/libfoo_sys-$h_sys.rlib" \
  "$t/release/deps/custom_bin-$h_loc" \
  "$t/release/deps/libmy_app-$h_loc.rlib" \
  "$t/release/deps/libold_crate-$h_old.rlib" \
  "$t/release/deps/orphan.rlib"
ln -s /etc/passwd "$t/release/deps/libserde-$h_ext.so"

"$tool" trim "$t" "$lock" > "$tmp/trim.log"
[[ ! -e $t/debug && ! -e $t/release/incremental && ! -e $t/release/examples && ! -e $t/release/my-app ]] || fail "trim left non-cache dirs or bins"
[[ -d $t/release/.fingerprint/serde-$h_ext && -d $t/release/.fingerprint/foo-sys-$h_sys && -d $t/release/.fingerprint/foo-sys-$h_sys_run ]] || fail "trim dropped ext fingerprints"
[[ ! -e $t/release/.fingerprint/my-app-$h_loc && ! -e $t/release/.fingerprint/old-crate-$h_old ]] || fail "trim kept local or removed fingerprints"
[[ -f $t/release/build/foo-sys-$h_sys/build-script-build && -f $t/release/build/foo-sys-$h_sys_run/out/gen.rs ]] || fail "trim dropped ext build outputs"
[[ ! -e $t/release/build/my-app-$h_loc && ! -e $t/release/build/old-crate-$h_old ]] || fail "trim kept local or removed build outputs"
[[ -f $t/release/deps/libserde-$h_ext.rlib && -f $t/release/deps/libserde-$h_ext.rmeta && -f $t/release/deps/serde-$h_ext.d && -f $t/release/deps/libfoo_sys-$h_sys.rlib ]] || fail "trim dropped ext deps"
[[ ! -e $t/release/deps/custom_bin-$h_loc && ! -e $t/release/deps/libmy_app-$h_loc.rlib && ! -e $t/release/deps/libold_crate-$h_old.rlib && ! -e $t/release/deps/orphan.rlib && ! -L $t/release/deps/libserde-$h_ext.so ]] || fail "trim kept local, removed, orphan or symlinked deps"
pass "trim keeps external artifacts and drops local, removed, incremental, orphan and symlinked entries"

dd if=/dev/zero of="$t/release/deps/libserde-$h_ext.rlib" bs=1000 count=2000 status=none
"$tool" trim --max-mb 3 "$t" "$lock" > /dev/null
if "$tool" trim --max-mb 1 "$t" "$lock" > /dev/null 2> /dev/null; then fail "max-mb did not reject oversized cache"; fi
pass "trim enforces --max-mb"

"$tool" trim "$tmp/no-such-target" "$lock" > /dev/null
if "$tool" trim "$t" "$tmp/missing.lock" 2> /dev/null; then fail "trim accepted missing lockfile"; fi
pass "trim handles missing target and rejects missing lockfile"
