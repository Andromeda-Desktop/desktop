#include "core/systemd_units.h"
#include "qos/controller.h"
#include "qos/holds.h"

#include "check.h"
#include "private_bus.h"

#include <wayland-server-core.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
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
  constexpr const char* kNested = "dev-headless-1a2b.scope";
  constexpr const char* kSnap = "snap.firefox.firefox-3f1c0a5e-7d0b-4a0e-9a53-6b1b8a1f2c4d.scope";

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
// (pid 601), which stays in the launch scope; its audio service (pid 602) was forked after the move. A nested session
// (pid 700, `just dev-nested`) runs in its tools/scope.sh scope, a snap (pid 800) in the one snapd made.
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
      process(700, kNested);
      process(800, kSnap);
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
    // Runs the loop for `ms`, one turn at least: idle evaluations and policy timers.
    void run(int ms) const {
      const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
      do {
        wl_event_loop_dispatch_idle(loop);
        wl_event_loop_dispatch(loop, 5);
      } while (std::chrono::steady_clock::now() < end);
    }
    // Runs the loop until `done` or 3 s pass. For a state that comes after the policy delays: on a busy machine a turn
    // can take longer than the delays, so a fixed wait can end before the evaluation that reaches the state.
    bool runUntil(const std::function<bool()>& done) const {
      const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (!done()) {
        if (std::chrono::steady_clock::now() >= end) {
          return false;
        }
        run(5);
      }
      return true;
    }
    std::filesystem::path root;
    wl_event_loop* loop = nullptr;
  };

  Snapshot::Window window(pid_t pid, bool hidden, Rule rule = Rule::Normal, bool thawShown = false,
                          std::string appId = {}) {
    return {.pid = pid, .hidden = hidden, .screenCast = false, .rule = rule, .adoptable = true, .thawShown = thawShown,
            .appId = std::move(appId)};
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

  constexpr std::uint64_t kMiB = 1ULL << 20;
  constexpr std::uint64_t kChunkBytes = 16 * kMiB;

  // What a pass of `bytes` writes to memory.reclaim: one decimal text per chunk of at most 16 MiB, in order.
  std::string passText(std::uint64_t bytes) {
    std::string text;
    while (bytes > 0) {
      const std::uint64_t chunk = std::min(bytes, kChunkBytes);
      text += std::to_string(chunk);
      bytes -= chunk;
    }
    return text;
  }

  // Replaces a scope's memory.reclaim with a FIFO that a thread drains, so a test sees every chunk of every pass in
  // order (a plain file keeps only the last write: the kernel file is overwritten without truncation).
  class PassLog {
  public:
    explicit PassLog(const std::filesystem::path& path) {
      std::filesystem::remove(path);
      mkfifo(path.c_str(), 0600);
      m_fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
      m_thread = std::thread([this] {
        while (!m_stop.load()) {
          pollfd entry{.fd = m_fd, .events = POLLIN, .revents = 0};
          if (poll(&entry, 1, 20) <= 0) {
            continue;
          }
          char buffer[256];
          const ssize_t got = read(m_fd, buffer, sizeof buffer);
          if (got > 0) {
            const std::scoped_lock lock(m_mutex);
            m_text.append(buffer, static_cast<std::size_t>(got));
          }
        }
      });
    }
    ~PassLog() {
      m_stop.store(true);
      m_thread.join();
      close(m_fd);
    }
    PassLog(const PassLog&) = delete;
    PassLog& operator=(const PassLog&) = delete;

    std::string text() const {
      const std::scoped_lock lock(m_mutex);
      return m_text;
    }

  private:
    int m_fd = -1;
    std::atomic<bool> m_stop{false};
    mutable std::mutex m_mutex;
    std::string m_text;
    std::thread m_thread;
  };

  bool reaches(const Fixture& fixture, const std::string& unit, Tier tier) {
    return fixture.runUntil([&unit, tier] {
      const auto app = registry().apps.find(unit);
      return app != registry().apps.end() && app->second.tier == tier;
    });
  }

  bool freezes(const Fixture& fixture, const std::string& unit) {
    return fixture.runUntil([&unit] {
      const auto app = registry().apps.find(unit);
      return app != registry().apps.end() && app->second.frozen;
    });
  }

  // Runs until the log holds exactly `text` or 3 s pass.
  bool waitForLog(const Fixture& fixture, const PassLog& log, const std::string& text) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < end) {
      fixture.run(10);
      if (log.text() == text) {
        return true;
      }
    }
    return false;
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

  // org.freedesktop.systemd1 on a private bus. It notes every call with the unit it names, and answers each one
  // unless `silent`.
  class FakeManager {
  public:
    explicit FakeManager(const std::string& address) {
      if (sd_bus_new(&m_bus) < 0
          || sd_bus_set_address(m_bus, address.c_str()) < 0
          || sd_bus_set_bus_client(m_bus, 1) < 0
          || sd_bus_start(m_bus) < 0
          || sd_bus_add_filter(m_bus, nullptr, onMessage, this) < 0
          || sd_bus_request_name(m_bus, "org.freedesktop.systemd1", 0) < 0) {
        std::perror("fake systemd");
        std::exit(2);
      }
    }
    ~FakeManager() { sd_bus_flush_close_unref(m_bus); }
    FakeManager(const FakeManager&) = delete;
    FakeManager& operator=(const FakeManager&) = delete;

    void process() {
      while (sd_bus_process(m_bus, nullptr) > 0) {
      }
    }
    [[nodiscard]] bool saw(const std::string& call) const { return std::ranges::contains(calls, call); }

    std::vector<std::string> calls; // "<method> <unit>"
    bool silent = false;

  private:
    static int onMessage(sd_bus_message* message, void* data, sd_bus_error* /*error*/) {
      auto* self = static_cast<FakeManager*>(data);
      const char* unit = nullptr;
      if (sd_bus_message_is_method_call(message, "org.freedesktop.systemd1.Manager", nullptr) <= 0
          || sd_bus_message_read(message, "s", &unit) < 0) {
        return 0;
      }
      self->calls.push_back(std::format("{} {}", sd_bus_message_get_member(message), unit));
      return self->silent ? 1 : sd_bus_reply_method_return(message, "");
    }

    sd_bus* m_bus = nullptr;
  };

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
  // Balanced on battery: the hidden editor drops to one core after both delays.
  CHECK(reaches(fixture, kEditor, Tier::HiddenLong));
  CHECK(registry().apps.at(kTerminal).tier <= Tier::Visible);
  CHECK(!registry().apps.at(kTerminal).frozen);
  CHECK(!registry().apps.contains(kShellScope));
  CHECK(!std::ranges::contains(units.touched, std::string(kShellScope)));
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

