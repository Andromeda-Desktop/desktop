#!/usr/bin/env bash
# The Windows Start footer and Mod+E open the selected file manager even without a matching launcher row.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-start-files}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
export E2E_DIR POINTER
boot_headless 1

# Use the standard Mod+E action, not an IPC substitute for the keyboard side of the test.
printf '\n[keybinds]\n"Mod+E" = { action = "shell:default-app-open files", repeat = false }\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[shell.launcher]\nlayout = "start"\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

apps=$RUNTIME/home/.local/share/applications
mkdir -p "$apps" "$RUNTIME/no-config-dirs" "$RUNTIME/no-data-dirs"
# Canonical system application directories are also scanned. Mask any installed file manager in the test home.
for dir in /usr/share/applications /usr/local/share/applications; do
  while IFS= read -r -d '' desktop; do
    if grep -Eq '^(MimeType=.*inode/directory|Categories=.*FileManager)' "$desktop"; then
      printf '[Desktop Entry]\nType=Application\nHidden=true\n' > "$apps/${desktop##*/}"
    fi
  done < <(find "$dir" -type f -name '*.desktop' -print0 2>/dev/null || true)
done
cat > "$RUNTIME/record-launch" <<PROBE
#!/bin/sh
printf '%s\\n' "\$1" >> "$OUT/launches"
PROBE
chmod +x "$RUNTIME/record-launch"
cat > "$apps/w07-with-action.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=AAA W07 With Action
Exec=$RUNTIME/record-launch wrong-with-action-main
MimeType=inode/directory;
Categories=FileManager;
Actions=new-window;

[Desktop Action new-window]
Name=New Window
Exec=$RUNTIME/record-launch with-action-new
ENTRY
cat > "$apps/w07-without-action.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=ZZZ W07 Without Action
Exec=$RUNTIME/record-launch without-action-main
MimeType=inode/directory;
Categories=FileManager;
ENTRY
: > "$OUT/launches"

BEFORE_NOCTALIA='
  export LC_ALL=C.UTF-8 XDG_CURRENT_DESKTOP=andromeda
  export XDG_CONFIG_DIRS="$RUNTIME/no-config-dirs" XDG_DATA_DIRS="$RUNTIME/no-data-dirs"
  export ANDROMEDA_LOG_LEVEL=debug
  dbus-daemon --config-file=/usr/share/defaults/at-spi2/accessibility.conf --nofork --print-address=3 \
    3> "$RUNTIME/a11y-address" > "$OUT/at-spi.log" 2>&1 &
  poll_for 5 test -s "$RUNTIME/a11y-address"
  python3 -I "$E2E_DIR/a11y_bus_mock.py" "$(head -n1 "$RUNTIME/a11y-address")" >> "$OUT/at-spi.log" 2>&1 &
  poll_for 5 gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress > /dev/null
' with_noctalia '
  WAIT_S=5
  fail() { echo "FAIL: $*"; cat "$OUT/launches"; exit 1; }
  pick() { printf "[Default Applications]\ninode/directory=%s;\n" "$1" > "$HOME/.config/mimeapps.list"; }
  layer() { "$ANDROMEDA" layers --json | jq -c "[.[] | select(.namespace == \"noctalia-panel\" and .mapped)][0] // empty"; }
  closed() { [[ -z $(layer) ]]; }
  count() { wc -l < "$OUT/launches"; }
  expect_launch() {
    wait_for "$2 did not dispatch" eval "(( \$(count) > $before ))"
    [[ $(count) == $((before + 1)) && $(tail -n1 "$OUT/launches") == "$1" ]] || fail "$2 did not launch $1 exactly once"
    echo "PASS $2 -> $1"
  }

  read -r ow oh < <("$ANDROMEDA" outputs --json | jq -r ".[0].logical_size | \"\(.width) \(.height)\"")
  tail -f /dev/null | "$POINTER" "$ow" "$oh" keyboard-only mod none hold > /dev/null &
  wait_for "test keyboard did not attach" grep -q "keyboard: bound" "$OUT/noctalia.log"

  click_start_files() {
    "$NOCTALIA" msg panel-open launcher w07zzqxy_no_matching_apps > /dev/null
    wait_for "Start did not map" eval "[[ -n \$(layer) ]]"
    settle_shell
    local sx sy px py
    read -r sx sy < <(python3 -I "$E2E_DIR/launcher_start_files_target.py") || fail "could not find the Files glyph"
    read -r px py < <(jq -r "\"\(.x) \(.y)\"" <<< "$(layer)")
    "$POINTER" "$ow" "$oh" move "$((px + sx))" "$((py + sy))" pause 100 click 272 > /dev/null
  }

  check_pair() {
    local before
    before=$(count)
    "$POINTER" "$ow" "$oh" keyboard-only mod logo tap 18 mod none > /dev/null
    expect_launch "$1" "Mod+E $2"
    before=$(count)
    click_start_files
    expect_launch "$1" "Start $2"
    wait_for "Start did not close after accepting Files" closed
  }

  pick w07-with-action.desktop
  check_pair with-action-new "with declared New Window"

  pick w07-without-action.desktop
  check_pair without-action-main "without declared New Window"

  printf "[Default Applications]\n" > "$HOME/.config/mimeapps.list"
  check_pair with-action-new "with no registered default, using the first candidate"

  # Removing both fixtures leaves no manager in the non-publishing test image.
  mkdir -p "$RUNTIME/removed"
  mv "$HOME/.local/share/applications"/w07-*.desktop "$RUNTIME/removed/"
  before=$(count)
  click_start_files
  settle_shell
  [[ -n $(layer) && $(count) == "$before" ]] || fail "Start launched something or closed with no manager installed"
  [[ $("$NOCTALIA" msg default-app-open files || true) == "error: no files app installed" ]] || fail "no-manager fixture invalid"
  echo "PASS no installed candidate leaves Start open"
'
