#!/usr/bin/env bash
# The Windows Start footer and Mod+E open the selected file manager even without a matching launcher row.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-start-files}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
export E2E_DIR POINTER

warm=dev.andromeda.W07-Warm
cold_mod=dev.andromeda.W07-ColdMod
cold_start=dev.andromeda.W07-ColdStart
missing=dev.andromeda.W07-Missing
slow=dev.andromeda.W07-Slow
export warm cold_mod cold_start missing slow
mkdir -p "$RUNTIME/dbus-services"
sed "s|</busconfig>|<servicedir>$RUNTIME/dbus-services</servicedir></busconfig>|" \
  "$E2E_DIR/private-bus.conf" > "$RUNTIME/activation-bus.conf"
for name in "$cold_mod" "$cold_start"; do
  cat > "$RUNTIME/dbus-services/$name.service" <<SERVICE
[D-BUS Service]
Name=$name
Exec=/usr/bin/python3 -I "$E2E_DIR/launcher_start_files_bus.py" "$name" "$OUT" false
SERVICE
done
PRIVATE_BUS_CONFIG="$RUNTIME/activation-bus.conf" boot_headless 1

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
ENTRY
cat > "$apps/dev.andromeda.W07-Hybrid.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=ZZZ W07 Hybrid
DBusActivatable=true
Exec=$RUNTIME/record-launch hybrid-exec
ENTRY
for name in "$warm" "$cold_mod" "$cold_start" "$missing" "$slow" w07-invalid; do
  cat > "$apps/$name.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=ZZZ W07 Bus $name
DBusActivatable=true
ENTRY
done
cat >> "$apps/$cold_start.desktop" <<ENTRY
Actions=new-window;

[Desktop Action new-window]
Name=New Window
ENTRY
# An unregistered manager is eligible through the standard MIME fallback too.
printf "MimeType=inode/directory;\n" >> "$apps/$cold_mod.desktop"

: > "$OUT/launches"
: > "$OUT/providers"

BEFORE_NOCTALIA='
  export LC_ALL=C.UTF-8 XDG_CURRENT_DESKTOP=andromeda
  export XDG_CONFIG_DIRS="$RUNTIME/no-config-dirs" XDG_DATA_DIRS="$RUNTIME/no-data-dirs"
  export ANDROMEDA_LOG_LEVEL=debug
  dbus-daemon --config-file=/usr/share/defaults/at-spi2/accessibility.conf --nofork --print-address=3 \
    3> "$RUNTIME/a11y-address" > "$OUT/at-spi.log" 2>&1 &
  poll_for 5 test -s "$RUNTIME/a11y-address"
  python3 -I "$E2E_DIR/a11y_bus_mock.py" "$(head -n1 "$RUNTIME/a11y-address")" >> "$OUT/at-spi.log" 2>&1 &
  poll_for 5 gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress > /dev/null 2>&1
