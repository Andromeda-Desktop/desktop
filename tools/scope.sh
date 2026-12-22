#!/usr/bin/env bash
# Usage: tools/scope.sh <name> <command...>   e.g. tools/scope.sh headless andromeda -c cfg
# Runs the command in its own user scope dev-<name>-<rand>.scope (under app.slice), so systemd-oomd and the memory job
# guard see a leaked headless session or a runaway test runner as its own unit with a readable name, not as part of the
# terminal tab that started it. systemd-run --scope execs the command in place: the pid stays, so `$!` of a backgrounded
# call is the command and its exit status is the command's.
# The prefix is dev-, never app-: an app- scope reads as an application and Activity would file it as one.
# No memory caps: a session's size is not known here; tools/build.sh caps heavy builds.
# Runs the command plainly in CI, inside a scope of its own (DESKTOP_SCOPED, so scopes do not nest) and when the user
# manager is unreachable.
set -uo pipefail
name=${1:?usage: tools/scope.sh <name> <command...>}
shift
(($#)) || { echo "usage: tools/scope.sh <name> <command...>" >&2; exit 2; }
if [ -n "${CI:-}" ] || [ -n "${DESKTOP_SCOPED:-}" ]; then
  exec "$@"
fi
# Test scripts point XDG_RUNTIME_DIR and the session bus at private dirs: the scope goes to the login's user manager,
# and the command gets the caller's values back (unset stays unset).
manager=(env XDG_RUNTIME_DIR="/run/user/$(id -u)" DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$(id -u)/bus")
unsets=() sets=(DESKTOP_SCOPED=1)
for var in XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS; do
  if [ -n "${!var+set}" ]; then sets+=("$var=${!var}"); else unsets+=(-u "$var"); fi
done
# is-system-running exits 1 for a degraded manager that still takes units; offline or no answer means no manager.
case $("${manager[@]}" systemctl --user is-system-running 2> /dev/null) in
  running | degraded | starting) ;;
  *) exec "$@" ;;
esac
unit=${name//[^A-Za-z0-9_.-]/-}
# Without --expand-environment=no systemd-run rewrites $$ and ${VAR} inside the command's arguments.
exec "${manager[@]}" systemd-run --user --scope --quiet --collect --expand-environment=no --unit="dev-$unit-$(printf '%x%x' "$RANDOM" "$RANDOM")" \
  --description="$name" -- env "${unsets[@]}" "${sets[@]}" "$@"
