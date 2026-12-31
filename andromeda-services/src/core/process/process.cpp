#include "core/process/process.h"
#include "protocols/bus_names.h"

#include "core/log.h"
#include "core/process/app_zygote.h"
#include "core/process/async_process_manager.h"
#include "core/sys/secure_wipe.h"
#include "core/sys/sys.h"
#include "dbus/bus_thread.h"
#include "protocols/heap.h"
#include "protocols/relay_proxy.h"
#include "protocols/xdg_dirs.h"
#include "util/string_utils.h"

#include <sdbus-c++/sdbus-c++.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <sstream>
#include <string>
#include <string_view>
#include <spawn.h>
// Some glibc releases (seen on Ubuntu 26.04 and Debian testing) declare these without extern "C".
extern "C" {
#include <sys/pidfd.h>
}
#include <sys/socket.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {

  constexpr Logger kLog("process");

  constexpr std::chrono::milliseconds kProcessPollInterval{100};
  constexpr std::chrono::milliseconds kProcessCommandLineCacheTtl{250};

  void writePipeOrIgnore(int fd, const void* data, size_t len) {
    const auto* p = reinterpret_cast<const char*>(data);
    size_t remaining = len;
    while (remaining > 0) {
      const ssize_t n = ::write(fd, p, remaining);
      if (n > 0) {
        p += static_cast<size_t>(n);
        remaining -= static_cast<size_t>(n);
      } else if (n == 0 || errno != EINTR) {
        return;
      }
    }
  }

  void attachStdioToDevNull() {
    const int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) {
        ::close(devnull);
      }
    }
  }

  void closeFd(int& fd) {
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
  }

  void closePipe(int (&pipeFds)[2]) {
    closeFd(pipeFds[0]);
    closeFd(pipeFds[1]);
  }

  void trimTrailingLineEndings(std::string& value) {
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
      value.pop_back();
    }
  }

  [[nodiscard]] std::optional<std::vector<std::string>> makeCommand(std::initializer_list<const char*> args) {
    std::vector<std::string> command;
    command.reserve(args.size());
    for (const char* arg : args) {
      if (arg == nullptr) {
        return std::nullopt;
      }
      command.emplace_back(arg);
    }
    return command;
  }

  [[nodiscard]] std::vector<char*> makeArgv(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& arg : args) {
      argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);
    return argv;
  }

  [[nodiscard]] bool validEnvName(std::string_view name) { return !name.empty() && !name.contains('='); }

  void applyEnvOverrides(const std::vector<process::EnvOverride>& env) {
    for (const auto& item : env) {
      if (!validEnvName(item.name)) {
        continue;
      }
      if (item.value.has_value()) {
        ::setenv(item.name.c_str(), item.value->c_str(), 1);
      } else {
        ::unsetenv(item.name.c_str());
      }
    }
  }

  [[nodiscard]] bool isSafeFlatpakAppId(std::string_view appId) {
    if (appId.empty() || appId.contains('/') || appId.contains('\\')) {
      return false;
    }
    return !appId.contains("..");
  }

  void appendFlatpakDataRoots(std::vector<std::filesystem::path>& roots) {
    if (const std::string data = xdg::dataHome(); !data.empty()) {
      roots.emplace_back(data);
    }
    for (const std::string& dir : xdg::dataDirs()) {
      roots.emplace_back(dir);
    }

    roots.emplace_back("/var/lib");
  }

  [[nodiscard]] bool isProcPidName(std::string_view name) {
    if (name.empty()) {
      return false;
    }
    return std::ranges::all_of(name, [](char ch) { return ch >= '0' && ch <= '9'; });
  }

  [[nodiscard]] std::string readProcCmdline(const std::filesystem::path& path) {
    std::ifstream file(path / "cmdline", std::ios::binary);
    if (!file) {
      return {};
    }

    std::string cmdline{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (cmdline.empty()) {
      return {};
    }

    for (char& ch : cmdline) {
      if (ch == '\0') {
        ch = ' ';
      }
    }
    while (!cmdline.empty() && cmdline.back() == ' ') {
      cmdline.pop_back();
    }
    if (cmdline.empty()) {
      return {};
    }

    return ' ' + cmdline + ' ';
  }

  [[nodiscard]] std::vector<std::string> readProcessCommandLines() {
    std::vector<std::string> commandLines;
    std::error_code ec;
    for (const auto& entry :
         std::filesystem::directory_iterator("/proc", std::filesystem::directory_options::skip_permission_denied, ec)) {
      if (ec) {
        break;
      }
      if (!entry.is_directory(ec) || ec) {
        ec.clear();
        continue;
      }
      const auto name = entry.path().filename().string();
      if (!isProcPidName(name)) {
        continue;
      }
      auto cmdline = readProcCmdline(entry.path());
      if (!cmdline.empty()) {
        commandLines.push_back(std::move(cmdline));
      }
    }
    return commandLines;
  }

  struct ProcessCommandLineCache {
    std::chrono::steady_clock::time_point capturedAt;
    std::vector<std::string> commandLines;
  };

  ProcessCommandLineCache& processCommandLineCache() {
    static ProcessCommandLineCache cache;
    return cache;
  }

  std::mutex& processCommandLineCacheMutex() {
    static std::mutex mutex;
    return mutex;
  }

  [[nodiscard]] std::vector<std::string> cachedProcessCommandLines() {
    std::scoped_lock lock(processCommandLineCacheMutex());
    auto& cache = processCommandLineCache();
    const auto now = std::chrono::steady_clock::now();
    if (cache.capturedAt.time_since_epoch().count() == 0 || now - cache.capturedAt >= kProcessCommandLineCacheTtl) {
      cache.commandLines = readProcessCommandLines();
      cache.capturedAt = now;
    }
    return cache.commandLines;
  }

  [[nodiscard]] bool cachedProcessMatchesAny(std::initializer_list<std::string_view> needles) {
    const auto& commandLines = cachedProcessCommandLines();
    return std::ranges::any_of(commandLines, [needles](const auto& commandLine) {
      return std::ranges::any_of(needles, [&commandLine](std::string_view needle) {
        return commandLine.find(needle) != std::string::npos;
      });
    });
  }

  bool setNonBlocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
  }

  void emitOutputCallback(const process::OutputCallback* callback, const char* data, std::size_t len) {
    if (callback == nullptr || !*callback || len == 0) {
      return;
    }

    try {
      (*callback)(std::string_view(data, len));
    } catch (const std::exception& e) {
      kLog.warn("output callback threw: {}", e.what());
    }
  }

  void drainAvailable(
      int& fd, std::string& out, std::size_t maxBytes = std::numeric_limits<std::size_t>::max(),
      bool* truncated = nullptr, const process::OutputCallback* outputCallback = nullptr
  ) {
    if (fd < 0) {
      return;
    }

    char tmp[4096];
    for (;;) {
      const ssize_t n = ::read(fd, tmp, sizeof(tmp));
      if (n > 0) {
        const auto bytesRead = static_cast<std::size_t>(n);
        emitOutputCallback(outputCallback, tmp, bytesRead);

        const auto remaining = out.size() < maxBytes ? maxBytes - out.size() : 0;
        const auto appendBytes = std::min(bytesRead, remaining);
        if (appendBytes > 0) {
          out.append(tmp, appendBytes);
        }
        if (appendBytes < bytesRead && truncated != nullptr) {
          *truncated = true;
        }
        continue;
      }
      if (n == 0) {
        closeFd(fd);
        return;
      }
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        return;
      }
      closeFd(fd);
      return;
    }
  }

  [[nodiscard]] int exitCodeFromStatus(int status) {
    if (WIFEXITED(status)) {
      return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
      return 128 + WTERMSIG(status);
    }
    return -1;
  }

  [[nodiscard]] bool waitNoHang(pid_t pid, int& exitCode) {
    int status = 0;
    for (;;) {
      const pid_t result = ::waitpid(pid, &status, WNOHANG);
      if (result == pid) {
        exitCode = exitCodeFromStatus(status);
        return true;
      }
      if (result == 0) {
        return false;
      }
      if (errno == EINTR) {
        continue;
      }
      exitCode = -1;
      return true;
    }
  }

  [[nodiscard]] int waitBlocking(pid_t pid) {
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
      if (errno != EINTR) {
        return -1;
      }
    }
    return exitCodeFromStatus(status);
  }

  void terminateAndWait(pid_t pid, int& exitCode) {
    // Signal the whole process group (child is its own group leader) so
    // descendants spawned by the command are torn down too, not orphaned.
    // Also signal the pid directly as a fallback in case setpgid did not take.
    ::kill(-pid, SIGTERM);
    ::kill(pid, SIGTERM);
    bool reaped = false;
    for (int i = 0; i < 10; ++i) {
      if (waitNoHang(pid, exitCode)) {
        reaped = true;
        break;
      }
      ::poll(nullptr, 0, 10);
    }

    // The group outlives a reaped leader while descendants live, so its id is not reused; a reaped pid may be.
    ::kill(-pid, SIGKILL);
    if (!reaped) {
      ::kill(pid, SIGKILL);
      exitCode = waitBlocking(pid);
    }
  }

  [[nodiscard]] int pollTimeoutMs(std::optional<std::chrono::steady_clock::time_point> deadline) {
    if (!deadline.has_value()) {
      return static_cast<int>(kProcessPollInterval.count());
    }

    const auto now = std::chrono::steady_clock::now();
    if (now >= *deadline) {
      return 0;
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - now);
    const auto bounded = std::clamp(remaining, std::chrono::milliseconds(1), kProcessPollInterval);
    return static_cast<int>(bounded.count());
  }

  // With a pidfd, exit wakes the poll, so only the deadline and the cancel check bound the wait.
  [[nodiscard]] int syncWaitMs(
      std::optional<std::chrono::steady_clock::time_point> deadline, bool exitIsEvent, bool cancellable
  ) {
    int waitMs = pollTimeoutMs(deadline);
    if (exitIsEvent) {
      waitMs = -1;
      if (deadline.has_value()) {
        const auto now = std::chrono::steady_clock::now();
        const auto remaining = now >= *deadline
            ? std::chrono::milliseconds(0)
            : std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - now) + std::chrono::milliseconds(1);
        waitMs = static_cast<int>(std::min<std::chrono::milliseconds::rep>(remaining.count(), std::numeric_limits<int>::max()));
      }
    }
    // Cap the wait when cancellable so an idle stream still wakes to check the flag.
    if (cancellable && (waitMs < 0 || waitMs > 250)) {
      waitMs = 250;
    }
    return waitMs;
  }

  process::RunResult runSyncProcess(
      const std::vector<std::string>& args, const process::RunOptions& options,
      const process::RunCallbacks* callbacks = nullptr
  ) {
    if (args.empty() || args.front().empty()) {
      return {-1, {}, {}};
    }

    // O_CLOEXEC atomically: a concurrent fork() on another thread must not inherit the write
    // ends, or EOF is delayed for that unrelated child's lifetime. dup2() clears the flag.
    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};
    if (::pipe2(outPipe, O_CLOEXEC) != 0) {
      return {-1, {}, {}};
    }
    if (::pipe2(errPipe, O_CLOEXEC) != 0) {
      closePipe(outPipe);
      return {-1, {}, {}};
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
      closePipe(outPipe);
      closePipe(errPipe);
      return {-1, {}, {}};
    }

    if (pid == 0) {
      sys::resetChildSignals();
      // Lead a new process group so a timeout can signal the whole tree
      // (e.g. checkupdates spawning pacman -Sy), not just the top-level shell.
      ::setpgid(0, 0);
      closeFd(outPipe[0]);
      closeFd(errPipe[0]);
      ::dup2(outPipe[1], STDOUT_FILENO);
      ::dup2(errPipe[1], STDERR_FILENO);
      closeFd(outPipe[1]);
      closeFd(errPipe[1]);

      applyEnvOverrides(options.env);
      std::vector<char*> argv = makeArgv(args);

      ::execvp(argv[0], argv.data());
      ::_exit(127);
    }

    // Mirror the child's setpgid so the group exists regardless of which side
    // wins the race; harmless if the child has already exec'd.
    ::setpgid(pid, pid);

    closeFd(outPipe[1]);
    closeFd(errPipe[1]);
    (void)setNonBlocking(outPipe[0]);
    (void)setNonBlocking(errPipe[0]);
    // A failed pidfd_open (old kernel) keeps the bounded poll interval for exit checks.
    int pidFd = ::pidfd_open(pid, 0);

    std::string out;
    std::string err;
    bool exited = false;
    bool timedOut = false;
    bool outTruncated = false;
    bool errTruncated = false;
    int exitCode = -1;
    std::optional<std::chrono::steady_clock::time_point> deadline;
    if (options.timeout.has_value()) {
      deadline = std::chrono::steady_clock::now() + std::max(*options.timeout, std::chrono::milliseconds(0));
    }
    const auto* stdOutCallback = callbacks != nullptr ? &callbacks->stdOut : nullptr;
    const auto* stdErrCallback = callbacks != nullptr ? &callbacks->stdErr : nullptr;

    for (;;) {
      drainAvailable(outPipe[0], out, options.maxOutputBytes, &outTruncated, stdOutCallback);
      drainAvailable(errPipe[0], err, options.maxOutputBytes, &errTruncated, stdErrCallback);

      if (!exited) {
        exited = waitNoHang(pid, exitCode);
      }
      if (exited) {
        drainAvailable(outPipe[0], out, options.maxOutputBytes, &outTruncated, stdOutCallback);
        drainAvailable(errPipe[0], err, options.maxOutputBytes, &errTruncated, stdErrCallback);
        closeFd(outPipe[0]);
        closeFd(errPipe[0]);
        break;
      }

      if (deadline.has_value() && std::chrono::steady_clock::now() >= *deadline) {
        timedOut = true;
        terminateAndWait(pid, exitCode);
      }

      // Cancellation: terminate the child and reuse the timed-out drain+break path.
      if (!timedOut && options.cancel && options.cancel->load(std::memory_order_relaxed)) {
        terminateAndWait(pid, exitCode);
        timedOut = true;
      }

      if (timedOut) {
        drainAvailable(outPipe[0], out, options.maxOutputBytes, &outTruncated, stdOutCallback);
        drainAvailable(errPipe[0], err, options.maxOutputBytes, &errTruncated, stdErrCallback);
        closeFd(outPipe[0]);
        closeFd(errPipe[0]);
        break;
      }

      std::array<pollfd, 3> fds{};
      nfds_t count = 0;
      if (outPipe[0] >= 0) {
        fds[count++] = pollfd{.fd = outPipe[0], .events = POLLIN, .revents = 0};
      }
      if (errPipe[0] >= 0) {
        fds[count++] = pollfd{.fd = errPipe[0], .events = POLLIN, .revents = 0};
      }
      if (pidFd >= 0) {
        fds[count++] = pollfd{.fd = pidFd, .events = POLLIN, .revents = 0};
      }

      if (count > 0) {
        const int waitMs = syncWaitMs(deadline, pidFd >= 0, options.cancel != nullptr);
        if (::poll(fds.data(), count, waitMs) < 0 && errno != EINTR) {
          break;
        }
      } else if (!exited) {
        if (!deadline.has_value()) {
          exitCode = waitBlocking(pid);
          exited = true;
          continue;
        }
        ::poll(nullptr, 0, std::min(10, pollTimeoutMs(deadline)));
      }
    }

    closeFd(outPipe[0]);
    closeFd(errPipe[0]);
    closeFd(pidFd);
    trimTrailingLineEndings(out);
    trimTrailingLineEndings(err);
    return {exitCode, std::move(out), std::move(err), timedOut, outTruncated, errTruncated};
  }

  [[nodiscard]] bool hasAnyCallback(const process::RunCallbacks& callbacks) {
    return callbacks.stdOut || callbacks.stdErr || callbacks.onExit;
  }

  // Double-fork + setsid so the exec'd process is not a direct child of the caller (matches
  // launcher app activation). Parent reaps the short-lived intermediate child.
  // execStatusPipe reports execvp failure: CLOEXEC write-end closes on success (EOF), or the
  // grandchild writes errno before exiting.
  bool doubleForkExecDetached(
      const std::vector<std::string>& args, pid_t* reportPid, const std::string& activationToken,
      const std::string& workingDir = {}
  ) {
    // O_CLOEXEC atomically so concurrent forks on other threads cannot inherit the write ends
    // and hold the handshake open. The grandchild's exec closes its copy, signalling success.
    int reportPipe[2] = {-1, -1};
    int execStatusPipe[2] = {-1, -1};
    const bool needPid = reportPid != nullptr;
    if (::pipe2(execStatusPipe, O_CLOEXEC) != 0) {
      return false;
    }
    if (needPid && ::pipe2(reportPipe, O_CLOEXEC) != 0) {
      closePipe(execStatusPipe);
      return false;
    }

    // Read before the fork: the child cannot take the lock.
    const auto relayEnv = process::relayProxyEnv(process::relayProxy());
    const pid_t intermediate = ::fork();
    if (intermediate < 0) {
      closePipe(execStatusPipe);
      if (needPid) {
        closePipe(reportPipe);
      }
      return false;
    }

    if (intermediate > 0) {
      closeFd(execStatusPipe[1]);
      if (needPid) {
        ::close(reportPipe[1]);
      }

      pid_t reported = -1;
      if (needPid) {
        const auto n = ::read(reportPipe[0], &reported, sizeof(reported));
        ::close(reportPipe[0]);
        if (n != sizeof(reported) || reported <= 0) {
          closeFd(execStatusPipe[0]);
          int status = 0;
          while (::waitpid(intermediate, &status, 0) < 0 && errno == EINTR) {
          }
          return false;
        }
      }

      int status = 0;
      while (::waitpid(intermediate, &status, 0) < 0 && errno == EINTR) {
      }
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        closeFd(execStatusPipe[0]);
        return false;
      }

      int execErrno = 0;
      const auto n = ::read(execStatusPipe[0], &execErrno, sizeof(execErrno));
      closeFd(execStatusPipe[0]);
      if (n == 0) {
        if (needPid) {
          *reportPid = reported;
        }
        return true;
      }
      if (n == static_cast<ssize_t>(sizeof(execErrno))) {
        kLog.warn("failed to execute '{}': {}", args.front(), std::strerror(execErrno));
      } else {
        kLog.warn("failed to execute '{}': exec status unavailable", args.front());
      }
      return false;
    }

    // Intermediate child: new session, then fork again so the grandchild reparents away.
    closeFd(execStatusPipe[0]);
    if (needPid) {
      ::close(reportPipe[0]);
    }

    if (::setsid() < 0) {
      if (needPid) {
        const pid_t err = -1;
        writePipeOrIgnore(reportPipe[1], &err, sizeof(err));
        ::close(reportPipe[1]);
      }
      closeFd(execStatusPipe[1]);
      ::_exit(1);
    }

    const pid_t worker = ::fork();
    if (worker < 0) {
      if (needPid) {
        const pid_t err = -1;
        writePipeOrIgnore(reportPipe[1], &err, sizeof(err));
        ::close(reportPipe[1]);
      }
      closeFd(execStatusPipe[1]);
      ::_exit(1);
    }
    if (worker > 0) {
      if (needPid) {
        ::close(reportPipe[1]);
      }
      // Drop our write end so only the worker holds it (parent sees EOF on successful exec).
      closeFd(execStatusPipe[1]);
      ::_exit(0);
    }

    // Grandchild
    sys::resetChildSignals();
    if (needPid) {
      const pid_t self = ::getpid();
      writePipeOrIgnore(reportPipe[1], &self, sizeof(self));
      ::close(reportPipe[1]);
    }

    if (!workingDir.empty() && ::chdir(workingDir.c_str()) != 0) {
      const int err = errno;
      writePipeOrIgnore(execStatusPipe[1], &err, sizeof(err));
      closeFd(execStatusPipe[1]);
      ::_exit(126);
    }

    if (!activationToken.empty()) {
      ::setenv("XDG_ACTIVATION_TOKEN", activationToken.c_str(), 1);
      ::setenv("DESKTOP_STARTUP_ID", activationToken.c_str(), 1);
    }

    attachStdioToDevNull();
    applyEnvOverrides(relayEnv);

    std::vector<char*> argv = makeArgv(args);

    ::execvp(argv[0], argv.data());
    const int err = errno;
    writePipeOrIgnore(execStatusPipe[1], &err, sizeof(err));
    closeFd(execStatusPipe[1]);
    ::_exit(127);
  }

  // Only alphanum, ':', '_' and '.' allowed in systemd unit names
  std::string escapeSystemdUnitName(const std::string& input) {
    std::string res;
    for (const unsigned char c : input) {
      if ((c >= 'A' && c <= 'Z')
          || (c >= 'a' && c <= 'z')
          || (c >= '0' && c <= '9')
          || c == ':'
          || c == '_'
          || c == '.') {
        res += c;
      } else {
        res += std::format("\\x{:02x}", c);
      }
    }
    return res;
  }

  std::string resolveCommand(const std::string& name) {
    if (name.find('/') != std::string::npos) {
      return name;
    }
    const char* pathEnv = std::getenv("PATH");
    std::string_view path = pathEnv != nullptr && pathEnv[0] != '\0' ? pathEnv : "/usr/local/bin:/usr/bin:/bin";
    while (!path.empty()) {
      const std::string_view dir = path.substr(0, path.find(':'));
      path.remove_prefix(std::min(path.size(), dir.size() + 1));
      if (dir.empty()) {
        continue;
      }
      std::string candidate = std::string(dir) + "/" + name;
      std::error_code ec;
      if (::access(candidate.c_str(), X_OK) == 0 && std::filesystem::is_regular_file(candidate, ec)) {
        return candidate;
      }
    }
    return {};
  }

  // The launch connection to the user manager: made on the first launch, its replies run on its bus thread.
  sdbus::IProxy* systemdManager() {
    static std::once_flag once;
    static std::unique_ptr<sdbus::IConnection> connection;
    static std::unique_ptr<sdbus::IProxy> manager;
    static std::unique_ptr<BusThread> loop;
    std::call_once(once, [] {
      try {
        connection = sdbus::createSessionBusConnection();
        // A private session bus (dbus-run-session) only lists systemd1 as activatable, and activating it fails after
        // the launch was sent; systemd-run reaches the user manager over its own socket instead.
        auto bus = sdbus::createProxy(
            *connection, sdbus::ServiceName{busname::kDaemon}, sdbus::ObjectPath{busname::kDaemonPath}
        );
        bool owned = false;
        bus->callMethod("NameHasOwner")
            .onInterface(busname::kDaemon)
            .withArguments(std::string("org.freedesktop.systemd1"))
            .storeResultsTo(owned);
        if (!owned) {
          return;
        }
        manager = sdbus::createProxy(
            *connection, sdbus::ServiceName{"org.freedesktop.systemd1"}, sdbus::ObjectPath{"/org/freedesktop/systemd1"}
        );
        loop = std::make_unique<BusThread>(*connection);
      } catch (const sdbus::Error& e) {
        kLog.warn("launch: no session bus for StartTransientUnit ({}); using systemd-run", e.getMessage());
        manager.reset();
      }
    });
    return manager.get();
  }

  // StartTransientUnit with the properties systemd-run sends for the same arguments, without its process start.
  bool startSystemdServiceOverBus(
      const std::vector<std::string>& args, const std::string& activationToken, const std::string& workingDir,
      const std::string& unit, bool launchBoost, const std::function<void()>& onUnconfirmed
  ) {
    sdbus::IProxy* manager = systemdManager();
    const std::string executable = resolveCommand(args.front());
    if (manager == nullptr || executable.empty()) {
      return false;
    }
    using Property = sdbus::Struct<std::string, sdbus::Variant>;
    std::vector<std::string> environment;
    for (char** entry = ::environ; *entry != nullptr; ++entry) {
      const std::string_view value(*entry);
      // systemd rejects the whole unit for one entry that is not NAME=VALUE with a valid name.
      const std::string_view name = value.substr(0, value.find('='));
      if (name.size() == value.size() || name.empty() || std::isdigit(static_cast<unsigned char>(name.front())) != 0
          || !std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; })) {
        continue;
      }
      if (!activationToken.empty()
          && (value.starts_with("XDG_ACTIVATION_TOKEN=") || value.starts_with("DESKTOP_STARTUP_ID="))) {
        continue;
      }
      environment.emplace_back(value);
    }
    if (!activationToken.empty()) {
      environment.push_back("XDG_ACTIVATION_TOKEN=" + activationToken);
      environment.push_back("DESKTOP_STARTUP_ID=" + activationToken);
    }
    std::string description;
    for (const std::string& arg : args) {
      description += description.empty() ? arg : " " + arg;
    }
    using Exec = sdbus::Struct<std::string, std::vector<std::string>, bool>;
    std::vector<Property> properties{
        {"Description", sdbus::Variant{description}},
        {"Slice", sdbus::Variant{std::string("app.slice")}},
        {"ExitType", sdbus::Variant{std::string("cgroup")}},
        {"OOMPolicy", sdbus::Variant{std::string("continue")}},
        {"Environment", sdbus::Variant{environment}},
        {"ExecStart", sdbus::Variant{std::vector<Exec>{{executable, args, false}}}},
    };
    if (launchBoost) {
      properties.push_back({"CPUWeight", sdbus::Variant{std::uint64_t{1000}}});
    }
    if (!workingDir.empty()) {
      properties.push_back({"WorkingDirectory", sdbus::Variant{workingDir}});
    }
    try {
      manager->callMethodAsync("StartTransientUnit")
          .onInterface("org.freedesktop.systemd1.Manager")
          .withArguments(
              unit, std::string("fail"), properties,
              std::vector<sdbus::Struct<std::string, std::vector<Property>>>{}
          )
          .uponReplyInvoke([unit, onUnconfirmed](std::optional<sdbus::Error> error, const sdbus::ObjectPath& /*job*/) {
            if (error.has_value()) {
              kLog.error("launch: StartTransientUnit {} failed: {}", unit, error->getMessage());
              if (onUnconfirmed) onUnconfirmed();
            }
          });
    } catch (const sdbus::Error& e) {
      kLog.warn("launch: StartTransientUnit {} not sent ({}); using systemd-run", unit, e.getMessage());
      return false;
    }
    return true;
  }

  // A zygote child is already running: StartTransientUnit with its pid moves it into its own app scope, so per-app
  // attribution matches an exec launch. Scope names cannot be templates: app-andromeda-<app id>-<random>.scope.
  process::zygote::LaunchResult::Outcome launchThroughZygote(
      const std::vector<std::string>& args, const std::string& activationToken, const std::string& workingDir,
      const std::string& appName
  ) {
    using enum process::zygote::LaunchResult::Outcome;
    sdbus::IProxy* manager = systemdManager();
    if (manager == nullptr) {
      return Refused;
    }
    auto launched = process::zygote::launch(
        "appd",
        {.argv = args,
         .workingDir = workingDir,
         .activationToken = activationToken,
         .relayProxy = process::relayProxy()}
    );
    if (launched.outcome != Started) {
      return launched.outcome;
    }
    std::string uuid = StringUtils::generateUuid();
    std::erase(uuid, '-');
    const std::string unit = std::format("app-andromeda-{}-{}.scope", escapeSystemdUnitName(appName), uuid);
    using Property = sdbus::Struct<std::string, sdbus::Variant>;
    // A pidfd names the child even after it exits and its pid is reused (PIDFDs: systemd >= 255).
    const bool byPidfd = static_cast<bool>(launched.pidfd);
    const sdbus::Variant members = byPidfd
        ? sdbus::Variant{std::vector<sdbus::UnixFd>{sdbus::UnixFd{launched.pidfd.release(), sdbus::adopt_fd}}}
        : sdbus::Variant{std::vector<std::uint32_t>(1, static_cast<std::uint32_t>(launched.pid))};
    const std::vector<Property> properties{
        {"Description", sdbus::Variant{args.front()}},
        {byPidfd ? "PIDFDs" : "PIDs", members},
        {"Slice", sdbus::Variant{std::string("app.slice")}},
        {"CollectMode", sdbus::Variant{std::string("inactive-or-failed")}},
        {"CPUWeight", sdbus::Variant{std::uint64_t{1000}}},
        {"OOMPolicy", sdbus::Variant{std::string("continue")}},
    };
    try {
      manager->callMethodAsync("StartTransientUnit")
          .onInterface("org.freedesktop.systemd1.Manager")
          .withArguments(unit, std::string("fail"), properties, std::vector<sdbus::Struct<std::string, std::vector<Property>>>{})
          .uponReplyInvoke([unit](std::optional<sdbus::Error> error, const sdbus::ObjectPath& /*job*/) {
            if (error.has_value()) {
              kLog.error("launch: StartTransientUnit {} failed: {}", unit, error->getMessage());
            }
          });
    } catch (const sdbus::Error& e) {
      kLog.warn("launch: scope {} for zygote child {} not sent ({})", unit, launched.pid, e.getMessage());
    }
    return Started;
  }

  bool startSystemdService(
      const std::vector<std::string>& args, const std::string& activationToken, const std::string& workingDir,
      const std::string& appName, const std::function<void()>& onUnconfirmed
  ) {
    std::string uuid = StringUtils::generateUuid();
    std::erase(uuid, '-');
    const std::string busUnit = !appName.empty()
        ? std::format("app-{}@{}.service", escapeSystemdUnitName(appName), uuid)
        : std::format("app-andromeda-{}.service", uuid);
    if (!uuid.empty() && startSystemdServiceOverBus(args, activationToken, workingDir, busUnit, !appName.empty(), onUnconfirmed)) {
      return true;
    }
    std::vector<std::string> systemdArgs;
    systemdArgs.emplace_back("systemd-run");
    systemdArgs.emplace_back("--user");
    systemdArgs.emplace_back("--slice=app.slice");
    // Only end the service when all subprocesses have exited. Otherwise, apps using a launcher
    // script, e.g. vscode, would end prematurely when the script exits, and the actual app process
    // is still running.
    systemdArgs.emplace_back("--property=ExitType=cgroup");
    // A child being selected by the OOM killer must not make systemd terminate every other
    // process in the app unit, such as unrelated shells and terminal multiplexer sessions.
    systemdArgs.emplace_back("--property=OOMPolicy=continue");

    // We launch the app as a systemd service instead of a scope so the user can:
    // 1. Place drop-in files in ~/.config/systemd/user/app-<desktop-id>@.service.d/ to set properties like resource
    // limits or env vars.
    // 2. See the app's output and exit code (if it fails) in `systemctl status`.
    if (!appName.empty()) {
      if (!uuid.empty()) {
        systemdArgs.push_back("--unit=" + busUnit);
      }
      // Launch boost; the compositor resets it (cpu_boost.cpp) when the first window maps or the launch expires.
      systemdArgs.emplace_back("--property=CPUWeight=1000");
    }
    if (!workingDir.empty()) {
      systemdArgs.push_back("--working-directory=" + workingDir);
    }

    process::RunOptions runOptions;

    if (!activationToken.empty()) {
      systemdArgs.emplace_back("-E");
      systemdArgs.emplace_back("XDG_ACTIVATION_TOKEN");
      systemdArgs.emplace_back("-E");
      systemdArgs.emplace_back("DESKTOP_STARTUP_ID");
      runOptions.env.push_back({"XDG_ACTIVATION_TOKEN", activationToken});
      runOptions.env.push_back({"DESKTOP_STARTUP_ID", activationToken});
    }

    // App should inherit our environment.
    char** s = ::environ;
    for (; *s; s++) {
      char c = **s;
      if ((c < 'A' || c > 'Z') && (c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '_') {
        continue;
      }
      std::string name{*s, std::string_view(*s).find('=')};
      systemdArgs.emplace_back("-E");
      systemdArgs.push_back(name);
    }

    systemdArgs.emplace_back("--");
    systemdArgs.insert(systemdArgs.end(), args.begin(), args.end());
    return process::runAsync(
        systemdArgs,
        process::RunCallbacks{
            .stdOut = [](std::string_view) {},
            .stdErr = [](std::string_view) {},
            .onExit =
                [onUnconfirmed](process::RunResult result) {
                  if (result.exitCode != 0) {
                    if (onUnconfirmed) onUnconfirmed();
                    kLog.error(
                        "startSystemdService: systemd-run failed with exit code {}: {}", result.exitCode, result.err
                    );
                  }
                }
        },
        runOptions
    );
  }
} // namespace

