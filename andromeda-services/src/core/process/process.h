#pragma once

#include "protocols/ipc_channel.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace process {

  struct RunResult {
    int exitCode = -1;
    std::string out;
    std::string err;
    bool timedOut = false;
    bool outTruncated = false;
    bool errTruncated = false;
    // {fd, bytes the child wrote to it until exit} for each RunOptions::extraOutputs entry, in that order.
    std::vector<std::pair<int, std::string>> extraOutputs;

    operator bool() const { return exitCode == 0 && !timedOut; }
  };

  struct EnvOverride {
    std::string name;
    std::optional<std::string> value;
  };

  using OutputCallback = std::function<void(std::string_view chunk)>;
  using ExitCallback = std::function<void(RunResult result)>;

  struct RunCallbacks {
    OutputCallback stdOut;
    OutputCallback stdErr;
    ExitCallback onExit;
  };

  // Bytes handed to the child on one more fd (a password beside the file on stdin).
  struct InputFd {
    int fd = 0; // at least 3
    std::string data;
  };

  struct RunOptions {
    std::optional<std::chrono::milliseconds> timeout;
    std::size_t maxOutputBytes = std::numeric_limits<std::size_t>::max();
    // When set, the run is cancellable: once the flag turns true the child's
    // process group is terminated and the call returns. Lets a streaming, never-
    // exiting process (e.g. `evtest`) be stopped on reload/teardown.
    std::shared_ptr<std::atomic<bool>> cancel;
    // Child-only environment changes. `nullopt` unsets the variable.
    std::vector<EnvOverride> env;
    // AsyncProcessManager only: fed to the child's stdin from the polling loop, then EOF.
    std::optional<std::string> stdinData;
    // AsyncProcessManager only: each entry is fed to the child on its fd like stdinData, then EOF, and wiped once
    // sent. The start fails when an fd is below 3 or listed twice.
    std::vector<InputFd> extraInputs;
    // AsyncProcessManager only: fds the child writes to (a result line beside binary stdout); the bytes land in
    // RunResult::extraOutputs, capped by maxOutputBytes each. The start fails when an fd is below 3, listed twice, or
    // also in extraInputs.
    std::vector<int> extraOutputs;
  };

  [[nodiscard]] bool commandExists(const char* name);

  // The proxy relay that apps started here use, empty when none. The user manager's units have it already; this is for
  // detached forks, zygote children and user command strings.
  void setRelayProxy(std::string address);
  [[nodiscard]] std::string relayProxy();
  // The variables for the relay at `address`, set over this process's environment as andromeda-proxy sets them for the
  // session: none when another program's proxy is there.
  [[nodiscard]] std::vector<EnvOverride> relayProxyEnv(const std::string& address);

  // Prefer run0 over pkexec: pkexec often stays on PATH without the setuid wrapper (e.g. NixOS).
  [[nodiscard]] std::optional<std::string> resolvePrivilegeEscalator();

  // A child that is not detached: helpers that talk over mapped fds. Every child process outside the run*/launch*
  // entries starts here.
  struct SpawnSpec {
    std::vector<std::string> argv;
    std::string path; // the program; empty: argv[0], searched in PATH unless it holds a '/'
    // {fd here, fd number in the child}. The child keeps 0-2 unless mapped over and closes every fd above the highest
    // mapped number (below it, fds here are close-on-exec).
    std::vector<std::pair<int, int>> fds;
    bool inheritEnv = true; // false: env holds the whole environment
    std::vector<EnvOverride> env;
    enum class Group { Inherit, NewGroup, NewSession } group = Group::Inherit;
  };
  struct Child {
    pid_t pid = -1;
    ipc::Fd pidfd; // readable once the child exits
  };
  // Starts spec with default signal handling; nothing on failure, errno says why (also a failed exec).
  [[nodiscard]] std::optional<Child> spawn(const SpawnSpec& spec);
  // Hands a child nobody waits for to the async manager, which reaps it once its pidfd turns readable.
  void reapWhenExited(Child child);

  // The one shell entry, for user command strings (config, hooks, scripts, dmenu entries): /bin/sh -c command, with
  // args as $1, $2, ... Fixed commands pass argv. No -l: the session start already sourced the login profile.
  [[nodiscard]] std::vector<std::string> shellArgv(std::string command, std::vector<std::string> args = {});
  // runAsync(shellArgv(command)); an empty command runs nothing.
  [[nodiscard]] bool runShell(const std::string& command);
  [[nodiscard]] bool runShell(const std::string& command, RunCallbacks callbacks, RunOptions options = {});
  [[nodiscard]] RunResult runShellSync(const std::string& command, const RunOptions& options = {});

  // Arg vector — direct execvp; runs fully detached (double-fork + setsid). When activationToken is
  // non-empty, the grandchild sets XDG_ACTIVATION_TOKEN and DESKTOP_STARTUP_ID (launcher).
  [[nodiscard]] bool runAsync(
      const std::vector<std::string>& args, const std::string& activationToken = {}, const std::string& workingDir = {}
  );
  // Arg vector — runs on a worker thread, captures stdout/stderr, and invokes callbacks from that
  // worker. Output chunk views are valid only for the callback call.
  [[nodiscard]] bool runAsync(const std::vector<std::string>& args, RunCallbacks callbacks, RunOptions options = {});
  [[nodiscard]] bool runAsync(std::initializer_list<const char*> args);
  [[nodiscard]] bool runAsync(std::initializer_list<const char*> args, RunCallbacks callbacks, RunOptions options = {});
  [[nodiscard]] RunResult runSync(const std::vector<std::string>& args);
  [[nodiscard]] RunResult runSync(const std::vector<std::string>& args, const RunOptions& options);
  [[nodiscard]] RunResult runSync(std::initializer_list<const char*> args);
  [[nodiscard]] RunResult runSyncWithTimeout(const std::vector<std::string>& args, std::chrono::milliseconds timeout);
  [[nodiscard]] RunResult
  runSyncWithTimeout(std::initializer_list<const char*> args, std::chrono::milliseconds timeout);
  [[nodiscard]] RunResult runSyncWithTimeoutAndOutputLimit(
      const std::vector<std::string>& args, std::chrono::milliseconds timeout, std::size_t maxOutputBytes
  );
  [[nodiscard]] bool commandLineMatchesAll(const std::vector<std::string>& needles);
  [[nodiscard]] bool desktopPortalAvailable();
  [[nodiscard]] bool flatpakAppInstalled(std::string_view appId);

  // Like runAsync(args), but returns the grandchild pid for terminateTracked (optional API).
  [[nodiscard]] std::optional<int> launchDetachedTracked(const std::vector<std::string>& args);
  [[nodiscard]] std::optional<int> launchDetachedTracked(std::initializer_list<const char*> args);
  void terminateTracked(int pid);

  [[nodiscard]] bool launchFirstAvailable(std::initializer_list<std::initializer_list<const char*>> commandVariants);

  // True when a /proc/<pid>/cgroup dump places the process inside the systemd user manager
  // (user@<uid>.service) rather than a login session scope. Exposed for testing.
  [[nodiscard]] bool cgroupIndicatesSystemdUserManager(std::string_view cgroupFileContents, unsigned int uid);
  // Whether this process itself is managed by the systemd user manager, i.e. started as a user
  // unit (uwsm, a home-manager/NixOS service) rather than as a child of a login session scope.
  [[nodiscard]] bool runningUnderSystemdUserManager();
  [[nodiscard]] bool runAsyncAsSystemdService(
      const std::vector<std::string>& args, const std::string& appName, const std::string& activationToken = {},
      const std::string& workingDir = {}, std::function<void()> onUnconfirmed = {}
  );
} // namespace process
