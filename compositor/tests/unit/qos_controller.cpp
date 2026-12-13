#include "core/systemd_units.h"
#include "qos/controller.h"
#include "qos/holds.h"

#include "check.h"

#include <wayland-server-core.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <unistd.h>

using andromeda::SystemdUnits;
using andromeda::qos::Controller;
using andromeda::qos::registry;
using andromeda::qos::Rule;
using andromeda::qos::Snapshot;
using andromeda::qos::Tier;

namespace {

  constexpr const char* kAppSlice = "/user.slice/user-1000.slice/user@1000.service/app.slice/";
  constexpr const char* kTerminal = "app-andromeda-dev.andromeda.Terminal-50.scope";
  constexpr const char* kShellScope = "app-andromeda-dev.andromeda.Terminal-3531s4.scope";
  constexpr const char* kEditor = "app-org.example.Editor-1.scope";
  constexpr const char* kBrowser = "app-org.example.Browser-600.scope";
  constexpr const char* kLaunch = "app-andromeda-launch.sh-22.scope";

  class FakeUnits : public SystemdUnits {
  public:
    FakeUnits() : SystemdUnits(nullptr) {}
    void setProperties(const std::string& unit, const Properties& /*properties*/) override { touched.push_back(unit); }
    bool setFrozen(const std::string& unit, bool /*frozen*/, std::function<void(bool)> /*done*/) override {
      touched.push_back(unit);
      return true;
    }
    bool startScope(const std::string& unit, int pid, std::function<void(bool)> /*done*/, const ScopeOptions& /*options*/)
        override {
      started[pid] = unit;
      return true;
    }
    std::vector<std::string> touched;
    std::map<int, std::string> started;
  };

  void write(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << text;
  }

  // A /proc and /sys tree: the terminal window (pid 100) runs a shell (pid 200) in a ptyd shell scope; that shell
  // started a windowed app (pid 400) and a build (pid 201). The editor (pid 300) has its own scope; a shell started
  // from it (pid 500) runs there too. The browser (pid 600) moved into its own scope after it forked its renderer host
// (pid 601), which stays in the launch scope; its audio service (pid 602) was forked after the move.
  struct Fixture {
    Fixture() {
      root = std::filesystem::temp_directory_path() / std::format("qos-controller-{}", getpid());
      std::filesystem::remove_all(root);
      const auto process = [this](int pid, const std::string& unit, const std::string& children = {}) {
        write(root / std::format("proc/{}/cgroup", pid), std::format("0::{}{}\n", kAppSlice, unit));
        write(root / std::format("proc/{}/comm", pid), "app\n");
        write(root / std::format("proc/{}/stat", pid), std::format("{} (app) S 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 7\n", pid));
        write(root / std::format("proc/{}/task/{}/children", pid, pid), children);
        std::filesystem::create_directories(root / std::format("sys/fs/cgroup{}{}", kAppSlice, unit));
      };
      write(root / "proc/self/cgroup", std::format("0::{}andromeda.service\n", kAppSlice));
      process(100, kTerminal, "200 ");
      process(200, kShellScope, "201 400 ");
      process(201, kShellScope);
      process(400, kShellScope);
      process(300, kEditor);
      process(500, kEditor);
      process(600, kBrowser, "601 602 ");
      process(601, kLaunch);
      process(602, kBrowser);
      write(root / "power/BAT0/type", "Battery\n");
      write(root / "power/BAT0/status", "Discharging\n");
      setenv("ANDROMEDA_QOS_TEST_POWER_SUPPLY", (root / "power").c_str(), 1);
      setenv("ANDROMEDA_QOS_TEST_DELAYS_MS", "20,40", 1);
      registry().apps.clear();
      loop = wl_event_loop_create();
    }
    ~Fixture() {
      wl_event_loop_destroy(loop);
      std::filesystem::remove_all(root);
    }
    // Runs the loop for `ms`: idle evaluations and policy timers.
    void run(int ms) const {
      const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
      while (std::chrono::steady_clock::now() < end) {
        wl_event_loop_dispatch_idle(loop);
        wl_event_loop_dispatch(loop, 5);
      }
    }
    std::filesystem::path root;
    wl_event_loop* loop = nullptr;
  };