namespace {
  std::mutex g_relayProxyMutex;
  std::string g_relayProxy;

  process::RunOptions withRelayProxy(process::RunOptions options) {
    std::vector<process::EnvOverride> env = process::relayProxyEnv(process::relayProxy());
    // The caller's own variables come last and win.
    env.insert(env.end(), options.env.begin(), options.env.end());
    options.env = std::move(env);
    return options;
  }
} // namespace

namespace process {

  void setRelayProxy(std::string address) {
    const std::scoped_lock lock(g_relayProxyMutex);
    g_relayProxy = std::move(address);
  }

  std::string relayProxy() {
    const std::scoped_lock lock(g_relayProxyMutex);
    return g_relayProxy;
  }

  std::vector<EnvOverride> relayProxyEnv(const std::string& address) {
    std::vector<EnvOverride> env;
    for (auto& [name, value] : relay_proxy::environment(address)) {
      env.push_back({name, std::move(value)});
    }
    return env;
  }

  std::optional<std::string> resolvePrivilegeEscalator() {
    if (commandExists("run0")) {
      return "run0";
    }
    if (commandExists("pkexec")) {
      return "pkexec";
    }
    return std::nullopt;
  }

  bool commandExists(const char* name) {
    if (name == nullptr || name[0] == '\0') {
      return false;
    }

    if (std::strchr(name, '/') != nullptr) {
      std::error_code ec;
      return ::access(name, X_OK) == 0 && std::filesystem::is_regular_file(name, ec);
    }

    const char* pathEnv = std::getenv("PATH");
    if (pathEnv == nullptr || pathEnv[0] == '\0') {
      pathEnv = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    }

    std::string_view path(pathEnv);
    std::size_t start = 0;
    while (start <= path.size()) {
      const std::size_t end = path.find(':', start);
      const std::string_view dir = end == std::string_view::npos ? path.substr(start) : path.substr(start, end - start);
      const std::filesystem::path candidate =
          dir.empty() ? std::filesystem::path(name) : (std::filesystem::path(dir) / name);
      std::error_code ec;
      if (::access(candidate.c_str(), X_OK) == 0 && std::filesystem::is_regular_file(candidate, ec)) {
        return true;
      }
      if (end == std::string_view::npos) {
        break;
      }
      start = end + 1;
    }

    return false;
  }

