#!/usr/bin/env bash
# tools/symbols-pack.sh, tools/symbols-check.py and tools/trace-report.py on tiny packages of one program: a report is
# traced to its function and line; a release fails when debug files are missing, belong to another build or hold no lines.
# Needs gcc, objcopy, zstd and eu-addr2line (elfutils).
set -euo pipefail
TOOLS=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
export XDG_CACHE_HOME=$WORK/cache
cd "$WORK"
fail() { echo "FAIL: $*" >&2; exit 1; }

mkdir -p src/compositor/src
printf 'int broken(int *p) {\n  return *p;\n}\nint main() { return broken(0); }\n' > src/compositor/src/a.c
# build DIR CFLAG...: a release build in DIR, the program package and the debug package as makepkg names them.
build() {
  local dir=$1
  shift
  mkdir -p "$dir/p/usr/bin" "$dir/d/usr/lib/debug/usr/bin" "$dir/pkg"
  gcc -O0 "$@" -Wl,--build-id "$WORK/src/compositor/src/a.c" -o "$dir/p/usr/bin/andromeda"
  objcopy --only-keep-debug "$dir/p/usr/bin/andromeda" "$dir/d/usr/lib/debug/usr/bin/andromeda.debug"
  strip "$dir/p/usr/bin/andromeda"
  tar -C "$dir/p" -c usr | zstd -q > "$dir/pkg/andromeda-compositor-git-1:1-1-x86_64.pkg.tar.zst"
  tar -C "$dir/d" -c usr | zstd -q > "$dir/pkg/desktop-git-debug-1:1-1-x86_64.pkg.tar.zst"
}
build good -g
cp -r good lost && rm lost/pkg/desktop-git-debug-*
build other -g -DOTHER -fno-pie -no-pie
cp -r good mixed && cp other/pkg/desktop-git-debug-* mixed/pkg/
build bare

"$TOOLS/symbols-pack.sh" v2026.1.1 good/pkg out > pack.log || fail "a good build: $(cat pack.log)"
grep -q "1 programs and libraries in 1 packages match andromeda-symbols-v2026.1.1-x86_64.tar" pack.log || fail "$(cat pack.log)"
! compgen -G "good/pkg/*-debug-*" > /dev/null || fail "the debug package stays with the packages of the repository"
refused() { # DIR TEXT
  ! "$TOOLS/symbols-pack.sh" v2026.1.1 "$1/pkg" "$1/out" > refused.log 2>&1 || fail "$1: the release goes on"
  grep -q "$2" refused.log || fail "$1: $(cat refused.log)"
}
refused lost "has no debug packages"
refused mixed "usr/bin/andromeda has no debug file"
refused bare "its debug file has no functions or lines"

# A unit without a program has no debug files; one that lost them still stops.
mkdir -p power/pkg power/p/usr/share && echo x > power/p/usr/share/a
tar -C power/p -c usr | zstd -q > "power/pkg/andromeda-power-git-1:1-1-any.pkg.tar.zst"
"$TOOLS/symbols-pack.sh" power-v2026.1.1 power/pkg power/out > pack.log 2>&1 || fail "a unit without a program: $(cat pack.log)"
[[ -d power/out && -z $(ls power/out) ]] || fail "a unit without a program has a tar: $(ls power/out)"

# A unit release keeps its debs with their debug packages, on Debian and on Ubuntu, and nothing of the other units.
mkdir debs
touch debs/andromeda-shell_1_amd64.deb debs/andromeda-shell-dbgsym_1_amd64.deb debs/andromeda-shell-dbgsym_1_amd64.ddeb \
  debs/andromeda-power_1_all.deb debs/andromeda-greeter-dbgsym_1_amd64.deb debs/andromeda-greeter-dbgsym_1_amd64.ddeb