  Snapshot::Window window(pid_t pid, bool hidden, Rule rule = Rule::Normal, bool thawShown = false) {
    return {.pid = pid, .hidden = hidden, .screenCast = false, .rule = rule, .adoptable = true, .thawShown = thawShown, .appId = {}};
  }

  // A cgroup of 400 MiB that a reclaim pass can write to: memory.reclaim takes the asked bytes as text.
  std::filesystem::path reclaimable(const Fixture& fixture, const std::string& unit) {
    const std::filesystem::path dir = fixture.root / std::format("sys/fs/cgroup{}{}", kAppSlice, unit);
    write(dir / "memory.current", "419430400\n");
    write(dir / "memory.stat", "workingset_refault_anon 0\nworkingset_refault_file 0\n");
    write(dir / "memory.reclaim", "");
    return dir / "memory.reclaim";
  }

  std::string contents(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  // Sets a variable for one test.
  class EnvOverride {
  public:
    EnvOverride(const char* name, const char* value) : m_name(name) { setenv(name, value, 1); }
    ~EnvOverride() { unsetenv(m_name); }
    EnvOverride(const EnvOverride&) = delete;
    EnvOverride& operator=(const EnvOverride&) = delete;

  private:
    const char* m_name;
  };

  // Runs until the file holds exactly `text` or 3 s pass.
  bool waitForContents(const Fixture& fixture, const std::filesystem::path& path, const std::string& text) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < end) {
      fixture.run(10);
      if (contents(path) == text) {
        return true;
      }
    }
    return false;
  }

  // Runs until the file has text or 3 s pass.
  bool waitForText(const Fixture& fixture, const std::filesystem::path& path) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < end) {
      fixture.run(10);
      if (!contents(path).empty()) {
        return true;
      }
    }
    return false;
  }

} // namespace

ANDROMEDA_TEST(aHiddenTerminalAndItsShellJobsAreNeverThrottled) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(100, true, Rule::NeverThrottle), window(300, true)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  fixture.run(150);
  CHECK(registry().apps.at(kTerminal).tier <= Tier::Visible);
  CHECK(!registry().apps.at(kTerminal).frozen);
  CHECK(!registry().apps.contains(kShellScope));
  CHECK(!std::ranges::contains(units.touched, std::string(kShellScope)));
  // Balanced on battery: the hidden editor drops to one core after both delays.
  CHECK(registry().apps.at(kEditor).tier == Tier::HiddenLong);
}

ANDROMEDA_TEST(aWindowedAppStartedFromATerminalShellGetsItsOwnScope) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(100, false, Rule::NeverThrottle), window(400, false)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  fixture.run(10);
  CHECK(units.started.contains(400));
  CHECK(!units.started.contains(200));
  CHECK(!units.started.contains(201));
}

ANDROMEDA_TEST(focusRaisesAThrottledAppAtOnce) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, true)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  fixture.run(150);
  CHECK(registry().apps.at(kEditor).tier == Tier::HiddenLong);
  snapshot.windows = {window(300, false)};
  controller.focus(300);
  wl_event_loop_dispatch_idle(fixture.loop);
  CHECK(registry().apps.at(kEditor).tier == Tier::Focus);
}

ANDROMEDA_TEST(aShellInsideAnAppUnitTakesThatUnitOutOfQos) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, true)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  fixture.run(150);
  CHECK(registry().apps.at(kEditor).tier == Tier::HiddenLong);
  // The shell starts inside the editor's unit: the unit goes back to the defaults and stays out while the shell runs.
  snapshot.shellPids = {500};
  units.touched.clear();
  controller.schedule();
  fixture.run(150);
  CHECK(!registry().apps.contains(kEditor));
  CHECK(units.touched.size() == 1);
  controller.focus(500);
  controller.focus(300);
  fixture.run(10);
  CHECK(!registry().apps.contains(kEditor));
}