  bool
  runAsync(const std::vector<std::string>& args, const std::string& activationToken, const std::string& workingDir) {
    if (args.empty() || args.front().empty()) {
      return false;
    }
    return doubleForkExecDetached(args, nullptr, activationToken, workingDir);
  }

  struct AsyncProcessManager::Child {
    pid_t pid = -1;
    int pidfd = -1;
    int outFd = -1;
    int errFd = -1;
    int inFd = -1;
    std::string inData;
    std::size_t inOffset = 0;
    struct ExtraInput {
      int fd = -1;
      std::string data;
      std::size_t offset = 0;
    };
    std::vector<ExtraInput> extraIn;
    struct ExtraOutput {
      int target = -1; // the fd number in the child
      int fd = -1;     // read end here
      std::string data;
    };
    std::vector<ExtraOutput> extraOut;
    std::string out;
    std::string err;
    bool outTruncated = false;
    bool errTruncated = false;
    bool exited = false;
    int exitCode = -1;
    std::size_t maxOutputBytes = std::numeric_limits<std::size_t>::max();
    std::shared_ptr<std::atomic<bool>> cancel;
    RunCallbacks callbacks;
    std::optional<std::chrono::steady_clock::time_point> deadline;
    // Armed once SIGTERM is sent (timeout or cancel): SIGKILL follows if the child outlives it.
    std::optional<std::chrono::steady_clock::time_point> killAt;
    bool termSent = false;
  };

