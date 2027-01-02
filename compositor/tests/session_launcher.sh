#!/usr/bin/env bash
set -euo pipefail

readonly SOURCE_LAUNCHER=${1:?usage: session_launcher.sh <start-andromeda>}
readonly SOURCE_DIRECT_LAUNCHER=${2:?usage: session_launcher.sh <start-andromeda> <direct-start-andromeda>}
readonly TEST_DIR=$(mktemp -d)
trap 'rm -rf "$TEST_DIR"' EXIT

readonly TEST_HOME="$TEST_DIR/home"
readonly TEST_BIN="$TEST_DIR/bin"
readonly PROFILE_BIN="$TEST_DIR/profile-bin"
readonly PROFILE_TRACE="$TEST_DIR/profile-trace"
readonly PROFILE_EXEC_TRACE="$TEST_DIR/profile-exec-trace"
readonly IMPORT_TRACE="$TEST_DIR/import-trace"
readonly SERVICE_ENV="$TEST_DIR/service-environment"
readonly SERVICE_PATH="$TEST_DIR/service-path"
readonly MANAGER_PATH='/environment.d/bin:/usr/bin'
readonly EXPECTED_LOGIN_PATH="$PROFILE_BIN:$TEST_BIN:$PATH"
readonly SERVICE_SESSION_ENV="$TEST_DIR/service-session-environment"
readonly DBUS_ENV="$TEST_DIR/dbus-environment"
readonly DBUS_IMPORT_TRACE="$TEST_DIR/dbus-import-trace"
readonly DIRECT_ENV="$TEST_DIR/direct-environment"
readonly DIRECT_ARGUMENTS="$TEST_DIR/direct-arguments"
readonly DIRECT_SESSION_ENV="$TEST_DIR/direct-session-environment"
readonly NESTED_ENV="$TEST_DIR/nested-environment"
readonly NESTED_ARGUMENTS="$TEST_DIR/nested-arguments"
readonly NESTED_SESSION_ENV="$TEST_DIR/nested-session-environment"
readonly EXTERNAL_ENV="$TEST_DIR/external-environment"
readonly EXTERNAL_ARGUMENTS="$TEST_DIR/external-arguments"
readonly EXTERNAL_SESSION_ENV="$TEST_DIR/external-session-environment"
readonly LAUNCHER="$TEST_DIR/start-andromeda"
readonly DIRECT_LAUNCHER="$TEST_DIR/direct-start-andromeda"
readonly DIRECT_TARGET="$TEST_DIR/direct-target"
readonly INJECTION_MARKER="$TEST_DIR/injected"
readonly DRS_INJECTION_MARKER="$TEST_DIR/drs-injected"
readonly DANGEROUS_ARGUMENT="\$(touch '$INJECTION_MARKER')"

mkdir -p "$TEST_HOME" "$TEST_BIN" "$PROFILE_BIN"
sed 's|/etc/shells|"$HOME/shells"|g' "$SOURCE_LAUNCHER" > "$LAUNCHER"
sed 's|/etc/shells|"$HOME/shells"|g' "$SOURCE_DIRECT_LAUNCHER" > "$DIRECT_LAUNCHER"
chmod 700 "$LAUNCHER" "$DIRECT_LAUNCHER"

login_shell=$BASH
printf '%s\n' "$login_shell" > "$TEST_HOME/shells"

cat > "$TEST_HOME/.bash_profile" <<'EOF'
printf 'profile\n' >> "$ANDROMEDA_TEST_PROFILE_TRACE"
export ANDROMEDA_LOGIN_PROFILE_MARKER='from login profile'
export PATH="$ANDROMEDA_TEST_PROFILE_BIN:$ANDROMEDA_TEST_BIN:$ANDROMEDA_TEST_HOST_PATH"
export DISPLAY=:from-login-profile
export WAYLAND_DISPLAY=profile-wayland
export WAYLAND_SOCKET=42
export ANDROMEDA_SOCKET=profile-andromeda
export XDG_CURRENT_DESKTOP=profile-current
export XDG_SESSION_DESKTOP=profile-session
export XDG_SESSION_TYPE=profile-type
EOF

