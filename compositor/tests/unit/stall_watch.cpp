#include "protocols/stall_watch.h"

#include "check.h"
#include "protocols/run_record.h"

#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

  namespace fs = std::filesystem;
  using andromeda::stall::monotonicNs;
  using andromeda::stall::Timing;
  using andromeda::stall::Watch;

  constexpr std::uint64_t kLimitNs = 300'000'000;

  struct Home {
    fs::path root;

    Home() {
      char pattern[] = "/tmp/stall-watch-XXXXXX";
      root = mkdtemp(pattern);
      setenv("XDG_STATE_HOME", root.c_str(), 1);
      setenv("XDG_CACHE_HOME", root.c_str(), 1);
    }
    ~Home() { fs::remove_all(root); }

    // The text of every report, once there are `count` or the wait is over.
    [[nodiscard]] std::string reports(int count, int waitMs) const {
      for (;; waitMs -= 20) {
        std::string text;
        int found = 0;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(root / "andromeda/crashes", ec)) {
          text += andromeda::run_record::detail::readFile(entry.path());
          ++found;
        }
        if ((count > 0 && found >= count && text.contains("log:\n")) || waitMs <= 0) {
          return text;
        }
        usleep(20'000);
      }
    }
  };

  // Blocks for good, as a lock whose holder never answers.
  [[gnu::noinline]] void waitForALock(const fs::path& path) {
    const int held = open(path.c_str(), O_RDWR | O_CREAT, 0600);
    const int wanted = open(path.c_str(), O_RDWR);
    flock(held, LOCK_EX);
    flock(wanted, LOCK_EX);
  }

  template <typename Body> pid_t child(Body body) {
    const pid_t pid = fork();
    if (pid == 0) {
      const rlimit noCore{0, 0};
      setrlimit(RLIMIT_CORE, &noCore);
      andromeda::crash::install("loop-test", "1.2 (gabc)");
      body();
      _exit(0);
    }
    return pid;
  }

  // The number behind `label`, -1 without it.
  long long msAfter(const std::string& text, std::string_view label) {
    const std::size_t at = text.find(label);
    return at == std::string::npos ? -1 : std::atoll(text.c_str() + at + label.size());
  }

  // A busy machine is late by up to a second.
  bool isAbout(long long ms, long long expected) { return ms >= expected && ms < expected + 1000; }

  void busyFor(std::uint64_t ns) {
    for (const std::uint64_t end = monotonicNs() + ns; monotonicNs() < end;) {
    }
  }

} // namespace

ANDROMEDA_TEST(aFreezeIsReportedWhileItLasts) {
  for (const Timing timing : {Timing::Lazy, Timing::Pinged}) {
    const Home home;
    const pid_t frozen = child([&home, timing] {
      Watch watch("loop-test", timing, kLimitNs);
      watch.arm(monotonicNs());
      andromeda::crash::record('I', "test", "opened the Wi-Fi page");
      waitForALock(home.root / "lock");
    });
    const std::string text = home.reports(1, 5000);
    CHECK_EQ(waitpid(frozen, nullptr, WNOHANG), 0);
    // What a held power button leaves: the process never gets to say more.
    kill(frozen, SIGKILL);
    waitpid(frozen, nullptr, 0);
    CHECK(text.starts_with("component: loop-test\nversion: 1.2 (gabc)\n"));
    CHECK(text.contains("\nsignal: freeze\n"));
    CHECK(isAbout(msAfter(text, "\nmessage: no answer for "), 300));
    CHECK(text.contains(" flock\n"));
    CHECK(text.contains("\nmodules:\n/") && text.contains("/libc.so.6 "));
    CHECK(text.contains("opened the Wi-Fi page\n"));
    CHECK(!text.contains("it went on"));
  }
}