"$TOOLS/deb-only.sh" debs andromeda-shell andromeda-extra
kept=$(cd debs && printf '%s\n' * | LC_ALL=C sort | tr '\n' ' ')
[[ $kept == "andromeda-shell-dbgsym_1_amd64.ddeb andromeda-shell-dbgsym_1_amd64.deb andromeda-shell_1_amd64.deb " ]] || fail "kept: $kept"

# A unit without a PAM file, such as power, builds alone; the others get Debian's stacks.
mkdir -p stage/power/usr/bin
"$TOOLS/deb-pam.sh" stage/*/etc/pam.d/* || fail "a unit without PAM files stopped the build"
mkdir -p stage/shell/etc/pam.d
printf 'auth include system-local-login\nsession include system-login\nauth required pam_unix.so\n' > stage/shell/etc/pam.d/lock
"$TOOLS/deb-pam.sh" stage/*/etc/pam.d/*
[[ $(cat stage/shell/etc/pam.d/lock) == $'@include common-auth\n@include common-session\nauth required pam_unix.so' ]] ||
  fail "$(cat stage/shell/etc/pam.d/lock)"

id=$(readelf -n good/p/usr/bin/andromeda | sed -n 's/.*Build ID: //p')
report() { # MODULES
  printf 'component: andromeda\nversion: v2026.1.1 (gabc)\npid: 1\nsignal: SIGSEGV (11)\nbacktrace:\n'
  printf '#0 0x1000 /usr/bin/andromeda+%s\n#1 0x2000 /usr/lib/libc.so.6+0x10 abort\n%slog:\n10:00 I [a] last line\n' "$offset" "$1"
}
offset=0x$(printf '%x' $((0x$(readelf -sW good/d/usr/lib/debug/usr/bin/andromeda.debug | awk '$8 == "broken" { print $2 }') + 12)))
report "modules:"$'\n'"/usr/bin/andromeda $id"$'\n' > report.txt
"$TOOLS/trace-report.py" --symbols out/andromeda-symbols-v2026.1.1-x86_64.tar report.txt > trace.txt || fail "not traced: $(cat trace.txt)"
grep -q '^#0 broken at compositor/src/a.c:2' trace.txt || fail "$(cat trace.txt)"
grep -qF '#1 abort in /usr/lib/libc.so.6+0x10' trace.txt || fail "$(cat trace.txt)"
grep -q 'last line$' trace.txt || fail "no log: $(cat trace.txt)"

# The one file a user saves holds several reports between its other parts.
{ printf 'Andromeda report\n\n== Summary ==\ncrashes: 2\n\n== Crash reports ==\n--- /c/a.txt\n'; cat report.txt; printf '\n--- /c/b.txt\n'; cat report.txt
  printf '\n== Services ==\nnone\n'; } > saved.txt
"$TOOLS/trace-report.py" --symbols out/andromeda-symbols-v2026.1.1-x86_64.tar saved.txt > trace.txt || fail "saved file: $(cat trace.txt)"
[[ $(grep -c '^#0 broken at compositor/src/a.c:2' trace.txt) == 2 ]] || fail "saved file: $(cat trace.txt)"

# An older report without build IDs is matched by name, and says so.
rm -rf cache
report "" > old.txt
"$TOOLS/trace-report.py" --symbols out/andromeda-symbols-v2026.1.1-x86_64.tar old.txt > trace.txt 2> err.txt || fail "old report: $(cat trace.txt err.txt)"
grep -q '^#0 broken at compositor/src/a.c:2' trace.txt && grep -q "only if it comes from the Arch packages" err.txt || fail "old report: $(cat trace.txt err.txt)"

# Symbols of another build are never used.
rm -rf cache; mkdir -p wrong && tar -cf wrong/s.tar -C other/pkg desktop-git-debug-1:1-1-x86_64.pkg.tar.zst
! "$TOOLS/trace-report.py" --symbols wrong/s.tar report.txt > trace.txt 2> err.txt || fail "traced with wrong symbols: $(cat trace.txt)"
grep -q "no symbols for build $id" err.txt || fail "$(cat err.txt)"
echo "symbols_test: ok"
