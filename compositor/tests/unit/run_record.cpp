#include "protocols/run_record.h"

#include "check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;
  namespace record = andromeda::run_record;

  // Its own XDG directories, removed at the end.
  struct Home {
    fs::path root;

    Home() {
      char pattern[] = "/tmp/run-record-XXXXXX";
      root = mkdtemp(pattern);
      setenv("XDG_STATE_HOME", root.c_str(), 1);
      setenv("XDG_CACHE_HOME", root.c_str(), 1);
      fs::create_directories(root / "andromeda");
    }
    ~Home() { fs::remove_all(root); }

    [[nodiscard]] fs::path log() const { return root / "andromeda/test.log"; }

    void addLine(const std::string& text) const {
      std::ofstream(log(), std::ios::app)
          << record::detail::logTime(std::time(nullptr))
          << ".000 [INF] "
          << text
          << "\n";
    }

    [[nodiscard]] std::vector<std::string> files(const char* dir) const {
      std::vector<std::string> names;
      std::error_code ec;
      for (const auto& entry : fs::directory_iterator(root / "andromeda" / dir, ec)) {
        names.push_back(entry.path().filename().string());
      }
      std::ranges::sort(names);
      return names;
    }

    [[nodiscard]] std::string report(const std::string& name) const {
      return record::detail::readFile(root / "andromeda/crashes" / name);
    }
  };

  enum class End { Clean, Killed, Crashed };

  // One run of `component` in its own process; returns its pid.
  pid_t runOnce(const Home& home, const std::string& component, End end) {
    const pid_t pid = fork();
    if (pid == 0) {
      const rlimit noCore{0, 0};
      setrlimit(RLIMIT_CORE, &noCore);
      const record::LogEnd log = record::logEnd("test.log");
      andromeda::crash::install(component, "1.2 (gabc)");
      record::RunRecord run(component, "1.2 (gabc)", log);
      home.addLine("the last thing " + component + " did");
      const fs::path note = home.root / "andromeda/running" / (component + "-" + std::to_string(getpid()) + ".txt");
      // The note is a file before it has its text; log_from is its last line.
      while (!record::detail::parseNote(record::detail::readFile(note)).contains("log_from")) {
        usleep(1000);
      }
      if (end == End::Killed) {
        raise(SIGKILL);
      }
      if (end == End::Crashed) {
        abort();
      }
      run.endedCleanly();
      _exit(0);
    }
    waitpid(pid, nullptr, 0);
    return pid;
  }

} // namespace

ANDROMEDA_TEST(aCleanEndLeavesNothing) {
  const Home home;
  runOnce(home, "andromeda", End::Clean);
  runOnce(home, "andromeda", End::Clean);
  CHECK(home.files("running").empty());
  CHECK(home.files("crashes").empty());
}

ANDROMEDA_TEST(theNextRunReportsAKilledOneWithItsLastLines) {
  const Home home;
  home.addLine("a line of an earlier day");
  // Times are whole seconds: the earlier line must be older than the run.
  sleep(1);
  const pid_t killed = runOnce(home, "andromeda", End::Killed);
  CHECK_EQ(home.files("running").size(), std::size_t{1});
  runOnce(home, "andromeda", End::Clean);
  CHECK(home.files("running").empty());
  const auto reports = home.files("crashes");
  CHECK_EQ(reports.size(), std::size_t{1});
  CHECK(
      !reports.empty()
      && reports[0].starts_with("andromeda-")
      && reports[0].ends_with("-" + std::to_string(killed) + ".txt")
  );
  const std::string text = reports.empty() ? "" : home.report(reports[0]);
  CHECK(text.starts_with(
      "component: andromeda\nversion: 1.2 (gabc)\npid: " + std::to_string(killed) + "\nsignal: killed\n"
  ));
  CHECK(text.contains("the last thing andromeda did\n"));
  CHECK(!text.contains("a line of an earlier day"));
}

