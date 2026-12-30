#include "core/process/async_process_manager.h"
#include "core/process/process.h"
#include "protocols/heap.h"
#include "system/launch_context.h"
#include "tests/test_main.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <fcntl.h>
#include <gio/gio.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "process_test: {}", message);
    }
    return condition;
  }

  // This test has no main loop pumping process::AsyncProcessManager, so it has to spend its own
  // thread's time doing that (the shell's main loop does this for every production caller).
  template <typename Predicate>
  bool waitPumping(std::unique_lock<std::mutex>& lock, std::chrono::milliseconds timeout, Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      lock.unlock();
      process::AsyncProcessManager::instance().pumpOnce(std::chrono::milliseconds(20));
      lock.lock();
    }
    return true;
  }

  std::string shellQuote(const std::string& value) {
    std::string quoted = "'";
    for (const char ch : value) {
      if (ch == '\'') {
        quoted += "'\\''";
      } else {
        quoted += ch;
      }
    }
    quoted += "'";
    return quoted;
  }

  bool capturedAsyncDeliversCallbacksAndResult() {
    std::mutex mutex;
    std::condition_variable cv;
    std::string stdOut;
    std::string stdErr;
    std::optional<process::RunResult> result;
    bool completed = false;

    process::RunCallbacks callbacks;
    callbacks.stdOut = [&](std::string_view chunk) {
      std::scoped_lock lock(mutex);
      stdOut.append(chunk);
    };
    callbacks.stdErr = [&](std::string_view chunk) {
      std::scoped_lock lock(mutex);
      stdErr.append(chunk);
    };
    callbacks.onExit = [&](process::RunResult value) {
      std::scoped_lock lock(mutex);
      result = std::move(value);
      completed = true;
      cv.notify_one();
    };

    process::RunOptions options;
    options.timeout = std::chrono::seconds(2);
    options.maxOutputBytes = 3;

    const bool launched =
        process::runAsync({"/bin/sh", "-lc", "printf abcdef; printf XYZ >&2"}, std::move(callbacks), options);
    if (!expect(launched, "captured async command did not launch")) {
      return false;
    }

    std::unique_lock lock(mutex);
    bool ok = expect(
        waitPumping(lock, std::chrono::seconds(5), [&] { return completed; }), "captured async command did not complete"
    );
    ok = expect(result.has_value(), "captured async command did not provide a result") && ok;
    ok = expect(stdOut == "abcdef", "stdout callback did not receive full output") && ok;
    ok = expect(stdErr == "XYZ", "stderr callback did not receive full output") && ok;
    if (result.has_value()) {
      ok = expect(result->exitCode == 0, "captured async exit code was not zero") && ok;
      ok = expect(result->out == "abc", "captured async stdout result did not respect output limit") && ok;
      ok = expect(result->err == "XYZ", "captured async stderr result was wrong") && ok;
      ok = expect(result->outTruncated, "captured async stdout result was not marked truncated") && ok;
      ok = expect(!result->errTruncated, "captured async stderr result was incorrectly marked truncated") && ok;
      ok = expect(!result->timedOut, "captured async command timed out unexpectedly") && ok;
    }
    return ok;
  }

  bool capturedAsyncDeliversCompletionOnly() {
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<process::RunResult> result;
    bool completed = false;

    process::RunCallbacks callbacks;
    callbacks.onExit = [&](process::RunResult value) {
      std::scoped_lock lock(mutex);
      result = std::move(value);
      completed = true;
      cv.notify_one();
    };

    const bool launched = process::runAsync({"/bin/sh", "-c", "printf ok; exit 7"}, std::move(callbacks));
    if (!expect(launched, "completion-only async command did not launch")) {
      return false;
    }

    std::unique_lock lock(mutex);
    bool ok = expect(
        waitPumping(lock, std::chrono::seconds(5), [&] { return completed; }),
        "completion-only async command did not complete"
    );
    ok = expect(result.has_value(), "completion-only async command did not provide a result") && ok;
    if (result.has_value()) {
      ok = expect(result->exitCode == 7, "completion-only async command exit code was wrong") && ok;
      ok = expect(result->out == "ok", "completion-only async command stdout was wrong") && ok;
      ok = expect(result->err.empty(), "completion-only async command stderr was not empty") && ok;
    }
    return ok;
  }

  bool syncAppliesEnvOverrides() {
    ::setenv("ANDROMEDA_PROCESS_UNSET_TEST", "parent", 1);

    process::RunOptions options;
    options.env.push_back({"ANDROMEDA_PROCESS_SET_TEST", "child"});
    options.env.push_back({"ANDROMEDA_PROCESS_UNSET_TEST", std::nullopt});

    const auto result = process::runSync(
        {"/bin/sh", "-lc", R"(printf '%s/%s' "$ANDROMEDA_PROCESS_SET_TEST" "${ANDROMEDA_PROCESS_UNSET_TEST-unset}")"},
        options
    );
    ::unsetenv("ANDROMEDA_PROCESS_UNSET_TEST");

    bool ok = expect(result.exitCode == 0, "sync env override command failed");
    ok = expect(result.out == "child/unset", "sync env overrides were not visible in child") && ok;
    return ok;
  }

  bool asyncFeedsStdinAndEnv() {
    const std::string outPath = std::format("/tmp/noctalia_process_stdin_{}", ::getpid());
    std::string payload(1 << 20, '\0');
    for (std::size_t i = 0; i < payload.size(); ++i) {
      payload[i] = static_cast<char>(i * 31);
    }

    process::RunOptions options;
    options.stdinData = payload;
    options.env.push_back({"ANDROMEDA_PROCESS_FEED_PATH", outPath});

    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    int exitCode = -1;
    process::RunCallbacks callbacks{.onExit = [&](process::RunResult result) {
      std::scoped_lock lock(mutex);
      exitCode = result.exitCode;
      done = true;
      cv.notify_all();
    }};
    bool ok = expect(
        process::runAsync({"/bin/sh", "-c", "cat > \"$ANDROMEDA_PROCESS_FEED_PATH\""}, std::move(callbacks), options),
        "stdin async command did not launch"
    );
    std::unique_lock lock(mutex);
    ok = expect(waitPumping(lock, std::chrono::seconds(5), [&] { return done; }), "stdin async command timed out")
         && ok;
    lock.unlock();
    ok = expect(exitCode == 0, "stdin async command failed") && ok;

    std::ifstream in(outPath, std::ios::binary);
    const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ::unlink(outPath.c_str());
    ok = expect(got == payload, "stdin bytes did not reach the command intact") && ok;
    return ok;
  }

  bool asyncFeedsExtraInputFds() {
    process::RunOptions options;
    options.stdinData = "in";
    options.extraInputs.push_back({.fd = 5, .data = "five"});
    options.extraInputs.push_back({.fd = 3, .data = "three"});

    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    process::RunResult result;
    process::RunCallbacks callbacks{.onExit = [&](process::RunResult r) {
      std::scoped_lock lock(mutex);
      result = std::move(r);
      done = true;
      cv.notify_all();
    }};
    bool ok = expect(
        process::runAsync(
            {"/bin/sh", "-c", "cat <&3; printf :; cat <&5; printf :; cat"}, std::move(callbacks), options
        ),
        "extra input command did not launch"
    );
    std::unique_lock lock(mutex);
    ok = expect(waitPumping(lock, std::chrono::seconds(5), [&] { return done; }), "extra input command timed out") && ok;
    lock.unlock();
    ok = expect(result.out == "three:five:in", "extra input bytes did not reach their fds") && ok;

    process::RunOptions lowFd;
    lowFd.extraInputs.push_back({.fd = 2, .data = "x"});
    ok = expect(
             !process::runAsync({"/bin/true"}, process::RunCallbacks{.onExit = [](process::RunResult) {}}, lowFd),
             "an extra input below fd 3 should not launch"
         )
         && ok;
    process::RunOptions twice;
    twice.extraInputs.push_back({.fd = 4, .data = "x"});
    twice.extraInputs.push_back({.fd = 4, .data = "y"});
    ok = expect(
             !process::runAsync({"/bin/true"}, process::RunCallbacks{.onExit = [](process::RunResult) {}}, twice),
             "two extra inputs on one fd should not launch"
         )
         && ok;
    return ok;
  }

  bool asyncCapturesExtraOutputFds() {
    process::RunOptions options;
    options.extraOutputs = {5, 3};
    options.extraInputs.push_back({.fd = 4, .data = "four"});

    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    process::RunResult result;
    process::RunCallbacks callbacks{.onExit = [&](process::RunResult r) {
      std::scoped_lock lock(mutex);
      result = std::move(r);
      done = true;
      cv.notify_all();
    }};
    bool ok = expect(
        process::runAsync(
            {"/bin/sh", "-c", "printf three >&3; printf five >&5; cat <&4 >&5; printf stdout"}, std::move(callbacks),
            options
        ),
        "extra output command did not launch"
    );
    std::unique_lock lock(mutex);
    ok = expect(waitPumping(lock, std::chrono::seconds(5), [&] { return done; }), "extra output command timed out") && ok;
    lock.unlock();
    ok = expect(result.out == "stdout", "stdout was mixed with the extra outputs") && ok;
    ok = expect(result.extraOutputs.size() == 2, "RunResult did not list both extra outputs") && ok;
    if (result.extraOutputs.size() == 2) {
      ok = expect(
               result.extraOutputs[0].first == 5 && result.extraOutputs[0].second == "fivefour",
               "fd 5 bytes did not reach RunResult"
           )
           && ok;
      ok = expect(
               result.extraOutputs[1].first == 3 && result.extraOutputs[1].second == "three",
               "fd 3 bytes did not reach RunResult"
           )
           && ok;
    }

    process::RunOptions capped;
    capped.extraOutputs = {3};
    capped.maxOutputBytes = 4;
    done = false;
    process::RunResult cappedResult;
    process::RunCallbacks cappedCallbacks{.onExit = [&](process::RunResult r) {
      std::scoped_lock guard(mutex);
      cappedResult = std::move(r);
      done = true;
      cv.notify_all();
    }};
    ok = expect(
             process::runAsync({"/bin/sh", "-c", "printf 0123456789 >&3"}, std::move(cappedCallbacks), capped),
             "capped extra output command did not launch"
         )
         && ok;
    lock.lock();
    ok = expect(waitPumping(lock, std::chrono::seconds(5), [&] { return done; }), "capped extra output timed out")
         && ok;
    lock.unlock();
    ok = expect(
             cappedResult.extraOutputs.size() == 1 && cappedResult.extraOutputs[0].second == "0123",
             "an extra output was not capped by maxOutputBytes"
         )
         && ok;

    const auto refuses = [](std::vector<int> outputs, std::vector<process::InputFd> inputs) {
      process::RunOptions bad;
      bad.extraOutputs = std::move(outputs);
      bad.extraInputs = std::move(inputs);
      return !process::runAsync({"/bin/true"}, process::RunCallbacks{.onExit = [](process::RunResult) {}}, bad);
    };
    ok = expect(refuses({2}, {}), "an extra output below fd 3 should not launch") && ok;
    ok = expect(refuses({4, 4}, {}), "two extra outputs on one fd should not launch") && ok;
    ok = expect(refuses({4}, {{.fd = 4, .data = "x"}}), "an fd listed as input and output should not launch") && ok;
    return ok;
  }

  bool stringCommandsSupportShellComposition() {
    const auto result = process::runShellSync("printf first && printf second");
    bool ok = expect(result.exitCode == 0, "composed shell command failed");
    ok = expect(result.out == "firstsecond", "composed shell command did not execute both commands") && ok;
    return ok;
  }

  bool detachedAsyncInheritsLaunchEnvironment() {
    const std::filesystem::path outPath =
        std::filesystem::temp_directory_path() / ("noctalia_process_env_test_" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove(outPath, ec);

    ::setenv("ANDROMEDA_WALLPAPER_PATH", "/tmp/noctalia test/wallpaper.png", 1);
    ::setenv("ANDROMEDA_WALLPAPER_CONNECTOR", "DP-1", 1);

    const std::string command = R"(printf '%s\n%s' "$ANDROMEDA_WALLPAPER_PATH" "$ANDROMEDA_WALLPAPER_CONNECTOR" > )"
        + shellQuote(outPath.string());
    const bool launched = process::runShell(command);
    ::unsetenv("ANDROMEDA_WALLPAPER_PATH");
    ::unsetenv("ANDROMEDA_WALLPAPER_CONNECTOR");

    if (!expect(launched, "detached async env command did not launch")) {
      return false;
    }

    std::string contents;
    for (int i = 0; i < 50; ++i) {
      std::ifstream in(outPath);
      contents.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      if (contents == "/tmp/noctalia test/wallpaper.png\nDP-1") {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    std::filesystem::remove(outPath, ec);
    return expect(contents == "/tmp/noctalia test/wallpaper.png\nDP-1", "detached async env was not visible in child");
  }

  bool commandExistsRejectsDirectories() {
    bool ok = true;
    ok =
        expect(!process::commandExists("/usr/bin"), "commandExists should return false for /usr/bin (directory)") && ok;
    ok = expect(!process::commandExists("/"), "commandExists should return false for / (directory)") && ok;
    ok = expect(process::commandExists("true"), "commandExists should return true for 'true' on PATH") && ok;
    ok = expect(!process::commandExists(""), "commandExists should return false for empty string") && ok;
    ok =
        expect(!process::commandExists("/nonexistent"), "commandExists should return false for nonexistent path") && ok;
    return ok;
  }

  bool cgroupDetectsSystemdUserManager() {
    bool ok = true;
    ok = expect(
             process::cgroupIndicatesSystemdUserManager(
                 "0::/user.slice/user-1000.slice/user@1000.service/session.slice/wayland-wm@niri.service\n", 1000
             ),
             "uwsm compositor unit should be detected as user-manager managed"
         )
        && ok;
    ok = expect(
             process::cgroupIndicatesSystemdUserManager(
                 "0::/user.slice/user-1000.slice/user@1000.service/app.slice/andromeda-shell.service\n", 1000
             ),
             "shell user service should be detected as user-manager managed"
         )
        && ok;
    ok = expect(
             !process::cgroupIndicatesSystemdUserManager(
                 "0::/user.slice/user-1000.slice/session-2.scope/andromeda-shell\n", 1000
             ),
             "login session scope should not be detected as user-manager managed"
         )
        && ok;
    ok = expect(
             !process::cgroupIndicatesSystemdUserManager(
                 "0::/user.slice/user-1001.slice/user@1001.service/app.slice/andromeda-shell.service\n", 1000
             ),
             "another user's manager should not be detected as ours"
         )
        && ok;
    ok =
        expect(
            process::cgroupIndicatesSystemdUserManager(
                "1:name=systemd:/user.slice/user-1000.slice/user@1000.service/app.slice/andromeda-shell.service\n", 1000
            ),
            "legacy cgroup v1 dump should be detected as user-manager managed"
        )
        && ok;
    ok = expect(!process::cgroupIndicatesSystemdUserManager("", 1000), "empty cgroup dump should not be managed") && ok;
    return ok;
  }

  bool detachedMissingBinaryReturnsFalse() {
    return expect(
        !process::runAsync(std::vector<std::string>{"/nonexistent/noctalia-missing-binary-xyz"}),
        "detached launch of a missing binary should return false"
    );
  }

  std::string readAllFrom(int fd) {
    std::string out;
    char buffer[64];
    for (ssize_t n; (n = ::read(fd, buffer, sizeof(buffer))) > 0;) {
      out.append(buffer, static_cast<std::size_t>(n));
    }
    return out;
  }

  bool spawnMapsCrossedFdsAndEnv() {
    std::array<int, 2> a{};
    std::array<int, 2> b{};
    if (::pipe2(a.data(), O_CLOEXEC) != 0 || ::pipe2(b.data(), O_CLOEXEC) != 0
        || ::dup3(a[1], 50, O_CLOEXEC) != 50 || ::dup3(b[1], 51, O_CLOEXEC) != 51) {
      return expect(false, "spawn test could not set up its pipes");
    }
    ::close(a[1]);
    ::close(b[1]);
    // Each source sits on the other's target number: dup2 in list order would send both lines into one pipe.
    auto child = process::spawn({
        .argv = {"/bin/bash", "-c", "printf A >&51; printf \"$X\" >&50"}, // dash takes only fds 0-9
        .fds = {{50, 51}, {51, 50}},
        .inheritEnv = false,
        .env = {{.name = "X", .value = "B"}},
    });
    ::close(50);
    ::close(51);
    siginfo_t info{};
    const bool exited = child && ::waitid(P_PIDFD, static_cast<id_t>(child->pidfd.get()), &info, WEXITED) == 0;
    const std::string fromA = readAllFrom(a[0]);
    const std::string fromB = readAllFrom(b[0]);
    ::close(a[0]);
    ::close(b[0]);
    return expect(exited && info.si_status == 0 && fromA == "A" && fromB == "B",
                  "spawn maps crossed fds to their targets and applies env");
  }

  // The shell runs with huge pages off; the games and browsers it starts must not.
  bool startedProgramsKeepHugePages() {
    if (::prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0) != 0) {
      return true; // off for the whole session: nothing to hand back
    }
    heap::refuseHugePages();
    heap::adoptSmallPages();
    const std::vector<std::string> readsItself{"/usr/bin/grep", "THP_enabled", "/proc/self/status"};
    bool ok = expect(::prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0) == 1, "huge pages should be off in the parent");
    ok = expect(std::getenv(heap::SmallPages::kEnv) == nullptr, "the hand-over variable should not stay") && ok;
    ok = expect(process::runSync(readsItself).out == "THP_enabled:\t1", "a forked program should have huge pages") && ok;

    std::array<int, 2> out{};
    if (::pipe2(out.data(), O_CLOEXEC) != 0) {
      return expect(false, "huge page test could not set up its pipe");
    }
    auto child = process::spawn({.argv = readsItself, .fds = {{out[1], 1}}});
    ::close(out[1]);
    ok = expect(readAllFrom(out[0]) == "THP_enabled:\t1\n", "a spawned program should have huge pages") && ok;
    ::close(out[0]);
    siginfo_t info{};
    ok = expect(child && ::waitid(P_PIDFD, static_cast<id_t>(child->pidfd.get()), &info, WEXITED) == 0,
                "the spawned program should exit") && ok;

    const auto file = std::filesystem::temp_directory_path() / std::format("andromeda-thp-{}", ::getpid());
    const std::string command = std::format("sh -c \"cat /proc/self/status > {0}.new; mv {0}.new {0}\"", file.string());
    GAppInfo* app = g_app_info_create_from_commandline(command.c_str(), "thp", G_APP_INFO_CREATE_NONE, nullptr);
    {
      const app_launch::Context context = app_launch::context({}, nullptr);
      ok = expect(app != nullptr && g_app_info_launch(app, nullptr, context.get(), nullptr) == TRUE,
                  "GIO should launch the program") && ok;
    }
    g_clear_object(&app);
    for (int i = 0; i < 500 && !std::filesystem::exists(file); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::ifstream status(file);
    const std::string text{std::istreambuf_iterator<char>(status), {}};
    ok = expect(text.contains("THP_enabled:\t1\n"), "a program GIO starts should have huge pages") && ok;
    std::filesystem::remove(file);
    return expect(::prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0) == 1, "huge pages should be off again after a start") && ok;
  }

} // namespace

TEST_MAIN(process) {
  bool ok = true;
  ok = expect(!process::runShell("true", process::RunCallbacks{}), "empty callback set should not launch") && ok;
  ok = capturedAsyncDeliversCallbacksAndResult() && ok;
  ok = capturedAsyncDeliversCompletionOnly() && ok;
  ok = syncAppliesEnvOverrides() && ok;
  ok = asyncFeedsStdinAndEnv() && ok;
  ok = asyncFeedsExtraInputFds() && ok;
  ok = asyncCapturesExtraOutputFds() && ok;
  ok = stringCommandsSupportShellComposition() && ok;
  ok = detachedAsyncInheritsLaunchEnvironment() && ok;
  ok = detachedMissingBinaryReturnsFalse() && ok;
  ok = commandExistsRejectsDirectories() && ok;
  ok = cgroupDetectsSystemdUserManager() && ok;
  ok = spawnMapsCrossedFdsAndEnv() && ok;
  ok = startedProgramsKeepHugePages() && ok;
  return ok ? 0 : 1;
}