' with_noctalia '
  WAIT_S=5
  LOG="$OUT/noctalia.log"
  fail() { echo "FAIL: $*"; cat "$OUT/launches"; exit 1; }
  pick() { printf "[Default Applications]\ninode/directory=%s;\n" "$1" > "$HOME/.config/mimeapps.list"; }
  layer() { "$ANDROMEDA" layers --json | jq -c "[.[] | select(.namespace == \"andromeda-panel\" and .mapped)][0] // empty"; }
  closed() { [[ -z $(layer) ]]; }
  count() { wc -l < "$OUT/launches"; }
  remove_entries() {
    local total mark
    total=$(sed -nE "s/.*refreshed desktop entries: ([0-9]+) apps.*/\1/p" "$LOG" | tail -n1)
    [[ $total =~ ^[0-9]+$ ]] || fail "no desktop catalogue count before removal"
    mark=$(wc -l < "$LOG")
    mv "$@" "$RUNTIME/removed/"
    wait_log "$mark" "refreshed desktop entries: $((total - $#)) apps " || fail "app list did not settle after removal"
  }
  expect_launch() {
    wait_for "$2 did not dispatch" eval "(( \$(count) > $before ))"
    [[ $(count) == $((before + 1)) && $(tail -n1 "$OUT/launches") == "$1" ]] || fail "$2 did not launch $1 exactly once"
    echo "PASS $2 -> $1"
  }

  read -r ow oh < <("$ANDROMEDA" outputs --json | jq -r ".[0].logical_size | \"\(.width) \(.height)\"")
  tail -f /dev/null | "$POINTER" "$ow" "$oh" keyboard-only mod none hold > /dev/null &
  wait_for "test keyboard did not attach" grep -q "keyboard: bound" "$OUT/noctalia.log"

  press_start_files() {
    "$NOCTALIA" msg panel-open launcher w07zzqxy_no_matching_apps > /dev/null
    wait_for "Start did not map" eval "[[ -n \$(layer) ]]"
    settle_shell
    python3 -I "$E2E_DIR/launcher_start_files_target.py"
  }

  press_mod_e() { "$POINTER" "$ow" "$oh" keyboard-only mod logo tap 18 mod none > /dev/null; }
  has_owner() {
    [[ $(gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus \
      -m org.freedesktop.DBus.NameHasOwner "$1") == "(true,)" ]]
  }

  check_pair() {
    local before
    before=$(count)
    press_mod_e
    expect_launch "$1" "Mod+E $2"
    before=$(count)
    press_start_files
    expect_launch "$1" "Start $2"
    wait_for "Start did not close after accepting Files" closed
  }

  pick w07-with-action.desktop
  check_pair with-action-new "with declared New Window"

  pick w07-without-action.desktop
  check_pair without-action-main "registered without MIME/category/New Window"

  printf "[Default Applications]\n" > "$HOME/.config/mimeapps.list"
  check_pair with-action-new "with no registered default, using the first candidate"

  pick w07-invalid.desktop
  check_pair with-action-new "invalid D-Bus service ID retains executable fallback"

  pick dev.andromeda.W07-Hybrid.desktop
  check_pair hybrid-exec "cold Exec-backed handler"

  python3 -I "$E2E_DIR/launcher_start_files_bus.py" "$warm" "$OUT" false > "$OUT/warm.log" 2>&1 &
  wait_for "warm fixture did not acquire its exact bus name" has_owner "$warm"
  pick "$warm.desktop"
  check_pair "$warm Activate" "warm D-Bus-only handler"
  [[ $(grep -cx "$warm" "$OUT/providers") == 1 ]] || fail "warm handler unexpectedly restarted"

  ! has_owner "$cold_mod" || fail "Mod+E cold fixture already started"
  pick "$cold_mod.desktop"
  before=$(count)
  press_mod_e
  expect_launch "$cold_mod Activate" "Mod+E cold via D-Bus service lookup"
  has_owner "$cold_mod" || fail "Mod+E did not activate bus service"
  [[ $(grep -cx "$cold_mod" "$OUT/providers") == 1 ]] || fail "Mod+E duplicated the cold process"

  ! has_owner "$cold_start" || fail "Start cold fixture already started"
  pick "$cold_start.desktop"
  before=$(count)
  press_start_files
  expect_launch "$cold_start ActivateAction new-window" "Start cold New Window with no Exec"
  has_owner "$cold_start" || fail "Start did not activate bus service"
  [[ $(grep -cx "$cold_start" "$OUT/providers") == 1 ]] || fail "Start duplicated the cold process"
  wait_for "Start did not close after a cold accepted launch" closed
  check_pair "$cold_start ActivateAction new-window" "warm advertised action stays preferred"

  pick "$missing.desktop"
  before=$(count)
  mark=$(wc -l < "$OUT/noctalia.log")
  press_mod_e
  wait_log "$mark" "dbus activation of .*W07-Missing.*did not finish"
  mark=$(wc -l < "$OUT/noctalia.log")
  press_start_files
  wait_log "$mark" "dbus activation of .*W07-Missing.*did not finish"
  [[ $(count) == "$before" ]] || fail "absent bus service opened the wrong candidate"
  wait_for "Start did not close after queuing the activation" closed
  echo "PASS missing named service is logged without a different app opening"

  python3 -I "$E2E_DIR/launcher_start_files_bus.py" "$slow" "$OUT" true > "$OUT/slow.log" 2>&1 &
  wait_for "slow fixture did not acquire its exact bus name" has_owner "$slow"
  pick "$slow.desktop"
  mark=$(wc -l < "$OUT/noctalia.log")
  before=$(count)
  press_mod_e
  expect_launch "$slow Activate" "Mod+E accepted by a slow handler"
  wait_log "$mark" "dbus activation of .*W07-Slow.*did not finish" 8
  [[ $(count) == $((before + 1)) ]] || fail "uncertain reply repeated launch or used a different handler"
  echo "PASS no retry after delayed response"

  # Keep one unregistered D-Bus candidate, then remove it as well.
  mark=$(wc -l < "$LOG")
  touch "$HOME/.local/share/applications/w07-invalid.desktop"
  wait_log "$mark" "refreshed desktop entries: [0-9]+ apps " || fail "no initial app list count"
  mkdir -p "$RUNTIME/removed"
  remove_entries "$HOME/.local/share/applications"/w07-*.desktop
  printf "[Default Applications]\n" > "$HOME/.config/mimeapps.list"
  check_pair "$cold_mod Activate" "fallback to the installed D-Bus-only directory handler"

  # Removing all fixtures leaves no manager in the non-publishing test image.
  remove_entries "$HOME/.local/share/applications"/dev.andromeda.W07-*.desktop
  before=$(count)
  press_start_files
  settle_shell
  [[ -n $(layer) && $(count) == "$before" ]] || fail "Start launched something or closed with no manager installed"
  [[ $("$NOCTALIA" msg default-app-open files || true) == "error: no files app installed" ]] || fail "no-manager fixture invalid"
  echo "PASS no installed candidate leaves Start open"
'
