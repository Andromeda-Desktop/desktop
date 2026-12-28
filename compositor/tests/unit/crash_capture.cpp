#include "check.h"
#include "protocols/crash_capture.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {

  volatile int* gNull = nullptr;

  [[gnu::noinline]] int faultInner(int depth) { return *gNull + depth; }
  [[gnu::noinline]] int faultMiddle(int depth) { return faultInner(depth + 1) + 1; }
  [[gnu::noinline]] int faultOuter(int depth) { return faultMiddle(depth + 1) + 1; }

  [[noreturn]] void crashingChild(const std::string& stateHome) {
    const rlimit noCore{0, 0};
    setrlimit(RLIMIT_CORE, &noCore);
    setenv("XDG_STATE_HOME", stateHome.c_str(), 1);
    andromeda::crash::install("crash-test", "9.8.7 (g1234abc)");
    for (int i = 0; i < 250; ++i) {
      andromeda::crash::record('I', "test", "line " + std::to_string(i));
    }
    andromeda::crash::record('E', "render", "last line before the fault");
    _exit(faultOuter(0));
  }

  std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
  }

  std::size_t countOf(const std::string& text, std::string_view needle) {
    std::size_t count = 0;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
      ++count;
    }
    return count;
  }

  [[noreturn]] void twoThreadsCrashingChild(const std::string& stateHome) {
    const rlimit noCore{0, 0};
    setrlimit(RLIMIT_CORE, &noCore);
    setenv("XDG_STATE_HOME", stateHome.c_str(), 1);
    andromeda::crash::install("crash-test", "1");
    for (int i = 0; i < 200; ++i) {
      andromeda::crash::record('I', "test", "a log line long enough to make the report take a while to write");
    }
    std::atomic<int> ready{0};
    const auto fault = [&ready] {
      andromeda::crash::installThreadStack();
      ready.fetch_add(1);
      while (ready.load() < 2) {
      }
      _exit(faultOuter(0));
    };
    std::thread first(fault);
    std::thread second(fault);
    first.join();
    second.join();
    _exit(0);
  }

  // The report of a child that installs the handler and ends in `end`.
  std::string reportOf(void (*end)()) {
    char pattern[] = "/tmp/crash-capture-XXXXXX";
    const std::string stateHome = mkdtemp(pattern);
    const pid_t pid = fork();
    if (pid == 0) {
      const rlimit noCore{0, 0};
      setrlimit(RLIMIT_CORE, &noCore);
      setenv("XDG_STATE_HOME", stateHome.c_str(), 1);
      andromeda::crash::install("crash-test", "1");
      end();
      _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    std::string report;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(stateHome + "/andromeda/crashes", ec)) {
      report += readFile(entry.path());
    }
    std::filesystem::remove_all(stateHome);
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT ? report : "no abort: " + report;
  }

} // namespace

ANDROMEDA_TEST(anAbortSaysWhy) {
  CHECK(reportOf([] { throw std::runtime_error("no such output:\nHDMI-A-1"); })
            .contains("\nmessage: uncaught std::runtime_error: no such output: HDMI-A-1\nbacktrace:\n"));
  const std::string file = reportOf([] { throw std::runtime_error("cannot open file: /home/asha/Tax return.pdf"); });
  CHECK(file.contains("\nmessage: uncaught std::runtime_error: cannot open file: …\n"));
  CHECK(!file.contains("asha") && !file.contains("Tax"));
  CHECK(reportOf([] { throw 7; }).contains("\nmessage: uncaught int\n"));
  CHECK(reportOf([] { std::terminate(); }).contains("\nmessage: std::terminate() without an exception\n"));
  const std::string assertion = reportOf([] { __assert_fail("width > 0", "scene.cpp", 42, "resize"); });
  CHECK(assertion.contains("\nmessage: ") && assertion.contains("scene.cpp:42: resize: Assertion `width > 0' failed."));
  const std::string heap = reportOf([] {
    void* volatile block = std::malloc(32);
    std::free(block);
    std::free(block);
  });
  CHECK(heap.contains("\nmessage: free(): double free"));
  CHECK(!reportOf([] { std::abort(); }).contains("message:"));
}

