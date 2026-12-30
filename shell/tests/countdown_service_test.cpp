// The real service on a real config store and notification manager, with a clock the test moves: a timer that ends rings
// and stays until it is answered, and comes back after the shell went away.
#include "countdown/countdown_service.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "i18n/i18n_service.h"
#include "launcher/timer_provider.h"
#include "notification/notification_manager.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;

namespace {

  void runDeferred() {
    for (const auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  // One run of the shell. The clock and the count of rings outlive it.
  struct Shell {
    Shell(countdown::Clock& clock, int& rings) {
      service.initialize(
          {.ring = [&rings] { ++rings; }, .clock = [&clock] { return clock; }, .canPopUp = [this] { return island; }}
      );
    }
    // The bar is up and the main loop runs.
    void showIsland() {
      island = true;
      TEST_CHECK(notifications.all().empty());
      for (int i = 0; i < 100 && notifications.all().empty(); ++i) {
        std::this_thread::sleep_for(10ms);
        TimerManager::instance().tick();
      }
    }
    // The state file is on disk before the next run reads it.
    ~Shell() { TEST_CHECK(waitFileWritten(stateFile())); }
    static std::filesystem::path stateFile() {
      return std::filesystem::path(std::getenv("ANDROMEDA_STATE_HOME")) / "andromeda" / "shell" / "state.toml";
    }
    bool island = false;
    ConfigService config;
    NotificationManager notifications;
    CountdownService service{config, notifications};
  };

} // namespace

TEST_MAIN(countdown_service) {
  const auto root = std::filesystem::temp_directory_path() / ("andromeda-countdown-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "state");
  std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  i18n::Service::instance().init("en");

  countdown::Clock clock = countdown::Clock::now();
  const auto pass = [&clock](std::chrono::milliseconds time) {
    clock.boot += time;
    clock.wall += time;
  };
  int rings = 0;

  {
    Shell shell(clock, rings);
    CountdownService& timers = shell.service;
    const auto& shown = shell.notifications.all();
    int changes = 0;
    timers.addChangeCallback([&changes] { ++changes; });

    // It ends: one notification with both answers that nothing takes away, over a Focus, and the ring.
    shell.notifications.setDoNotDisturb(true);
    const auto tea = *timers.start(10min, "Tea");
    TEST_CHECK(timers.keepsAwake() && !timers.rings() && shown.empty() && changes == 1);
    pass(10min);
    timers.onSystemResumed();
    TEST_CHECK(rings == 1 && timers.rings() && shown.size() == 1 && changes == 2 && timers.keepsAwake());
    TEST_CHECK(shown.front().summary == "Tea is done" && shown.front().timeout == 0 && isShellAlarm(shown.front()));
    TEST_CHECK(shown.front().dndPolicy == NotificationDndPolicy::Bypass && shown.front().urgency == Urgency::Normal);

    // One more minute: the notification and the sound go, and it ends again.
    TEST_CHECK(shell.notifications.invokeAction(shown.front().id, "more"));
    runDeferred();
    TEST_CHECK(shown.empty() && shell.notifications.history().empty());
    TEST_CHECK(timers.timers().find(tea)->state == countdown::State::Running && !timers.rings());
    pass(1min);
    timers.onSystemResumed();
    TEST_CHECK(rings == 2 && shown.size() == 1);

    // Swiped away is answered: the timer is gone, and so is the reason to stay awake.
    TEST_CHECK(shell.notifications.close(shown.front().id, CloseReason::Dismissed));
    runDeferred();
    TEST_CHECK(shown.empty() && timers.timers().empty() && !timers.keepsAwake() && shell.notifications.history().empty());
    TEST_CHECK(!timers.rings());

    // A notification rule that cuts its time takes only the pop-up: nobody answered, so it goes on ringing.
    const auto rice = *timers.start(1min, "Rice");
    pass(1min);
    timers.onSystemResumed();
    TEST_CHECK(shell.notifications.close(shown.front().id, CloseReason::Expired));
    runDeferred();
    TEST_CHECK(timers.timers().find(rice)->state == countdown::State::Done && timers.keepsAwake());
    TEST_CHECK(timers.stop(rice));
    runDeferred();
    TEST_CHECK(shell.notifications.history().empty() && !timers.keepsAwake());
    rings = 2;

    // Two at once: answering one leaves the other.
    (void)timers.start(1min, "A");
    (void)timers.start(1min, "B");
    pass(1min);
    timers.onSystemResumed();
    TEST_CHECK(shown.size() == 2 && rings == 3);
    TEST_CHECK(shell.notifications.invokeAction(shown.front().id, "stop"));
    runDeferred();
    TEST_CHECK(shown.size() == 1 && shown.front().summary == "B is done" && timers.keepsAwake());
    TEST_CHECK(timers.stop(timers.timers().sorted().front().id));
    runDeferred();
    TEST_CHECK(shown.empty() && !timers.keepsAwake());

    // The launcher starts, lists, pauses and ends them.
    TimerProvider launcher(timers, shell.config);
    const auto typed = launcher.query("timer 25 Focus: part 1");
    TEST_CHECK(typed.size() == 1 && typed.front().title == "Start a timer for 25 minutes: Focus: part 1");
    TEST_CHECK(launcher.activate(typed.front()));
    TEST_CHECK(launcher.query("tea").empty() && launcher.query("25").empty() && launcher.query("10 min").size() == 1);
    auto listed = launcher.query("timer");
    TEST_CHECK(listed.size() == 4 && listed.front().title == "Focus: part 1" && launcher.actions(listed[1]).empty());
    TEST_CHECK(launcher.activate(listed.front()));
    TEST_CHECK(launcher.query("timer").front().subtitle == "Paused, 25:00 left" && !timers.keepsAwake());
    TEST_CHECK(launcher.actions(listed.front()).size() == 3);
    TEST_CHECK(launcher.runAction(listed.front(), "stop") == LauncherActionOutcome::Refresh && timers.timers().empty());

    (void)timers.start(5min, "Bread");
    (void)timers.start(30min, "Dough");
  }

  // The shell went away without a word and Bread ended meanwhile: it shows, says how late, and plays once.
  rings = 0;
  pass(9min);
  {
    Shell shell(clock, rings);
    const auto& shown = shell.notifications.all();
    TEST_CHECK(shell.service.timers().sorted().size() == 2 && rings == 0);
    shell.showIsland();
    TEST_CHECK(shown.size() == 1 && shown.front().summary == "Bread is done");
    TEST_CHECK(shown.front().body.starts_with("5 minutes, ended at ") && shown.front().body.ends_with(", 4 minutes ago"));
    TEST_CHECK(rings == 1 && shell.service.timers().sorted().size() == 2);
  }
  // The shell went away in the middle of the ring: it rings on.
  {
    int again = 0;
    countdown::Clock then = clock;
    {
      Shell shell(then, again);
      (void)shell.service.start(1min, "Egg");
      then.boot += 1min + 5s;
      then.wall += 1min + 5s;
      shell.service.onSystemResumed();
      TEST_CHECK(again == 1);
    }
    Shell shell(then, again);
    shell.showIsland();
    TEST_CHECK(again == 2 && shell.service.keepsAwake());
    for (const auto& timer : shell.service.timers().sorted()) {
      if (timer.name == "Egg") {
        TEST_CHECK(shell.service.stop(timer.id));
      }
    }
  }
  // Not answered: it comes back again, without a sound. The other one still counts.
  {
    Shell shell(clock, rings);
    shell.showIsland();
    TEST_CHECK(shell.notifications.all().size() == 1 && rings == 1);
    const auto left = shell.service.timers().sorted();
    TEST_CHECK(left.back().name == "Dough" && countdown::left(left.back(), clock) == 21min);
  }

  removeTree(root);
  return 0;
}