ANDROMEDA_TEST(aHiddenNestedSessionInItsDevScopeIsThrottled) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(700, true)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(reaches(fixture, kNested, Tier::HiddenLong));
  CHECK(!units.started.contains(700));
}

ANDROMEDA_TEST(focusRaisesAThrottledAppAtOnce) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, true)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(reaches(fixture, kEditor, Tier::HiddenLong));
  snapshot.windows = {window(300, false)};
  controller.focus(300);
  wl_event_loop_dispatch_idle(fixture.loop);
  CHECK(registry().apps.at(kEditor).tier == Tier::Focus);
}

ANDROMEDA_TEST(aSnapIsAnAppAndItsEndIsRemembered) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(800, false, Rule::Normal, false, "firefox")};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.focus(800);
  controller.schedule();
  CHECK(reaches(fixture, kSnap, Tier::Focus));
  CHECK_EQ(registry().apps.at(kSnap).windows, 1);
  CHECK(!units.started.contains(800));
  std::filesystem::remove_all(fixture.root / std::format("sys/fs/cgroup{}{}", kAppSlice, kSnap));
  snapshot.windows.clear();
  controller.schedule();
  CHECK(fixture.runUntil([] { return !registry().apps.contains(kSnap); }));
  CHECK(registry().ended.find(kSnap) == "firefox");
}

ANDROMEDA_TEST(anAppWithoutWindowsKnowsSinceWhen) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, false)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(fixture.runUntil([] { return registry().apps.contains(kEditor); }));
  CHECK_EQ(registry().apps.at(kEditor).windowlessSinceMs, 0U);
  snapshot.windows.clear();
  controller.schedule();
  CHECK(fixture.runUntil([] { return registry().apps.at(kEditor).windowlessSinceMs != 0; }));
  CHECK_EQ(registry().apps.at(kEditor).windows, 0);
  const std::uint64_t since = registry().apps.at(kEditor).windowlessSinceMs;
  fixture.run(20);
  controller.schedule();
  fixture.run(20);
  CHECK_EQ(registry().apps.at(kEditor).windowlessSinceMs, since);
}

ANDROMEDA_TEST(aShellInsideAnAppUnitTakesThatUnitOutOfQos) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, true)};
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(reaches(fixture, kEditor, Tier::HiddenLong));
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
  CHECK(freezes(fixture, kBrowser));
  CHECK(freezes(fixture, kLaunch));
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
  const PassLog editor(reclaimable(fixture, kEditor));
  CHECK(registry().holds.holdFreeze(":1.5", kEditor, "memory.relief", true).has_value());
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(waitForLog(fixture, editor, passText(100 * kMiB)));
  CHECK(registry().apps.at(kEditor).tier == Tier::Visible);
  CHECK(registry().apps.at(kEditor).frozen);
  // One pass per freeze: several intervals later nothing was written again.
  fixture.run(400);
  CHECK_EQ(editor.text(), passText(100 * kMiB));
  registry().holds.releaseOwner(":1.5");
}