ANDROMEDA_TEST(aHiddenSplitAppThatPlaysAudioFreezesInNoScope) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(600, true)};
  snapshot.activity = {{.pid = 602, .audio = true}};
  registry().freezeHidden = true;
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  fixture.run(150);
  CHECK(!registry().apps.at(kBrowser).frozen);
  CHECK(!registry().apps.at(kLaunch).frozen);
  snapshot.activity.clear();
  controller.schedule();
  fixture.run(150);
  CHECK(registry().apps.at(kBrowser).frozen);
  CHECK(registry().apps.at(kLaunch).frozen);
  registry().freezeHidden = false;
}

// The browser is hidden on battery, so its pass proves the controller reclaims at all; the editor in each test below
// must not get one in the same time.
ANDROMEDA_TEST(aTierRaisedByAHoldIsNotReclaimed) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, false), window(600, true)};
  const std::filesystem::path editor = reclaimable(fixture, kEditor);
  const std::filesystem::path browser = reclaimable(fixture, kBrowser);
  CHECK(registry().holds.holdTier(":1.5", kEditor, Tier::HiddenLong, "thermal", true).has_value());
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(waitForText(fixture, browser));
  fixture.run(100);
  CHECK(registry().apps.at(kEditor).tier == Tier::HiddenLong);
  CHECK(contents(editor).empty());
  registry().holds.releaseOwner(":1.5");
}

// A memory.relief freeze on mains: the policy keeps the hidden app at the visible tier and the hold freezes it.
ANDROMEDA_TEST(aFreezeHoldOnAHiddenAppOfTheVisibleTierGetsOnePass) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.optimizeBackgroundApps = false;
  snapshot.windows = {window(300, true)};
  write(fixture.root / "power/BAT0/status", "Charging\n");
  const EnvOverride interval("ANDROMEDA_QOS_TEST_RECLAIM_MS", "50");
  const std::filesystem::path editor = reclaimable(fixture, kEditor);
  CHECK(registry().holds.holdFreeze(":1.5", kEditor, "memory.relief", true).has_value());
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(waitForText(fixture, editor));
  CHECK(registry().apps.at(kEditor).tier == Tier::Visible);
  CHECK(registry().apps.at(kEditor).frozen);
  CHECK(waitForContents(fixture, editor, "37748736"));
  // One pass per freeze: its own refill and several intervals later nothing writes again.
  write(editor, "x");
  fixture.run(400);
  CHECK_EQ(contents(editor), std::string("x"));
  registry().holds.releaseOwner(":1.5");
}

// A running app refills memory.current while a pass runs, so the bytes a pass took are the chunks the kernel accepted,
// not memory.current before minus after (the fixture's file never changes: that would read 0 and never back off).
ANDROMEDA_TEST(aRefaultingAppIsGivenASmallerPassNextTimeWhateverMemoryCurrentDid) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, false), window(600, true)};
  const EnvOverride interval("ANDROMEDA_QOS_TEST_RECLAIM_MS", "50");
  const std::filesystem::path editor = reclaimable(fixture, kEditor);
  const std::filesystem::path browser = reclaimable(fixture, kBrowser);
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  // 25 % of 400 MiB in chunks of 64 and 36 MiB.
  CHECK(waitForContents(fixture, browser, "37748736"));
  const auto pageBytes = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
  write(
      browser.parent_path() / "memory.stat",
      std::format("workingset_refault_anon 0\nworkingset_refault_file {}\n", 50ULL * 1024 * 1024 / pageBytes)
  );
  // Half of 25 % in one chunk.
  CHECK(waitForContents(fixture, browser, "52428800"));
  CHECK(contents(editor).empty());
}

ANDROMEDA_TEST(aScopeTheUserReachesForIsNotReclaimed) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, true, Rule::Normal, true), window(600, true)};
  const std::filesystem::path editor = reclaimable(fixture, kEditor);
  const std::filesystem::path browser = reclaimable(fixture, kBrowser);
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.holdThawIntent(true);
  controller.schedule();
  CHECK(waitForText(fixture, browser));
  fixture.run(100);
  CHECK(contents(editor).empty());
  controller.holdThawIntent(false);
}

int main() { return RUN_TESTS(); }