  // Socket end, not a pipe: send(MSG_NOSIGNAL) fails with EPIPE instead of raising SIGPIPE in the shell.
  static void feedStdin(int& fd, const std::string& data, std::size_t& offset) {
    while (fd >= 0 && offset < data.size()) {
      const ssize_t n = ::send(fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL | MSG_DONTWAIT);
      if (n > 0) {
        offset += static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return;
      } else {
        closeFd(fd);
        return;
      }
    }
    if (fd >= 0) {
      closeFd(fd);
    }
  }

  static void feedSecretInput(int& fd, std::string& data, std::size_t& offset) {
    feedStdin(fd, data, offset);
    if (fd < 0) {
      util::secureWipe(data);
    }
  }

  AsyncProcessManager& AsyncProcessManager::instance() {
    static AsyncProcessManager manager;
    return manager;
  }

  AsyncProcessManager::~AsyncProcessManager() = default;

  bool AsyncProcessManager::start(std::vector<std::string> args, RunCallbacks callbacks, RunOptions options) {
    if (args.empty() || args.front().empty() || !hasAnyCallback(callbacks)) {
      return false;
    }
    if (!callbacks.onExit) {
      options.maxOutputBytes = 0;
    }

    // Sources are parked above every target before any moves home, so a socket that sits on another input's number
    // survives.
    int parkFrom = 3;
    for (std::size_t i = 0; i < options.extraInputs.size(); ++i) {
      const int fd = options.extraInputs[i].fd;
      const bool repeated = std::ranges::any_of(
          options.extraInputs.begin(), options.extraInputs.begin() + static_cast<std::ptrdiff_t>(i),
          [fd](const InputFd& other) { return other.fd == fd; }
      );
      if (fd < 3 || repeated) {
        return false;
      }
      parkFrom = std::max(parkFrom, fd + 1);
    }
    for (std::size_t i = 0; i < options.extraOutputs.size(); ++i) {
      const int fd = options.extraOutputs[i];
      const bool repeated = std::ranges::any_of(
          options.extraOutputs.begin(), options.extraOutputs.begin() + static_cast<std::ptrdiff_t>(i),
          [fd](int other) { return other == fd; }
      );
      const bool alsoInput =
          std::ranges::any_of(options.extraInputs, [fd](const InputFd& input) { return input.fd == fd; });
      if (fd < 3 || repeated || alsoInput) {
        return false;
      }
      parkFrom = std::max(parkFrom, fd + 1);
    }

    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};
    if (::pipe(outPipe) != 0) {
      return false;
    }
    if (::pipe(errPipe) != 0) {
      closePipe(outPipe);
      return false;
    }