// At a soft limit of 1 the kernel starts no systemd-coredump; at 0 systemd-coredump writes its journal entry and stores
// nothing.
ANDROMEDA_TEST(aSkippedCoreLowersTheLimitOnlyAtTheCrash) {
  char pattern[] = "/tmp/crash-capture-XXXXXX";
  const std::string writable = mkdtemp(pattern);
  constexpr int kUnchanged = 10;
  const auto limitAfterCrash = [](const std::string& state, andromeda::crash::Core core, const char* keep) {
    const pid_t pid = fork();
    if (pid == 0) {
      setenv("XDG_STATE_HOME", state.c_str(), 1);
      keep != nullptr ? setenv("ANDROMEDA_CORE_DUMPS", keep, 1) : unsetenv("ANDROMEDA_CORE_DUMPS");
      rlimit limit{};
      getrlimit(RLIMIT_CORE, &limit);
      limit.rlim_cur = std::min<rlim_t>(limit.rlim_max, 4096);
      setrlimit(RLIMIT_CORE, &limit);
      const rlim_t before = limit.rlim_cur;
      andromeda::crash::install("crash-test", "1", core);
      getrlimit(RLIMIT_CORE, &limit);
      if (limit.rlim_cur != before) {
        _exit(3);
      }
      // Blocked, so the raise of the handler stays pending and the limit can be read.
      sigset_t blocked;
      sigemptyset(&blocked);
      sigaddset(&blocked, SIGABRT);
      sigprocmask(SIG_BLOCK, &blocked, nullptr);
      andromeda::crash::detail::onFatalSignal(SIGABRT, nullptr, nullptr);
      getrlimit(RLIMIT_CORE, &limit);
      _exit(limit.rlim_cur == before ? kUnchanged : static_cast<int>(limit.rlim_cur));
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  };
  using enum andromeda::crash::Core;
  CHECK_EQ(limitAfterCrash(writable, Skip, nullptr), 1);
  CHECK_EQ(limitAfterCrash("/proc/no-such-dir", Skip, nullptr), 0);
  CHECK_EQ(limitAfterCrash(writable, Skip, "1"), kUnchanged);
  CHECK_EQ(limitAfterCrash(writable, Keep, nullptr), kUnchanged);
  std::filesystem::remove_all(writable);
}

ANDROMEDA_TEST(theCoreLeavesOutOnlyMemoryWithoutContent) {
  constexpr std::size_t kSize = 64 * 1024 * 1024;
  constexpr std::size_t kMiddle = kSize / 2;
  void* const map = mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  CHECK(map != MAP_FAILED);
  // One huge page would give the untouched memory around each byte content.
  CHECK_EQ(madvise(map, kSize, MADV_NOHUGEPAGE), 0);
  auto* const memory = static_cast<char*>(map);
  const std::size_t written[] = {0, kMiddle, kSize - 1};
  for (const std::size_t at : written) {
    memory[at] = 'x';
  }

  const pid_t pid = fork();
  if (pid == 0) {
    andromeda::crash::detail::leaveUnusedMemoryOut();
    const auto from = reinterpret_cast<std::uintptr_t>(memory);
    std::size_t kept = 0;
    std::size_t contentKept = 0;
    std::uintptr_t start = 0;
    std::uintptr_t stop = 0;
    std::ifstream smaps("/proc/self/smaps");
    for (std::string line; std::getline(smaps, line);) {
      if (unsigned long a = 0, b = 0; std::sscanf(line.c_str(), "%lx-%lx ", &a, &b) == 2) {
        start = std::max<std::uintptr_t>(a, from);
        stop = std::min<std::uintptr_t>(b, from + kSize);
      } else if (line.starts_with("VmFlags:") && start < stop && !line.contains(" dd")) {
        kept += stop - start;
        contentKept += static_cast<std::size_t>(
            std::ranges::count_if(written, [&](std::size_t at) { return from + at >= start && from + at < stop; }));
      }
    }
    _exit(contentKept == std::size(written) && kept < kSize / 64 ? 0 : 1);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  munmap(map, kSize);
}

ANDROMEDA_TEST(twoThreadsCrashingAtOnceWriteOneCleanReport) {
  for (int round = 0; round < 20; ++round) {
    char pattern[] = "/tmp/crash-capture-XXXXXX";
    const std::string stateHome = mkdtemp(pattern);
    const pid_t pid = fork();
    if (pid == 0) {
      twoThreadsCrashingChild(stateHome);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    int files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(stateHome + "/andromeda/crashes")) {
      ++files;
      const std::string report = readFile(entry.path());
      CHECK_EQ(countOf(report, "component: "), std::size_t{1});
      CHECK_EQ(countOf(report, "backtrace:\n"), std::size_t{1});
      CHECK(report.ends_with("take a while to write\n"));
    }
    CHECK_EQ(files, 1);
    std::filesystem::remove_all(stateHome);
  }
}

ANDROMEDA_TEST(handlerInstallsWithoutAWritableCrashDirectory) {
  const pid_t pid = fork();
  if (pid == 0) {
    const rlimit noCore{0, 0};
    setrlimit(RLIMIT_CORE, &noCore);
    setenv("XDG_STATE_HOME", "/proc/no-such-dir", 1);
    setenv("HOME", "/proc/no-such-home", 1);
    andromeda::crash::install("crash-test", "1");
    struct sigaction current{};
    sigaction(SIGSEGV, nullptr, &current);
    if ((current.sa_flags & SA_SIGINFO) == 0) {
      _exit(3);
    }
    _exit(faultOuter(0));
  }
  int status = 0;
  waitpid(pid, &status, 0);
  CHECK(WIFSIGNALED(status));
  CHECK_EQ(WIFSIGNALED(status) ? WTERMSIG(status) : -WEXITSTATUS(status), SIGSEGV);
}

ANDROMEDA_TEST(fatalSignalWritesReportAndStillDies) {
  char pattern[] = "/tmp/crash-capture-XXXXXX";
  const std::string stateHome = mkdtemp(pattern);

  const pid_t pid = fork();
  if (pid == 0) {
    crashingChild(stateHome);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  CHECK(WIFSIGNALED(status));
  CHECK_EQ(WTERMSIG(status), SIGSEGV);

  const std::filesystem::path dir = stateHome + "/andromeda/crashes";
  std::string report;
  std::string name;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    name = entry.path().filename().string();
    std::ifstream in(entry.path());
    std::stringstream text;
    text << in.rdbuf();
    report = text.str();
  }
  CHECK(name.starts_with("crash-test-"));
  CHECK(name.ends_with("-" + std::to_string(pid) + ".txt"));
  CHECK(report.contains("component: crash-test\n"));
  CHECK(report.contains("version: 9.8.7 (g1234abc)\n"));
  CHECK(report.contains("signal: SIGSEGV (11)\n"));
  CHECK(report.contains("pid: " + std::to_string(pid) + "\n"));

  int frames = 0;
  bool firstFrameInTest = false;
  std::istringstream lines(report);
  for (std::string line; std::getline(lines, line);) {
    if (line.starts_with("#") && line.contains("+0x")) {
      if (frames == 0) {
        firstFrameInTest = line.contains("crash-capture-test+");
      }
      ++frames;
    }
  }
  CHECK(frames >= 3);
  CHECK(firstFrameInTest);

  // The build ID of this very file, as `readelf -n` prints it.
  char self[4096];
  const ssize_t length = readlink("/proc/self/exe", self, sizeof(self));
  const std::string module = "\n" + std::string(self, static_cast<std::size_t>(length)) + " ";
  const auto modules = report.find("modules:\n");
  const auto own = report.find(module, modules);
  CHECK(modules != std::string::npos && own != std::string::npos);
  const std::string id = report.substr(own + module.size(), report.find('\n', own + 1) - own - module.size());
  FILE* readelf = popen(("readelf -n " + std::string(self, static_cast<std::size_t>(length))).c_str(), "r");
  std::string notes(64 * 1024, '\0');
  notes.resize(readelf != nullptr ? std::fread(notes.data(), 1, notes.size(), readelf) : 0);
  if (readelf != nullptr) {
    pclose(readelf);
  }
  CHECK_EQ(id.size(), std::size_t{40});
  CHECK(notes.contains("Build ID: " + id));

  const auto logAt = report.find("log:\n");
  CHECK(logAt != std::string::npos);
  CHECK(report.contains("E [render] last line before the fault\n"));
  CHECK(report.contains("I [test] line 249\n"));
  // The ring keeps only the last 200 lines: 51 of the 251 are gone.
  CHECK(!report.contains("I [test] line 50\n"));
  CHECK(report.contains("I [test] line 51\n"));

  std::filesystem::remove_all(stateHome);
}

int main() { return RUN_TESTS(); }