cat > "$PROFILE_BIN/andromeda-session-profile-path-probe" <<'EOF'
#!/bin/sh
printf 'launched\n' > "$ANDROMEDA_TEST_PROFILE_EXEC_TRACE"
EOF

cat > "$TEST_BIN/systemctl" <<'EOF'
#!/bin/sh
if [ "${2:-}" = "show-environment" ]; then
  [ "${ANDROMEDA_TEST_SYSTEMD_AVAILABLE:-true}" = true ]
  exit $?
fi
if [ "${3:-}" = "is-active" ]; then
  exit 1
fi
if [ "${2:-}" = "list-jobs" ]; then
  # The last session is still stopping when the first two questions come.
  echo asked >> "$HOME/job-questions"
  echo '7 other.service stop running'
  [ "$(wc -l < "$HOME/job-questions")" -gt 2 ] || echo '8 andromeda-shell.service stop running'
  exit 0
fi
if [ "${2:-}" = "import-environment" ]; then
  printf '%s\n' "$@" > "$ANDROMEDA_TEST_IMPORT_TRACE"
  service_path=$ANDROMEDA_TEST_MANAGER_PATH
  for name in "$@"; do
    if [ "$name" = PATH ]; then
      service_path=$PATH
      break
    fi
  done
  printf '%s\n' "$service_path" > "$ANDROMEDA_TEST_SERVICE_PATH"
  exit 0
fi
if [ "${3:-}" = "start" ] && [ "${4:-}" = "andromeda.service" ]; then
  [ ! -e "$HOME/job-questions" ] || wc -l < "$HOME/job-questions" > "$HOME/job-questions-before-start"
  printf '%s\n' "${ANDROMEDA_LOGIN_PROFILE_MARKER:-missing}" > "$ANDROMEDA_TEST_SERVICE_ENV"
  printf '%s\n' "${XDG_CONFIG_DIRS-unset}" > "$HOME/service-config-dirs"
  {
    printf 'WAYLAND_DISPLAY=%s\n' "${WAYLAND_DISPLAY-unset}"
    printf 'WAYLAND_SOCKET=%s\n' "${WAYLAND_SOCKET-unset}"
    printf 'DISPLAY=%s\n' "${DISPLAY-unset}"
    printf 'ANDROMEDA_SOCKET=%s\n' "${ANDROMEDA_SOCKET-unset}"
    printf 'XDG_CURRENT_DESKTOP=%s\n' "${XDG_CURRENT_DESKTOP-unset}"
    printf 'XDG_SESSION_DESKTOP=%s\n' "${XDG_SESSION_DESKTOP-unset}"
    printf 'XDG_SESSION_TYPE=%s\n' "${XDG_SESSION_TYPE-unset}"
  } > "$ANDROMEDA_TEST_SERVICE_SESSION_ENV"
  IFS= read -r service_path < "$ANDROMEDA_TEST_SERVICE_PATH"
  (
    export PATH="$service_path"
    andromeda-session-profile-path-probe
  ) 2>/dev/null || :
  exit 0
fi
if [ "${2:-}" = "start" ] && [ "${4:-}" = "andromeda-shutdown.target" ]; then
  # The end of a logind session sends its later signals while this call runs.
  kill -TERM $$
  kill -HUP $$
  echo asked >> "$HOME/shutdown-calls"
  [ ! -e "$HOME/shutdown-fails" ] || exit 1
fi
if [ "${2:-}" = "stop" ]; then
  shift 2
  echo "$@" >> "$HOME/stopped"
fi
exit 0
EOF

cat > "$TEST_BIN/systemd-cat" <<'EOF'
#!/bin/sh
cat >> "$HOME/journal"
EOF

cat > "$TEST_BIN/dbus-update-activation-environment" <<'EOF'
#!/bin/sh
case "$1" in
  *=*)
    printf '%s\n' "$@" > "$HOME/dbus-values-at-end"
    exit 0
    ;;
esac
printf '%s\n' "$@" > "$ANDROMEDA_TEST_DBUS_IMPORT_TRACE"
printf '%s\n' "${ANDROMEDA_LOGIN_PROFILE_MARKER:-missing}" > "$ANDROMEDA_TEST_DBUS_ENV"
EOF

