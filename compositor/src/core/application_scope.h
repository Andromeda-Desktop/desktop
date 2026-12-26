#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <utility>

namespace andromeda {

  // True only for the process systemd started directly. Descendants inherit
  // SYSTEMD_EXEC_PID, so comparing it with the current pid prevents nested or
  // manually launched compositors from attaching applications to a host
  // Andromeda session.
  [[nodiscard]] bool isDirectSystemdService(pid_t currentPid, const char* systemdExecPid);

  // Return the deepest service or scope unit from cgroup file contents.
  // Empty means the process is not owned by a recognizable systemd unit.
  [[nodiscard]] std::string systemdUnitFromCgroup(std::string_view cgroup);
  [[nodiscard]] std::string currentSystemdUnit();

  // The app id a systemd unit name carries: `app-<launcher>-<AppID>-<n>.scope`, `app-<AppID>@<n>.service`,
  // `flatpak-<AppID>-<n>.scope`, `dbus-<bus id>-<AppID>@<n>.service`. Empty for any other unit, and for a launcher's
  // PID in place of the AppID. Mirrors appIdFromUnit in andromeda-services (dbus/systemd/systemd_unit_name.cpp), which this
  // target does not link; keep the two in step.
  [[nodiscard]] std::string appIdFromSystemdUnit(std::string_view unit);

  // The PPid field of /proc/<pid>/status contents; 0 when absent or malformed.
  [[nodiscard]] pid_t parentPidFromStatus(std::string_view status);

  inline constexpr std::array<const char*, 3> kSystemdControlEnvironmentVariables{
      "XDG_RUNTIME_DIR",
      "DBUS_SESSION_BUS_ADDRESS",
      "SYSTEMD_BUS_ADDRESS",
  };
  using SystemdControlEnvironment = std::array<std::optional<std::string>, kSystemdControlEnvironmentVariables.size()>;
  using ApplicationScopeEnvironmentArguments = std::array<std::string, kSystemdControlEnvironmentVariables.size()>;

  // Keep the user-manager connection independent from configured application
  // values. systemd-run connects with the captured values, then applies the
  // explicit arguments to the command after its scope has started.
  [[nodiscard]] SystemdControlEnvironment captureSystemdControlEnvironment();
  [[nodiscard]] bool restoreSystemdControlEnvironment(const SystemdControlEnvironment& environment);
  [[nodiscard]] ApplicationScopeEnvironmentArguments
  applicationScopeEnvironmentArguments(std::span<const std::pair<std::string, std::string>> configuredEnvironment);

  // In a forked child: waits for the parent's StartTransientUnit result on `gateFd` ('1' = started), then until
  // /proc/self/cgroup names `unit`, so the command and its children start inside the scope. Both waits share a
  // 100 ms cap; past it the child runs unscoped. Async-signal-safe. False when the scope did not start.
  [[nodiscard]] bool awaitApplicationScope(int gateFd, const char* unit);
  // In a forked child: applies the configured values of `arguments` (each "--setenv=NAME=VALUE") to the environment.
  void applyApplicationScopeEnvironment(const ApplicationScopeEnvironmentArguments& arguments);

  // Replace the current child with systemd-run. The caller must pass an
  // absolute executable, preformatted lifecycle properties, and any explicit
  // command environment arguments. Environment expansion is disabled so the
  // shell receives the configured command byte-for-byte.
  // Failure is closed: this function exits without executing the application.
  // cpuWeightProperty: an optional preformatted --property=CPUWeight=<n> (the launch boost, core/cpu_boost.h).
  [[noreturn]] void execApplicationInScope(
      const char* systemdRun, const char* unitArgument, const char* partOfProperty,
      const char* afterProperty, const ApplicationScopeEnvironmentArguments& environmentArguments, const char* command,
      const char* cpuWeightProperty = nullptr
  );

} // namespace andromeda