    int inSock[2] = {-1, -1};
    std::vector<std::array<int, 2>> extraSock(options.extraInputs.size(), std::array<int, 2>{-1, -1});
    std::vector<std::array<int, 2>> extraPipe(options.extraOutputs.size(), std::array<int, 2>{-1, -1});
    const auto closeInputs = [&] {
      closePipe(inSock);
      for (auto& pair : extraSock) {
        closeFd(pair[0]);
        closeFd(pair[1]);
      }
      for (auto& pair : extraPipe) {
        closeFd(pair[0]);
        closeFd(pair[1]);
      }
    };
    if (options.stdinData.has_value() && ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, inSock) != 0) {
      closePipe(outPipe);
      closePipe(errPipe);
      return false;
    }
    for (auto& pair : extraSock) {
      if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair.data()) != 0) {
        closePipe(outPipe);
        closePipe(errPipe);
        closeInputs();
        return false;
      }
    }
    for (auto& pair : extraPipe) {
      if (::pipe2(pair.data(), O_CLOEXEC) != 0) {
        closePipe(outPipe);
        closePipe(errPipe);
        closeInputs();
        return false;
      }
    }
    std::vector<int> parked(options.extraInputs.size() + options.extraOutputs.size(), -1);

    const pid_t pid = ::fork();
    if (pid < 0) {
      closePipe(outPipe);
      closePipe(errPipe);
      closeInputs();
      return false;
    }

    if (pid == 0) {
      sys::resetChildSignals();
      if (inSock[0] >= 0) {
        ::dup2(inSock[0], STDIN_FILENO);
      }
      // Lead a new process group so a timeout or cancel can signal the whole tree, matching
      // runSyncProcess.
      ::setpgid(0, 0);
      closeFd(outPipe[0]);
      closeFd(errPipe[0]);
      ::dup2(outPipe[1], STDOUT_FILENO);
      ::dup2(errPipe[1], STDERR_FILENO);
      closeFd(outPipe[1]);
      closeFd(errPipe[1]);
      for (std::size_t i = 0; i < extraSock.size(); ++i) {
        parked[i] = ::fcntl(extraSock[i][0], F_DUPFD_CLOEXEC, parkFrom);
        if (parked[i] < 0) {
          ::_exit(127);
        }
      }
      for (std::size_t i = 0; i < extraPipe.size(); ++i) {
        parked[extraSock.size() + i] = ::fcntl(extraPipe[i][1], F_DUPFD_CLOEXEC, parkFrom);
        if (parked[extraSock.size() + i] < 0) {
          ::_exit(127);
        }
      }
      for (std::size_t i = 0; i < extraSock.size(); ++i) {
        if (::dup2(parked[i], options.extraInputs[i].fd) < 0) {
          ::_exit(127);
        }
      }
      for (std::size_t i = 0; i < extraPipe.size(); ++i) {
        if (::dup2(parked[extraSock.size() + i], options.extraOutputs[i]) < 0) {
          ::_exit(127);
        }
      }

      applyEnvOverrides(options.env);
      std::vector<char*> argv = makeArgv(args);

      ::execvp(argv[0], argv.data());
      ::_exit(127);
    }

    ::setpgid(pid, pid);
    closeFd(outPipe[1]);
    closeFd(errPipe[1]);
    closeFd(inSock[0]);
    (void)setNonBlocking(outPipe[0]);
    (void)setNonBlocking(errPipe[0]);

    auto child = std::make_unique<Child>();
    child->pid = pid;
    child->inFd = inSock[1];
    if (options.stdinData.has_value()) {
      child->inData = std::move(*options.stdinData);
    }
    for (std::size_t i = 0; i < extraSock.size(); ++i) {
      closeFd(extraSock[i][0]);
      child->extraIn.push_back({.fd = extraSock[i][1], .data = std::move(options.extraInputs[i].data)});
    }
    for (std::size_t i = 0; i < extraPipe.size(); ++i) {
      closeFd(extraPipe[i][1]);
      (void)setNonBlocking(extraPipe[i][0]);
      child->extraOut.push_back({.target = options.extraOutputs[i], .fd = extraPipe[i][0]});
    }
    // A failed pidfd_open (old kernel, pid already reaped) just falls back to the bounded poll
    // interval pollTimeoutMs() advertises whenever a child has no pidfd.
    child->pidfd = ::pidfd_open(pid, 0);
    child->outFd = outPipe[0];
    child->errFd = errPipe[0];
    child->maxOutputBytes = options.maxOutputBytes;
    child->cancel = options.cancel;
    child->callbacks = std::move(callbacks);
    if (options.timeout.has_value()) {
      child->deadline = std::chrono::steady_clock::now() + std::max(*options.timeout, std::chrono::milliseconds(0));
    }
    {
      std::scoped_lock lock(m_mutex);
      m_children.push_back(std::move(child));
    }
    return true;
  }

  void AsyncProcessManager::adopt(::process::Child child) {
    auto entry = std::make_unique<Child>();
    entry->pid = child.pid;
    entry->pidfd = child.pidfd.release();
    std::scoped_lock lock(m_mutex);
    m_children.push_back(std::move(entry));
  }

  void reapWhenExited(Child child) { AsyncProcessManager::instance().adopt(std::move(child)); }

  int AsyncProcessManager::pollTimeoutMs() const {
    std::scoped_lock lock(m_mutex);
    if (m_children.empty()) {
      return -1;
    }

    bool boundedPoll = false;
    std::optional<std::chrono::steady_clock::time_point> earliest;
    for (const auto& child : m_children) {
      if (child->pidfd < 0) {
        // No fd tells us when this one exits; must keep checking.
        boundedPoll = true;
      }
      if (child->cancel) {
        // The cancel flag has no fd either.
        boundedPoll = true;
      }
      if (child->deadline.has_value() && (!earliest.has_value() || *child->deadline < *earliest)) {
        earliest = child->deadline;
      }
      if (child->killAt.has_value() && (!earliest.has_value() || *child->killAt < *earliest)) {
        earliest = child->killAt;
      }
    }

    const auto now = std::chrono::steady_clock::now();
    if (earliest.has_value()) {
      if (now >= *earliest) {
        return 0;
      }
      auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(*earliest - now);
      if (boundedPoll) {
        remaining = std::min(remaining, kProcessPollInterval);
      }
      return static_cast<int>(std::max(remaining, std::chrono::milliseconds(0)).count());
    }
    return boundedPoll ? static_cast<int>(kProcessPollInterval.count()) : -1;
  }

  void AsyncProcessManager::addPollFds(std::vector<pollfd>& fds) {
    std::scoped_lock lock(m_mutex);
    for (auto& child : m_children) {
      if (child->pidfd >= 0) {
        fds.push_back(pollfd{.fd = child->pidfd, .events = POLLIN, .revents = 0});
      }
      if (child->outFd >= 0) {
        fds.push_back(pollfd{.fd = child->outFd, .events = POLLIN, .revents = 0});
      }
      if (child->errFd >= 0) {
        fds.push_back(pollfd{.fd = child->errFd, .events = POLLIN, .revents = 0});
      }
      if (child->inFd >= 0) {
        fds.push_back(pollfd{.fd = child->inFd, .events = POLLOUT, .revents = 0});
      }
      for (const auto& input : child->extraIn) {
        if (input.fd >= 0) {
          fds.push_back(pollfd{.fd = input.fd, .events = POLLOUT, .revents = 0});
        }
      }
      for (const auto& output : child->extraOut) {
        if (output.fd >= 0) {
          fds.push_back(pollfd{.fd = output.fd, .events = POLLIN, .revents = 0});
        }
      }
    }
  }

  // Callbacks run with no lock held: onExit is arbitrary caller code and may itself call
  // process::runAsync, which would deadlock re-entering m_mutex on this same thread.
  void AsyncProcessManager::dispatch(const std::vector<pollfd>& /*fds*/, std::size_t /*startIdx*/) {
    struct FinishedChild {
      RunCallbacks callbacks;
      RunResult result;
    };
    std::vector<FinishedChild> finished;

    {
      std::scoped_lock lock(m_mutex);
      const auto now = std::chrono::steady_clock::now();

      for (auto it = m_children.begin(); it != m_children.end();) {
        Child& child = **it;
        const auto* stdOutCallback = &child.callbacks.stdOut;
        const auto* stdErrCallback = &child.callbacks.stdErr;

        feedStdin(child.inFd, child.inData, child.inOffset);
        for (auto& input : child.extraIn) {
          feedSecretInput(input.fd, input.data, input.offset);
        }
        // Safe to call even when nothing is ready: a non-blocking read just returns EAGAIN.
        drainAvailable(child.outFd, child.out, child.maxOutputBytes, &child.outTruncated, stdOutCallback);
        drainAvailable(child.errFd, child.err, child.maxOutputBytes, &child.errTruncated, stdErrCallback);
        for (auto& output : child.extraOut) {
          drainAvailable(output.fd, output.data, child.maxOutputBytes);
        }

        if (!child.exited) {
          child.exited = waitNoHang(child.pid, child.exitCode);
        }

        bool timedOut = child.termSent;
        if (!child.exited && !timedOut && child.deadline.has_value() && now >= *child.deadline) {
          timedOut = true;
        }
        if (!child.exited && !timedOut && child.cancel != nullptr && child.cancel->load(std::memory_order_relaxed)) {
          timedOut = true;
        }

        if (!child.exited && timedOut && !child.termSent) {
          ::kill(-child.pid, SIGTERM);
          ::kill(child.pid, SIGTERM);
          child.termSent = true;
          child.killAt = now + std::chrono::milliseconds(100);
          child.exited = waitNoHang(child.pid, child.exitCode);
        } else if (!child.exited && child.termSent && child.killAt.has_value() && now >= *child.killAt) {
          ::kill(-child.pid, SIGKILL);
          ::kill(child.pid, SIGKILL);
          child.exited = waitNoHang(child.pid, child.exitCode);
          if (!child.exited) {
            // Still not reaped; give the kernel a little longer rather than spin.
            child.killAt = now + std::chrono::milliseconds(50);
          }
        }

        if (!child.exited) {
          ++it;
          continue;
        }

        // Final drain: the last bytes may have arrived exactly at exit.
        drainAvailable(child.outFd, child.out, child.maxOutputBytes, &child.outTruncated, stdOutCallback);
        drainAvailable(child.errFd, child.err, child.maxOutputBytes, &child.errTruncated, stdErrCallback);
        std::vector<std::pair<int, std::string>> extraOutputs;
        for (auto& output : child.extraOut) {
          drainAvailable(output.fd, output.data, child.maxOutputBytes);
          closeFd(output.fd);
          extraOutputs.emplace_back(output.target, std::move(output.data));
        }
        closeFd(child.outFd);
        closeFd(child.errFd);
        closeFd(child.inFd);
        for (auto& input : child.extraIn) {
          closeFd(input.fd);
          util::secureWipe(input.data);
        }
        closeFd(child.pidfd);

        trimTrailingLineEndings(child.out);
        trimTrailingLineEndings(child.err);
        if (child.callbacks.onExit) {
          finished.push_back(
              FinishedChild{
                  std::move(child.callbacks),
                  RunResult{
                      child.exitCode, std::move(child.out), std::move(child.err), timedOut, child.outTruncated,
                      child.errTruncated, std::move(extraOutputs)
                  }
              }
          );
        }
        it = m_children.erase(it);
      }
    }

    for (auto& item : finished) {
      try {
        item.callbacks.onExit(std::move(item.result));
      } catch (const std::exception& e) {
        kLog.warn("exit callback threw: {}", e.what());
      }
    }
  }

  void AsyncProcessManager::pumpOnce(std::chrono::milliseconds timeout) {
    std::vector<pollfd> fds;
    addPollFds(fds);
    int waitMs = pollTimeoutMs();
    if (waitMs < 0 || waitMs > static_cast<int>(timeout.count())) {
      waitMs = static_cast<int>(timeout.count());
    }
    ::poll(fds.empty() ? nullptr : fds.data(), fds.size(), waitMs);
    dispatch(fds, 0);
  }

  bool runAsync(const std::vector<std::string>& args, RunCallbacks callbacks, RunOptions options) {
    return AsyncProcessManager::instance().start(args, std::move(callbacks), std::move(options));
  }

  bool runAsync(std::initializer_list<const char*> args) {
    const auto command = makeCommand(args);
    return command.has_value() && runAsync(*command);
  }

  bool runAsync(std::initializer_list<const char*> args, RunCallbacks callbacks, RunOptions options) {
    const auto command = makeCommand(args);
    return command.has_value() && runAsync(*command, std::move(callbacks), std::move(options));
  }

  std::vector<std::string> shellArgv(std::string command, std::vector<std::string> args) {
    return sys::shellArgv(std::move(command), std::move(args));
  }

  std::optional<Child> spawn(const SpawnSpec& spec) {
    if (spec.argv.empty()) {
      errno = EINVAL;
      return std::nullopt;
    }
    std::vector<std::string> envStrings;
    if (spec.inheritEnv) {
      for (char** entry = environ; *entry != nullptr; ++entry) {
        envStrings.emplace_back(*entry);
      }
    }
    for (const auto& item : spec.env) {
      if (!validEnvName(item.name)) {
        continue;
      }
      std::erase_if(envStrings, [&](const std::string& entry) {
        return entry.starts_with(item.name) && entry.size() > item.name.size() && entry[item.name.size()] == '=';
      });
      if (item.value) {
        envStrings.push_back(item.name + "=" + *item.value);
      }
    }
    std::vector<char*> envp;
    for (auto& entry : envStrings) {
      envp.push_back(entry.data());
    }
    envp.push_back(nullptr);
    std::vector<char*> argv = makeArgv(spec.argv);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    // A source may sit on another mapping's target: park every source above all numbers first, then move it home.
    int park = 3;
    for (const auto& [from, to] : spec.fds) {
      park = std::max({park, from + 1, to + 1});
    }
    for (std::size_t i = 0; i < spec.fds.size(); ++i) {
      posix_spawn_file_actions_adddup2(&actions, spec.fds[i].first, park + static_cast<int>(i));
    }
    int keepFrom = 3;
    for (std::size_t i = 0; i < spec.fds.size(); ++i) {
      posix_spawn_file_actions_adddup2(&actions, park + static_cast<int>(i), spec.fds[i].second);
      keepFrom = std::max(keepFrom, spec.fds[i].second + 1);
    }
    posix_spawn_file_actions_addclosefrom_np(&actions, keepFrom);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sys::resetChildSignals(&attr);
    short flags = 0;
    posix_spawnattr_getflags(&attr, &flags);
    if (spec.group == SpawnSpec::Group::NewGroup) {
      flags |= POSIX_SPAWN_SETPGROUP;
      posix_spawnattr_setpgroup(&attr, 0);
    } else if (spec.group == SpawnSpec::Group::NewSession) {
      flags |= POSIX_SPAWN_SETSID;
    }
    posix_spawnattr_setflags(&attr, flags);
    int pidfd = -1;
    const char* program = spec.path.empty() ? argv[0] : spec.path.c_str();
    int rc = 0;
    {
      const heap::HugePagesForChild hugePages;
      rc = pidfd_spawnp(&pidfd, program, &actions, &attr, argv.data(), envp.data());
    }
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
      errno = rc;
      return std::nullopt;
    }
    return Child{.pid = pidfd_getpid(pidfd), .pidfd = ipc::Fd(pidfd)};
  }

  bool runShell(const std::string& command) { return !command.empty() && runAsync(shellArgv(command)); }

  bool runShell(const std::string& command, RunCallbacks callbacks, RunOptions options) {
    return !command.empty() && runAsync(shellArgv(command), std::move(callbacks), withRelayProxy(std::move(options)));
  }

  std::optional<int> launchDetachedTracked(const std::vector<std::string>& args) {
    if (args.empty() || args.front().empty()) {
      return std::nullopt;
    }
    pid_t reported = -1;
    if (!doubleForkExecDetached(args, &reported, {})) {
      return std::nullopt;
    }
    return static_cast<int>(reported);
  }

  std::optional<int> launchDetachedTracked(std::initializer_list<const char*> args) {
    const auto command = makeCommand(args);
    if (!command.has_value()) {
      return std::nullopt;
    }
    return launchDetachedTracked(*command);
  }

  void terminateTracked(int pid) {
    if (pid <= 0) {
      return;
    }
    const auto p = static_cast<pid_t>(pid);
    ::kill(p, SIGTERM);
    int status = 0;
    if (::waitpid(p, &status, WNOHANG) != p) {
      ::kill(p, SIGKILL);
      ::waitpid(p, &status, 0);
    }
  }

  RunResult runSync(const std::vector<std::string>& args) { return runSyncProcess(args, {}); }

  RunResult runSync(const std::vector<std::string>& args, const RunOptions& options) {
    return runSyncProcess(args, options);
  }

  RunResult runSync(std::initializer_list<const char*> args) {
    const auto command = makeCommand(args);
    return command.has_value() ? runSync(*command) : RunResult{-1, {}, {}};
  }

  RunResult runSyncWithTimeout(const std::vector<std::string>& args, std::chrono::milliseconds timeout) {
    RunOptions options;
    options.timeout = timeout;
    return runSyncProcess(args, options);
  }

  RunResult runSyncWithTimeout(std::initializer_list<const char*> args, std::chrono::milliseconds timeout) {
    const auto command = makeCommand(args);
    return command.has_value() ? runSyncWithTimeout(*command, timeout) : RunResult{-1, {}, {}};
  }

  RunResult runSyncWithTimeoutAndOutputLimit(
      const std::vector<std::string>& args, std::chrono::milliseconds timeout, std::size_t maxOutputBytes
  ) {
    RunOptions options;
    options.timeout = timeout;
    options.maxOutputBytes = maxOutputBytes;
    return runSyncProcess(args, options);
  }

  bool commandLineMatchesAll(const std::vector<std::string>& needles) {
    if (needles.empty()) {
      return false;
    }
    if (std::ranges::any_of(needles, [](const auto& needle) { return needle.empty(); })) {
      return false;
    }

    const auto& commandLines = cachedProcessCommandLines();
    return std::ranges::any_of(commandLines, [&needles](const auto& commandLine) {
      return std::ranges::all_of(needles, [&commandLine](const auto& needle) {
        return commandLine.find(needle) != std::string::npos;
      });
    });
  }

  bool desktopPortalAvailable() {
    const bool portal = cachedProcessMatchesAny({"xdg-desktop-portal "});
    if (!portal) {
      return false;
    }
    return cachedProcessMatchesAny(
        {"xdg-desktop-portal-wlr ", "xdg-desktop-portal-hyprland ", "xdg-desktop-portal-gnome ",
         "xdg-desktop-portal-kde ", "niri-screenshare "}
    );
  }

  bool flatpakAppInstalled(std::string_view appId) {
    if (!isSafeFlatpakAppId(appId)) {
      return false;
    }

    std::vector<std::filesystem::path> roots;
    appendFlatpakDataRoots(roots);

    std::error_code ec;
    const std::filesystem::path app(appId);
    for (const auto& root : roots) {
      if (std::filesystem::exists(root / "flatpak/app" / app, ec) && !ec) {
        return true;
      }
      ec.clear();
    }
    return false;
  }

  RunResult runShellSync(const std::string& command, const RunOptions& options) {
    if (command.empty()) {
      return {-1, {}, {}};
    }
    return runSyncProcess(shellArgv(command), withRelayProxy(options));
  }

  bool launchFirstAvailable(std::initializer_list<std::initializer_list<const char*>> commandVariants) {
    return std::ranges::any_of(commandVariants, [&](const auto& variant) {
      const auto command = makeCommand(variant);
      if (!command.has_value() || command->empty()) {
        return false;
      }
      if (!commandExists(command->front().c_str())) {
        return false;
      }
      return runAsync(*command);
    });
  }

  bool cgroupIndicatesSystemdUserManager(std::string_view cgroupFileContents, unsigned int uid) {
    // Matches both the cgroup v2 "0::<path>" line and legacy v1 "<id>:<controller>:<path>" lines.
    return cgroupFileContents.contains(std::format("/user@{}.service/", uid));
  }

  bool runningUnderSystemdUserManager() {
#ifdef __linux__
    // A process cannot migrate between the login session scope and the user manager, so probe once.
    static const bool managed = [] {
      std::ifstream file("/proc/self/cgroup");
      if (!file) {
        return false;
      }
      const std::string contents{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
      return cgroupIndicatesSystemdUserManager(contents, ::getuid());
    }();
    return managed;
#else
    return false;
#endif
  }

  bool runAsyncAsSystemdService(
      const std::vector<std::string>& args, const std::string& appName, const std::string& activationToken,
      const std::string& workingDir, [[maybe_unused]] std::function<void()> onUnconfirmed
  ) {
#ifdef __linux__
    if (args.empty() || args.front().empty()) {
      return false;
    }
    // A shell under the user manager may still not reach it (a nested session with its own runtime dir and bus):
    // systemd-run needs the manager's socket, the bus call its name.
    static const bool reachable = [] {
      const std::string runtime = xdg::runtimeDir();
      std::error_code error;
      return (!runtime.empty() && std::filesystem::exists(std::filesystem::path(runtime) / "systemd/private", error))
          || systemdManager() != nullptr;
    }();
    if (runningUnderSystemdUserManager() && reachable) {
      using enum process::zygote::LaunchResult::Outcome;
      switch (appName.empty() ? Refused : launchThroughZygote(args, activationToken, workingDir, appName)) {
        case Started:
          return true;
        case Unknown:
          kLog.warn("launch: zygote gave no outcome for {}; not starting a second copy", appName);
          return false;
        case Refused:
          break;
      }
      return startSystemdService(args, activationToken, workingDir, appName, onUnconfirmed);
    }
#endif
    return runAsync(args, activationToken, workingDir);
  }
} // namespace process