cat > "$DIRECT_TARGET" <<'EOF'
#!/bin/sh
printf '%s\n' "${ANDROMEDA_LOGIN_PROFILE_MARKER:-missing}" > "$ANDROMEDA_TEST_DIRECT_ENV"
printf '%s\n' "$@" > "$ANDROMEDA_TEST_DIRECT_ARGUMENTS"
{
  printf 'WAYLAND_DISPLAY=%s\n' "${WAYLAND_DISPLAY-unset}"
  printf 'WAYLAND_SOCKET=%s\n' "${WAYLAND_SOCKET-unset}"
  printf 'DISPLAY=%s\n' "${DISPLAY-unset}"
  printf 'ANDROMEDA_SOCKET=%s\n' "${ANDROMEDA_SOCKET-unset}"
  printf 'XDG_CURRENT_DESKTOP=%s\n' "${XDG_CURRENT_DESKTOP-unset}"
  printf 'XDG_SESSION_DESKTOP=%s\n' "${XDG_SESSION_DESKTOP-unset}"
  printf 'XDG_SESSION_TYPE=%s\n' "${XDG_SESSION_TYPE-unset}"
} > "$ANDROMEDA_TEST_SESSION_ENV"
EOF

chmod 700 "$TEST_BIN/systemctl" "$TEST_BIN/systemd-cat" "$TEST_BIN/dbus-update-activation-environment" \
  "$PROFILE_BIN/andromeda-session-profile-path-probe"

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-andromeda-test}" \
  LOGNAME="${LOGNAME:-andromeda-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  ANDROMEDA_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  ANDROMEDA_TEST_IMPORT_TRACE="$IMPORT_TRACE" \
  ANDROMEDA_TEST_SERVICE_ENV="$SERVICE_ENV" \
  ANDROMEDA_TEST_SERVICE_PATH="$SERVICE_PATH" \
  ANDROMEDA_TEST_SERVICE_SESSION_ENV="$SERVICE_SESSION_ENV" \
  ANDROMEDA_TEST_DBUS_ENV="$DBUS_ENV" \
  ANDROMEDA_TEST_DBUS_IMPORT_TRACE="$DBUS_IMPORT_TRACE" \
  ANDROMEDA_TEST_PROFILE_BIN="$PROFILE_BIN" \
  ANDROMEDA_TEST_PROFILE_EXEC_TRACE="$PROFILE_EXEC_TRACE" \
  ANDROMEDA_TEST_BIN="$TEST_BIN" \
  ANDROMEDA_TEST_HOST_PATH="$PATH" \
  ANDROMEDA_TEST_MANAGER_PATH="$MANAGER_PATH" \
  ANDROMEDA_TEST_SYSTEMD_AVAILABLE=true \
  drs="touch $DRS_INJECTION_MARKER" \
  "$LAUNCHER" plain "two words" 'semi;colon' "quote'and\"double"

if [[ ! -f $PROFILE_TRACE || $(< "$PROFILE_TRACE") != profile ]]; then
  echo "login profile did not run exactly once"
  exit 1
fi
if [[ ! -f $TEST_HOME/shutdown-calls || $(wc -l < "$TEST_HOME/shutdown-calls") != 1 || -e $TEST_HOME/stopped ]]; then
  echo "the signals of a session's end did not leave exactly one start of the shutdown target"
  exit 1
fi
if [[ $(< "$TEST_HOME/job-questions-before-start") -ne 3 ]]; then
  echo "the session started while the last one was still stopping"
  exit 1
fi

# A shutdown target that does not start: three tries, a line in the journal, and the units stop directly.
rm "$TEST_HOME/shutdown-calls"
touch "$TEST_HOME/shutdown-fails"
env -i HOME="$TEST_HOME" PATH="$TEST_BIN:$PATH" DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  ANDROMEDA_TEST_IMPORT_TRACE=/dev/null ANDROMEDA_TEST_SERVICE_ENV=/dev/null ANDROMEDA_TEST_SERVICE_PATH=/dev/null \
  ANDROMEDA_TEST_SERVICE_SESSION_ENV=/dev/null ANDROMEDA_TEST_DBUS_ENV=/dev/null \
  ANDROMEDA_TEST_DBUS_IMPORT_TRACE=/dev/null "$LAUNCHER"
rm "$TEST_HOME/shutdown-fails"
if [[ $(wc -l < "$TEST_HOME/shutdown-calls") != 3
  || $(< "$TEST_HOME/stopped") != "andromeda-session.target andromeda.service"
  || $(< "$TEST_HOME/journal") != *"did not start"* ]]; then
  echo "a shutdown target that does not start left the session running"
  exit 1
fi
if ! grep -Fxq ANDROMEDA_LOGIN_PROFILE_MARKER "$IMPORT_TRACE"; then
  echo "profile variable was not included in the systemd environment import"
  exit 1
fi
if [[ $(< "$SERVICE_ENV") != 'from login profile' ]]; then
  echo "profile variable did not reach the compositor service"
  exit 1
fi
if [[ ! -f $PROFILE_EXEC_TRACE || $(< "$PROFILE_EXEC_TRACE") != launched ]]; then
  echo "compositor service could not launch an executable from the login profile PATH"
  exit 1
fi
if ! grep -Fxq PATH "$IMPORT_TRACE"; then
  echo "login PATH was not included in the systemd environment import"
  exit 1
fi
if [[ $(< "$SERVICE_PATH") != "$EXPECTED_LOGIN_PATH" ]]; then
  echo "login PATH did not reach the compositor service"
  exit 1
fi
if [[ $(< "$DBUS_ENV") != 'from login profile' ]]; then
  echo "profile variable did not reach D-Bus activation"
  exit 1
fi
if [[ $(< "$TEST_HOME/service-config-dirs") != */andromeda/session-config:/etc/xdg ]]; then
  echo "the session's own settings are not first: $(< "$TEST_HOME/service-config-dirs")"
  exit 1
fi
if ! grep -Fxq XDG_CONFIG_DIRS "$IMPORT_TRACE" || ! grep -Fxq XDG_CONFIG_DIRS "$DBUS_IMPORT_TRACE"; then
  echo "programs started by systemd or D-Bus do not get the session's own settings"
  exit 1
fi
if [[ $(< "$TEST_HOME/dbus-values-at-end") != XDG_CONFIG_DIRS=/etc/xdg ]]; then
  echo "D-Bus keeps the session's own settings after the session ends"
  exit 1
fi
if grep -Fxq -- --all "$DBUS_IMPORT_TRACE"; then
  echo "the full login environment was imported into D-Bus without filtering"
  exit 1
fi
if ! grep -Fxq PATH "$DBUS_IMPORT_TRACE"; then
  echo "login PATH was not included in the D-Bus environment import"
  exit 1
fi
if ! grep -Fxq ANDROMEDA_LOGIN_PROFILE_MARKER "$DBUS_IMPORT_TRACE"; then
  echo "profile variable was not included in the D-Bus environment import"
  exit 1
fi
cat > "$TEST_DIR/expected-native-session-environment" <<'EOF'
WAYLAND_DISPLAY=unset
WAYLAND_SOCKET=unset
DISPLAY=unset
ANDROMEDA_SOCKET=unset
XDG_CURRENT_DESKTOP=unset
XDG_SESSION_DESKTOP=unset
XDG_SESSION_TYPE=unset
EOF
if ! diff -u "$TEST_DIR/expected-native-session-environment" "$SERVICE_SESSION_ENV"; then
  echo "profile graphical variables reached the compositor service"
  exit 1
fi

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-andromeda-test}" \
  LOGNAME="${LOGNAME:-andromeda-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  ANDROMEDA_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  ANDROMEDA_TEST_DIRECT_ENV="$DIRECT_ENV" \
  ANDROMEDA_TEST_DIRECT_ARGUMENTS="$DIRECT_ARGUMENTS" \
  ANDROMEDA_TEST_SESSION_ENV="$DIRECT_SESSION_ENV" \
  ANDROMEDA_TEST_PROFILE_BIN="$PROFILE_BIN" \
  ANDROMEDA_TEST_BIN="$TEST_BIN" \
  ANDROMEDA_TEST_HOST_PATH="$PATH" \
  ANDROMEDA_TEST_SYSTEMD_AVAILABLE=false \
  drs="touch $DRS_INJECTION_MARKER" \
  "$DIRECT_LAUNCHER" "$DIRECT_TARGET" plain "two words" 'semi;colon' "quote'and\"double" "$DANGEROUS_ARGUMENT"

if [[ $(wc -l < "$PROFILE_TRACE") -ne 2 ]]; then
  echo "login profile did not run exactly once for each native launch"
  exit 1
fi
if [[ $(< "$DIRECT_ENV") != 'from login profile' ]]; then
  echo "profile variable did not reach the direct compositor fallback"
  exit 1
fi
printf '%s\n' plain "two words" 'semi;colon' "quote'and\"double" "$DANGEROUS_ARGUMENT" > "$TEST_DIR/expected-arguments"
if ! diff -u "$TEST_DIR/expected-arguments" "$DIRECT_ARGUMENTS"; then
  echo "login shell re-entry changed launcher arguments"
  exit 1
fi
if [[ -e $INJECTION_MARKER ]]; then
  echo "a launcher argument was evaluated as shell input"
  exit 1
fi
if ! diff -u "$TEST_DIR/expected-native-session-environment" "$DIRECT_SESSION_ENV"; then
  echo "profile graphical variables reached the direct compositor fallback"
  exit 1
fi

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-andromeda-test}" \
  LOGNAME="${LOGNAME:-andromeda-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  WAYLAND_DISPLAY=wayland-test \
  ANDROMEDA_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  ANDROMEDA_TEST_DIRECT_ENV="$NESTED_ENV" \
  ANDROMEDA_TEST_DIRECT_ARGUMENTS="$NESTED_ARGUMENTS" \
  ANDROMEDA_TEST_SESSION_ENV="$NESTED_SESSION_ENV" \
  ANDROMEDA_TEST_BIN="$TEST_BIN" \
  ANDROMEDA_TEST_HOST_PATH="$PATH" \
  ANDROMEDA_TEST_SYSTEMD_AVAILABLE=false \
  drs="touch $DRS_INJECTION_MARKER" \
  "$DIRECT_LAUNCHER" "$DIRECT_TARGET" nested

if [[ $(wc -l < "$PROFILE_TRACE") -ne 2 ]]; then
  echo "nested launch unexpectedly loaded the login profile"
  exit 1
fi
if [[ $(< "$NESTED_ENV") != missing ]]; then
  echo "nested launch inherited the native login profile marker"
  exit 1
fi
if [[ $(< "$NESTED_ARGUMENTS") != nested ]]; then
  echo "nested launcher arguments changed"
  exit 1
fi
if ! grep -Fxq 'WAYLAND_DISPLAY=wayland-test' "$NESTED_SESSION_ENV"; then
  echo "nested launch lost its parent Wayland display"
  exit 1
fi

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-andromeda-test}" \
  LOGNAME="${LOGNAME:-andromeda-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  MANAGERPID=1 \
  ANDROMEDA_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  ANDROMEDA_TEST_DIRECT_ENV="$EXTERNAL_ENV" \
  ANDROMEDA_TEST_DIRECT_ARGUMENTS="$EXTERNAL_ARGUMENTS" \
  ANDROMEDA_TEST_SESSION_ENV="$EXTERNAL_SESSION_ENV" \
  ANDROMEDA_TEST_BIN="$TEST_BIN" \
  ANDROMEDA_TEST_HOST_PATH="$PATH" \
  ANDROMEDA_TEST_SYSTEMD_AVAILABLE=false \
  drs="touch $DRS_INJECTION_MARKER" \
  /bin/sh -c 'SYSTEMD_EXEC_PID=$$; export SYSTEMD_EXEC_PID; exec "$@"' \
    sh "$DIRECT_LAUNCHER" "$DIRECT_TARGET" external

if [[ $(wc -l < "$PROFILE_TRACE") -ne 2 ]]; then
  echo "externally managed launch unexpectedly loaded the login profile"
  exit 1
fi
if [[ $(< "$EXTERNAL_ENV") != missing || $(< "$EXTERNAL_ARGUMENTS") != external ]]; then
  echo "externally managed launch did not execute directly"
  exit 1
fi
if [[ -e $DRS_INJECTION_MARKER ]]; then
  echo "launcher used an inherited internal command variable"
  exit 1
fi

echo "native session launcher imports the login profile environment"