// A running app refills memory.current while a pass runs, so the bytes a pass took are the chunks the kernel accepted,
// not memory.current before minus after (the fixture's file never changes: that would read 0 and never back off).
ANDROMEDA_TEST(aRefaultingAppIsGivenASmallerPassNextTimeWhateverMemoryCurrentDid) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(300, false), window(600, true)};
  // Long enough to see the first pass and write the refaults before the second one, on a busy machine too.
  const EnvOverride interval("ANDROMEDA_QOS_TEST_RECLAIM_MS", "500");
  const std::filesystem::path editor = reclaimable(fixture, kEditor);
  const PassLog browser(reclaimable(fixture, kBrowser));
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  // 25 % of 400 MiB, every write at most 16 MiB.
  CHECK(waitForLog(fixture, browser, passText(100 * kMiB)));
  const auto pageBytes = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
  write(
      fixture.root / std::format("sys/fs/cgroup{}{}/memory.stat", kAppSlice, kBrowser),
      std::format("workingset_refault_anon 0\nworkingset_refault_file {}\n", 50 * kMiB / pageBytes)
  );
  // Half of it.
  CHECK(waitForLog(fixture, browser, passText(100 * kMiB) + passText(50 * kMiB)));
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

ANDROMEDA_TEST(anOpenThatNamesAFrozenAppThawsItUntilTheOpenEnds) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(600, true, Rule::Normal, false, "org.example.Browser"),
                      window(300, true, Rule::Normal, false, "org.example.Editor")};
  registry().freezeHidden = true;
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  controller.schedule();
  CHECK(freezes(fixture, kBrowser));
  CHECK(freezes(fixture, kLaunch));
  CHECK(freezes(fixture, kEditor));
  snapshot.openTargets = {"org.example.browser"};
  controller.schedule();
  fixture.run(10);
  CHECK(!registry().apps.at(kBrowser).frozen);
  CHECK(!registry().apps.at(kLaunch).frozen);
  CHECK(registry().apps.at(kEditor).frozen);
  snapshot.openTargets.clear();
  controller.schedule();
  fixture.run(10);
  CHECK(registry().apps.at(kBrowser).frozen);
  CHECK(registry().apps.at(kLaunch).frozen);
  registry().freezeHidden = false;
}

// A memory.relief freeze: a launch that names the app reaches a process that must answer it, and a window the user sees
// must draw. The hold still freezes the app once it is hidden and nobody opens it.
ANDROMEDA_TEST(aFreezeHoldEndsWhileTheAppIsOpenedOrVisible) {
  Fixture fixture;
  FakeUnits units;
  Snapshot snapshot;
  snapshot.windows = {window(600, true, Rule::Normal, false, "org.example.Browser")};
  write(fixture.root / "power/BAT0/status", "Charging\n");
  CHECK(registry().holds.holdFreeze(":1.5", kBrowser, "memory.relief", true).has_value());
  Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
  const auto frozenWith = [&] {
    controller.schedule();
    fixture.run(10);
    return registry().apps.at(kBrowser).frozen;
  };
  CHECK(frozenWith());
  snapshot.openTargets = {"org.example.Browser"};
  CHECK(!frozenWith());
  snapshot.openTargets.clear();
  CHECK(frozenWith());
  snapshot.windows.front().hidden = false;
  CHECK(!frozenWith());
  snapshot.windows.clear();
  CHECK(frozenWith());
  snapshot.openTargets = {"org.example.Browser"};
  CHECK(!frozenWith());
  snapshot.openTargets.clear();
  CHECK(frozenWith());
  snapshot.opensUnknown = true;
  CHECK(!frozenWith());
  registry().holds.releaseOwner(":1.5");
}

// The bus goes while systemd still owes the answer to a freeze, and the app comes back to the front meanwhile.
ANDROMEDA_TEST(anAppFollowsItsTierAgainAfterTheBusCameBack) {
  Fixture fixture;
  PrivateBus daemon{.address = "unix:path=" + (fixture.root / "bus").string()};
  daemon.start();
  setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address.c_str(), 1);
  auto manager = std::make_unique<FakeManager>(daemon.address);
  manager->silent = true;
  SystemdUnits units(fixture.loop);
  Snapshot snapshot;
  snapshot.windows = {window(300, true)};
  registry().freezeHidden = true;
  const std::string freeze = std::format("FreezeUnit {}", kEditor);
  const std::string properties = std::format("SetUnitProperties {}", kEditor);
  const auto sees = [&](const std::string& call) {
    return fixture.runUntil([&] {
      manager->process();
      return manager->saw(call);
    });
  };
  {
    Controller controller(fixture.loop, units, false, [&snapshot] { return snapshot; }, fixture.root.string());
    controller.schedule();
    CHECK(sees(freeze));

    daemon.stop();
    CHECK(fixture.runUntil([&units] { return !units.active(); }));
    snapshot.windows = {window(300, false)};
    controller.focus(300);
    fixture.run(10);
    CHECK(registry().apps.at(kEditor).tier == Tier::Focus);

    std::filesystem::remove(fixture.root / "bus");
    daemon.start();
    manager = std::make_unique<FakeManager>(daemon.address);
    CHECK(sees(properties));

    snapshot.windows = {window(300, true)};
    controller.schedule();
    CHECK(sees(freeze));
  }
  registry().freezeHidden = false;
  manager.reset();
  daemon.stop();
}

int main() { return RUN_TESTS(); }