ANDROMEDA_TEST(aPassThatEndsSaysHowLongItTook) {
  const Home home;
  const pid_t slow = child([] {
    Watch watch("loop-test", Timing::Lazy, kLimitNs);
    watch.arm(monotonicNs());
    busyFor(600'000'000);
    watch.disarm();
    watch.arm(monotonicNs());
    watch.disarm();
    usleep(100'000);
  });
  waitpid(slow, nullptr, 0);
  const std::string text = home.reports(1, 0);
  CHECK(text.contains("signal: freeze\n"));
  CHECK(isAbout(msAfter(text, "\nit went on after "), 600));
}

ANDROMEDA_TEST(shortPassesAndSleepAreNoFreeze) {
  const Home home;
  const pid_t healthy = child([] {
    Watch watch("loop-test", Timing::Lazy, kLimitNs);
    for (int i = 0; i < 12; ++i) {
      watch.arm(monotonicNs());
      busyFor(60'000'000);
      watch.disarm();
      usleep(i == 6 ? 700'000 : 1000);
    }
  });
  waitpid(healthy, nullptr, 0);
  CHECK(home.reports(0, 0).empty());
}

ANDROMEDA_TEST(aProcessThatWasStoppedDidNotFreeze) {
  const Home home;
  const pid_t stopped = child([] {
    Watch watch("loop-test", Timing::Lazy, kLimitNs);
    watch.arm(monotonicNs());
    // Stopped as a whole, as in a system sleep; a parent wakes it.
    raise(SIGSTOP);
    busyFor(50'000'000);
    watch.disarm();
    usleep(100'000);
  });
  waitpid(stopped, nullptr, WUNTRACED);
  usleep(1'200'000);
  kill(stopped, SIGCONT);
  waitpid(stopped, nullptr, 0);
  CHECK(home.reports(0, 0).empty());
}

ANDROMEDA_TEST(twoWatchesOfOneThreadReportOneFreeze) {
  const Home home;
  const pid_t frozen = child([] {
    Watch loop("loop-test", Timing::Pinged, kLimitNs);
    Watch frames("loop-test", Timing::Sampled, kLimitNs + 100'000'000);
    loop.arm(monotonicNs());
    frames.arm(monotonicNs());
    busyFor(1'000'000'000);
  });
  waitpid(frozen, nullptr, 0);
  const std::string text = home.reports(1, 0);
  CHECK(text.contains("signal: freeze\n"));
  CHECK(text.find("signal: freeze") == text.rfind("signal: freeze"));
}

ANDROMEDA_TEST(aHungProcessEndsAfterItsReport) {
  const Home home;
  const pid_t hung = child([&home] {
    Watch watch("loop-test", Timing::Lazy, kLimitNs);
    watch.endFrozen(70, [looks = 0](std::uint64_t) mutable { return ++looks == 2; });
    watch.arm(monotonicNs());
    waitForALock(home.root / "lock");
  });
  int status = 0;
  waitpid(hung, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 70);
  const std::string text = home.reports(1, 0);
  CHECK(text.contains("signal: freeze\n") && text.contains(" flock\n"));
  // The limit and one look a second later, before a third look.
  CHECK(isAbout(msAfter(text, "\nit ended itself after "), 1300));
  CHECK(text.ends_with(" ms, for a new start\n"));
}

ANDROMEDA_TEST(aPassThatComesBackKeepsItsProcess) {
  const Home home;
  const pid_t slow = child([] {
    Watch watch("loop-test", Timing::Lazy, kLimitNs);
    // Finds each pass hung, but only once it is over.
    watch.endFrozen(70, [](std::uint64_t) {
      usleep(500'000);
      return true;
    });
    watch.arm(monotonicNs());
    busyFor(500'000'000);
    watch.disarm();
    usleep(700'000);
  });
  int status = 0;
  waitpid(slow, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  CHECK(isAbout(msAfter(home.reports(1, 0), "\nit went on after "), 500));
}

int main() { return RUN_TESTS(); }