ANDROMEDA_TEST(aRunOfAnEarlierBootIsAPowerOffAndNamesItsFreeze) {
  const Home home;
  const pid_t lost = runOnce(home, "andromeda-shell", End::Killed);
  const fs::path note = home.root / "andromeda/running" / ("andromeda-shell-" + std::to_string(lost) + ".txt");
  std::string text = record::detail::readFile(note);
  text.replace(text.find("boot: ") + 6, 32, std::string(32, 'e'));
  std::ofstream(note) << text;
  fs::create_directories(home.root / "andromeda/crashes");
  const std::string freeze = "andromeda-shell-20261223T101500Z-" + std::to_string(lost) + "-freeze.txt";
  std::ofstream(home.root / "andromeda/crashes" / freeze) << "component: andromeda-shell\nsignal: freeze\n";

  // The shell's record is not the compositor's to report.
  runOnce(home, "andromeda", End::Clean);
  CHECK_EQ(home.files("crashes").size(), std::size_t{1});

  runOnce(home, "andromeda-shell", End::Clean);
  std::string report;
  for (const auto& name : home.files("crashes")) {
    if (name != freeze) {
      report = home.report(name);
    }
  }
  CHECK(report.contains("signal: power-off\n"));
  CHECK(report.contains("the PC restarted or lost power while it ran; it had frozen before: "));
  CHECK(report.contains(freeze));
}

ANDROMEDA_TEST(aCrashFileIsTheOnlyReportOfItsRun) {
  const Home home;
  runOnce(home, "andromeda", End::Crashed);
  runOnce(home, "andromeda", End::Clean);
  const auto reports = home.files("crashes");
  CHECK_EQ(reports.size(), std::size_t{1});
  CHECK(!reports.empty() && home.report(reports[0]).contains("signal: SIGABRT (6)\n"));
  CHECK(home.files("running").empty());
}

ANDROMEDA_TEST(aRunThatEndedItselfInAFreezeHasItsReport) {
  const Home home;
  const pid_t hung = runOnce(home, "andromeda-shell", End::Killed);
  fs::create_directories(home.root / "andromeda/crashes");
  const std::string freeze = "andromeda-shell-20261223T101500Z-" + std::to_string(hung) + "-freeze.txt";
  std::ofstream(home.root / "andromeda/crashes" / freeze)
      << "component: andromeda-shell\nsignal: freeze\n"
      << andromeda::crash::kFrozenEnd
      << "15000 ms, for a new start\n";
  runOnce(home, "andromeda-shell", End::Clean);
  CHECK_EQ(home.files("crashes").size(), std::size_t{1});
  CHECK(home.files("running").empty());
}

ANDROMEDA_TEST(aRunThatStillRunsIsLeftAlone) {
  const Home home;
  int ready[2];
  CHECK_EQ(pipe(ready), 0);
  const pid_t other = fork();
  if (other == 0) {
    record::RunRecord run("andromeda", "1", record::logEnd("test.log"));
    while (home.files("running").empty()) {
      usleep(1000);
    }
    (void)!write(ready[1], "x", 1);
    pause();
    _exit(0);
  }
  char byte = 0;
  (void)!read(ready[0], &byte, 1);
  runOnce(home, "andromeda", End::Clean);
  CHECK_EQ(home.files("running").size(), std::size_t{1});
  CHECK(home.files("crashes").empty());
  kill(other, SIGKILL);
  waitpid(other, nullptr, 0);
}

ANDROMEDA_TEST(onlyTheNewestReportsStay) {
  const Home home;
  const fs::path dir = home.root / "andromeda/crashes";
  fs::create_directories(dir);
  const auto now = fs::file_time_type::clock::now();
  for (int i = 0; i < 30; ++i) {
    for (const char* component : {"andromeda", "andromeda-shell"}) {
      const fs::path path = dir / (std::string(component) + "-20261223T1015" + std::to_string(10 + i) + "Z-1.txt");
      std::ofstream(path) << "component: x\n";
      fs::last_write_time(path, now - std::chrono::minutes(60 - i));
    }
  }
  runOnce(home, "andromeda", End::Clean);
  const auto left = home.files("crashes");
  CHECK_EQ(left.size(), std::size_t{50});
  CHECK(std::ranges::find(left, "andromeda-20261223T101519Z-1.txt") == left.end());
  CHECK(std::ranges::find(left, "andromeda-20261223T101520Z-1.txt") != left.end());
}

int main() { return RUN_TESTS(); }
