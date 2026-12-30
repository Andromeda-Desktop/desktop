#!/usr/bin/env bash
# Checks the outcome line and exit code of tools/verify.sh for a feature whose test passes, fails, cannot run on this
# machine, is not part of the module's suite, or is not named at all. quiet.sh and the feature map are stand-ins; the paths are real repo files.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/meson-info"
cat > "$tmp/map.toml" << 'EOF'
[[feature]]
name = "called by a test"
build = "shell"
test = "tools/where.sh"
[[feature]]
name = "failing test"
build = "shell"
test = "bad"
[[feature]]
name = "script no test calls"
build = "shell"
test = "tools/tests/map_test.sh"
[[feature]]
name = "folder of another module"
build = "shell"
test = "tools/tests"
[[feature]]
name = "nothing named"
build = "shell"
test = ""
EOF
# An E2E script is named by its path under tests/e2e; this one lives in the temporary folder.
printf '#!/usr/bin/env bash\necho "no test device here"\nexit 77\n' > "$tmp/skip.sh"
cat >> "$tmp/map.toml" << EOF
[[feature]]
name = "cannot run here"
build = "shell"
test = "tests/e2e/$(realpath --relative-to="$root/tests/e2e" "$tmp")/skip.sh"
EOF
cat > "$tmp/meson-info/intro-tests.json" << EOF
[{"name": "where-check", "cmd": ["/usr/bin/bash", "$root/tools/where.sh"], "depends": []},
 {"name": "bad", "cmd": ["$tmp/bad"], "depends": []},
 {"name": "read_aloud", "cmd": ["$tmp/test-core-accessibility", "read_aloud"], "depends": ["group@exe"]},
 {"name": "voice_typing", "cmd": ["$tmp/test-core-accessibility", "voice_typing"], "depends": ["group@exe"]},
 {"name": "test_symbol_clashes", "cmd": ["/usr/bin/python3", "andromeda-ui/tests/test_symbol_clashes.py", "$tmp/test-core-accessibility"], "depends": ["group@exe"]},
 {"name": "photo_rule", "cmd": ["$tmp/test-photos", "photo_rule"], "depends": ["photos@exe"]},
 {"name": "exif_date", "cmd": ["$tmp/test-photos", "exif_date"], "depends": ["photos@exe"]}]
EOF
cat > "$tmp/meson-info/intro-targets.json" << EOF
[{"id": "group@exe", "name": "test-core-accessibility", "filename": ["$tmp/test-core-accessibility"],
  "target_sources": [{"sources": ["$root/shell/tests/read_aloud_test.cpp", "$root/shell/tests/voice_typing_test.cpp"]}]},
 {"id": "photos@exe", "name": "test-photos", "filename": ["$tmp/test-photos"],
  "target_sources": [{"sources": ["$root/apps/files/tests/photo_rule_test.cpp", "$root/apps/files/tests/exif_date_test.cpp"]}]}]
EOF
cat >> "$tmp/map.toml" << 'EOF'
[[feature]]
name = "one test in a group"
build = "shell"
test = "shell/tests/read_aloud_test.cpp"
[[feature]]
name = "one test in a group of an app"
build = "files"
test = "apps/files/tests/photo_rule_test.cpp"
[[feature]]
name = "folder a test comes from"
build = "shell"
test = "shell/tests"
[[feature]]
name = "folder no test comes from"
build = "shell"
test = "shell/data"
EOF
cat > "$tmp/quiet.sh" << EOF
#!/usr/bin/env bash
case \$1 in
  dir) echo "meson $tmp" ;;
  build) echo "build \$2: ok (0s) log=/dev/null" ;;
  test)
    [ "\${3:-}" != bad ] || { echo "test \$2: 0 passed, 1 failed log=/dev/null"; exit 1; }
    echo "test \$2\${3:+ \$3}: 1 passed, 0 failed log=/dev/null"
    ;;
esac
EOF
chmod +x "$tmp/quiet.sh"
fail=0

# expect <feature> <exit code> <start of the line>
expect() {
  local got rc
  got=$(VERIFY_MAP=$tmp/map.toml VERIFY_QUIET=$tmp/quiet.sh "$root/tools/verify.sh" "$1")
  rc=$?
  got=${got%%$'\n'*}
  if [ "$rc" = "$2" ] && [[ $got == "$3"* ]]; then
    echo "pass $1"
  else
    echo "FAIL $1: exit $rc (want $2), line: $got (want: $3...)"
    fail=1
  fi
}

expect "called by a test" 0 "verify called by a test: PASS (build shell, test shell where-check: 1 passed)"
expect "failing test" 1 "verify failing test: FAIL test shell bad: test shell: 0 passed, 1 failed"
expect "script no test calls" 3 "verify script no test calls: NOT RUN (build shell, no test of the shell suite runs tools/tests/map_test.sh)"
expect "folder of another module" 3 "verify folder of another module: NOT RUN (build shell, tools/tests is not part of the shell module)"
expect "nothing named" 4 "verify nothing named: NO TEST (build shell)"
expect "cannot run here" 77 "verify cannot run here: SKIPPED (build shell, e2e skip: no test device here)"
expect "one test in a group" 0 "verify one test in a group: PASS (build shell, test shell read_aloud: 1 passed)"
expect "one test in a group of an app" 0 "verify one test in a group of an app: PASS (build files, test files photo_rule: 1 passed)"
expect "folder a test comes from" 0 "verify folder a test comes from: PASS (build shell, test shell: 1 passed)"
expect "folder no test comes from" 3 "verify folder no test comes from: NOT RUN (build shell, no test of the shell suite comes from shell/data)"
exit "$fail"
