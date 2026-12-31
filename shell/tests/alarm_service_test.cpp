// The real service on a real config store and notification manager, with clocks the test moves: an alarm rings and
// stays until it is answered, comes back after the shell went away, and one that was missed says why.
#include "alarm/alarm_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "notification/notification_manager.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

using namespace std::chrono;
using namespace std::chrono_literals;

namespace {

  void runDeferred() {
    for (const auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  struct World {
    AlarmService::Clock clock;
    std::vector<std::pair<std::string, float>> rings;
    void pass(milliseconds time, bool asleep = false) {
      clock.wall += time;
      clock.boot += time;
      clock.awake += asleep ? 0ms : time;
    }
    // Shut down for `time`.
    void off(milliseconds time) {
      clock.wall += time;
      clock.boot = clock.awake = 1min;
    }
  };

  // One run of the shell.
  struct Shell {
    explicit Shell(World& world) {
      service.initialize({
          .ring = [&world](const std::string& event, float gain) { world.rings.emplace_back(event, gain); },
          .clock = [&world] { return world.clock; },
      });
    }
    // The state file is on disk before the next run reads it.
    ~Shell() {
      runDeferred();
      TEST_CHECK(waitFileWritten(
          std::filesystem::path(std::getenv("ANDROMEDA_STATE_HOME")) / "andromeda" / "shell" / "state.toml"
      ));
    }
    // The body of the newest notification.
    [[nodiscard]] std::string said() const {
      return notifications.all().empty() ? "" : notifications.all().back().body;
    }
    ConfigService config;
    NotificationManager notifications;
    AlarmService service{config, notifications};
  };

} // namespace

TEST_MAIN(alarm_service) {
  const auto root = std::filesystem::temp_directory_path() / ("andromeda-alarm-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "state");
  std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  ::setenv("TZ", "UTC", 1);
  i18n::Service::instance().init("en");

  World world{
      .clock = {.wall = sys_days{2026y / December / 24}.time_since_epoch() + 6h, .boot = 1h, .awake = 1h}, .rings = {}
  };
  std::uint32_t wake = 0;
  {
    Shell shell(world);
    AlarmService& alarms = shell.service;
    const auto& shown = shell.notifications.all();
    int changes = 0;
    alarms.addChangeCallback([&changes] { ++changes; });

    // It rings over a Focus, quietly at first, and nothing takes it away.
    shell.notifications.setDoNotDisturb(true);
    wake = *alarms.add({.name = "Wake up", .minute = 390, .days = alarms::kEveryDay, .sound = "bell"});
    TEST_CHECK(changes == 1 && !alarms.keepsAwake() && shown.empty());
    world.pass(30min);
    alarms.onSystemResumed();
    TEST_CHECK(
        shown.size() == 1
        && shown.front().summary == "Wake up"
        && shown.front().timeout == 0
        && isShellAlarm(shown.front())
    );
    TEST_CHECK(shown.front().dndPolicy == NotificationDndPolicy::Bypass && shown.front().body.contains("30"));
    TEST_CHECK(world.rings.size() == 1 && world.rings.front().first == "bell" && world.rings.front().second < 0.1F);
    TEST_CHECK(alarms.keepsAwake() && alarms.ringing().size() == 1 && changes == 2);

    // Snooze: silent and off the screen, and it comes back.
    TEST_CHECK(shell.notifications.invokeAction(shown.front().id, "snooze"));
    runDeferred();
    TEST_CHECK(
        shown.empty() && shell.notifications.history().empty() && alarms.ringing().empty() && alarms.keepsAwake()
    );
    TEST_CHECK(alarms.json()[0]["state"] == "snoozed" && alarms.json()[0].contains("until"));
    world.pass(9min);
    alarms.onSystemResumed();
    TEST_CHECK(shown.size() == 1 && world.rings.size() == 2);
    // A notification rule that cuts its time takes only the pop-up; swiped away is answered.
    TEST_CHECK(shell.notifications.close(shown.front().id, CloseReason::Expired));
    runDeferred();
    TEST_CHECK(alarms.ringing().size() == 1);
    TEST_CHECK(alarms.stop(wake) && !alarms.keepsAwake());
    runDeferred();
    TEST_CHECK(shell.notifications.history().empty());

    // It slept through the next one.
    world.pass(26h, true);
    alarms.onSystemResumed();
    TEST_CHECK(
        alarms.ringing().empty() && shown.size() == 1 && shown.front().summary.starts_with("Wake up missed at ")
    );
    TEST_CHECK(shell.said() == "This computer was asleep at that time.");
    TEST_CHECK(world.rings.size() == 2);

    // JSON, as the Time app writes it.
    const auto settings = AlarmService::settingsFrom(
        nlohmann::json::parse(R"({"time": "18:05", "days": ["mon", "fri"], "snooze": 0})"), *alarms.alarms().find(wake)
    );
    TEST_CHECK(
        settings.minute == 1085 && settings.days == 0b0100010 && settings.snooze == 0 && settings.name == "Wake up"
    );
    for (const std::string_view bad : {R"({"time": "26:00"})", R"({"days": ["noday"]})", R"({"snooze": "x"})", "[]"}) {
      bool refused = false;
      try {
        (void)AlarmService::settingsFrom(nlohmann::json::parse(bad), {});
      } catch (const std::invalid_argument&) {
        refused = true;
      }
      TEST_CHECK(refused);
    }
    TEST_CHECK(alarms.tryOut("phone") && world.rings.back().first == "phone-incoming-call" && !alarms.tryOut("siren"));
  }

  // Shut down over the next one, and signed out over the one after it. 08:39 on the 25th now.
  world.off(24h);
  {
    Shell shell(world);
    TEST_CHECK(shell.said() == "This computer was off at that time." && shell.service.ringing().empty());
  }
  world.pass(24h);
  {
    Shell shell(world);
    TEST_CHECK(shell.said() == "Nobody was signed in at that time.");
    // The shell crashes while it rings: the next run rings on.
    world.pass(22h - 9min + 20s);
    shell.service.onSystemResumed();
    TEST_CHECK(shell.service.ringing().size() == 1);
  }
  world.rings.clear();
  world.pass(5s);
  {
    Shell shell(world);
    TEST_CHECK(shell.service.ringing().size() == 1 && world.rings.size() == 1);
    TEST_CHECK(!shell.notifications.all().empty() && isShellAlarm(shell.notifications.all().back()));
    TEST_CHECK(shell.service.stop(wake));
  }
  // The clock lost its battery and starts in 2020: nothing is lost before the network sets it.
  const milliseconds real = world.clock.wall;
  world.clock.wall = sys_days{2020y / January / 1}.time_since_epoch();
  world.clock.boot = world.clock.awake = 1min;
  {
    Shell shell(world);
    const auto due = shell.service.alarms().find(wake)->next;
    shell.service.onSystemResumed();
    TEST_CHECK(shell.service.alarms().find(wake)->next == due && shell.notifications.all().empty());
    world.clock.wall = real + 1min;
    shell.service.onSystemResumed();
    TEST_CHECK(shell.service.alarms().find(wake)->next == due && shell.notifications.all().empty());
    TEST_CHECK(shell.service.remove(wake) && shell.service.json().empty());

    // Two at one minute with one name: a snooze of the first leaves the second ringing.
    const int soon = static_cast<int>(duration_cast<minutes>(world.clock.wall % 24h).count()) + 2;
    const auto first = *shell.service.add({.minute = soon});
    const auto second = *shell.service.add({.minute = soon});
    world.pass(2min);
    shell.service.onSystemResumed();
    TEST_CHECK(shell.service.ringing().size() == 2 && shell.notifications.all().size() == 2);
    TEST_CHECK(shell.service.snooze(first));
    runDeferred();
    TEST_CHECK(shell.service.ringing().size() == 1 && shell.service.ringing().front().id == second);
    TEST_CHECK(shell.service.remove(first) && shell.service.remove(second));

    // A computer that something wakes: a little early, and it stays awake until the alarm is answered.
    AlarmService& alarms = shell.service;
    TEST_CHECK(!alarms.wakeTime().has_value() && !alarms.needsAwake() && !alarms.wakes());
    alarms.setCanWake(true);
    const int nap = static_cast<int>(duration_cast<minutes>(world.clock.wall % 24h).count()) + 30;
    wake = *alarms.add({.minute = nap % 1440, .days = alarms::kEveryDay});
    const milliseconds rings = alarms.alarms().find(wake)->next;
    TEST_CHECK(alarms.wakeTime() == rings - 15s && !alarms.needsAwake() && !alarms.keepsAwake() && alarms.wakes());
    world.pass(rings - 14s - world.clock.wall, true);
    alarms.onSystemResumed();
    TEST_CHECK(alarms.needsAwake() && alarms.ringing().empty() && alarms.wakeTime() == rings);
    world.pass(14s);
    alarms.onSystemResumed();
    TEST_CHECK(alarms.ringing().size() == 1 && alarms.needsAwake() && alarms.wakeTime() == rings + 24h - 15s);
    // Snoozed, it may sleep and wakes again.
    TEST_CHECK(alarms.snooze(wake) && !alarms.needsAwake() && alarms.wakeTime() == world.clock.wall + 9min - 15s);
    TEST_CHECK(alarms.stop(wake) && alarms.wakes());

    // Awake all the time, nothing else changes: those who follow hear when it comes close, or a computer that goes to
    // sleep in the last seconds has no wake left. It looks at both moments, not only once a minute.
    const milliseconds next = alarms.alarms().find(wake)->next;
    std::vector<std::pair<std::optional<milliseconds>, bool>> told;
    alarms.addChangeCallback([&] { told.emplace_back(alarms.wakeTime(), alarms.needsAwake()); });
    const auto look = [&](milliseconds before) {
      told.clear();
      world.pass(next - before - world.clock.wall);
      alarms.onSystemResumed();
    };
    look(80s);
    TEST_CHECK(told.empty() && alarms.checksIn() == 20s);
    look(60s);
    TEST_CHECK(told.size() == 1 && told[0] == std::pair(std::optional(next - 15s), true) && alarms.checksIn() == 45s);
    look(30s);
    TEST_CHECK(told.empty() && alarms.checksIn() == 15s);
    look(15s);
    TEST_CHECK(told.size() == 1 && told[0] == std::pair(std::optional(next), true) && alarms.checksIn() == 15s);
    look(0s);
    TEST_CHECK(told.size() == 1 && alarms.ringing().size() == 1 && alarms.stop(wake));

    // Its firmware ignores the clock: it says so, and no longer promises to wake.
    int changes = 0;
    alarms.addChangeCallback([&changes] { ++changes; });
    world.pass(24h + 30min, true);
    alarms.onSystemResumed();
    TEST_CHECK(shell.said() == "This computer was asleep and did not wake up for it.");
    TEST_CHECK(!alarms.wakes() && changes > 0);
  }
  {
    // Also after a restart, until an alarm did wake it.
    Shell shell(world);
    AlarmService& alarms = shell.service;
    alarms.setCanWake(true);
    TEST_CHECK(!alarms.wakes());
    world.pass(*alarms.wakeTime() - world.clock.wall + 1s, true);
    alarms.onSystemResumed();
    TEST_CHECK(alarms.wakes() && alarms.remove(wake));

    // A sleep without any alarm is not held against the next one.
    world.pass(1h, true);
    alarms.onSystemResumed();
    const int soon = static_cast<int>(duration_cast<minutes>(world.clock.wall % 24h).count()) + 2;
    wake = *alarms.add({.minute = soon % 1440, .days = alarms::kEveryDay});
    world.pass(30min);
    alarms.onSystemResumed();
    TEST_CHECK(alarms.wakes() && alarms.remove(wake));
  }
  std::filesystem::remove_all(root);
  return 0;
}
