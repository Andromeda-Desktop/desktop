// Do Not Disturb passes from one holder to the next with no gap: the lock screen takes over from a trigger Focus, a
// timed Focus and the Focus timer, and unlocking leaves the user's own on.
#include "app/modules/focus_module.h"
#include "config/config_service.h"
#include "notification/notification_manager.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unistd.h>

using namespace std::chrono_literals;

namespace {

  std::string holder(const NotificationManager& notifications) {
    const auto& active = notifications.focus().active();
    return active.has_value() ? active->focusId + " by " + active->startedBy : "";
  }

  void handOver() {
    ConfigService config;
    NotificationManager notifications;
    bool locked = false;
    FocusModule focus(config, notifications, {.lockShown = [&locked] { return locked; }});
    focus.restore();

    // Whether Do Not Disturb was off at any change since watch().
    bool dropped = false;
    const auto watch = [&] {
      dropped = false;
      notifications.setStateCallback([&] { dropped = dropped || !notifications.doNotDisturb(); });
    };

    // Nothing else wants it: an automatic end turns it off.
    TEST_CHECK(notifications.startFocus("dnd", std::nullopt, "trigger:meeting"));
    focus.endAutomaticFocus();
    TEST_CHECK(!notifications.doNotDisturb());

    locked = true;
    TEST_CHECK(notifications.startFocus("work", std::nullopt, "trigger:meeting"));
    watch();
    focus.endAutomaticFocus();
    TEST_CHECK(!dropped && holder(notifications) == "dnd by lockscreen");
    locked = false;
    focus.syncLockScreenDoNotDisturb();
    TEST_CHECK(!notifications.doNotDisturb());

    // A timed Focus that runs out under the lock.
    locked = true;
    TEST_CHECK(notifications.startFocus("work", std::time(nullptr) - 1, "user"));
    watch();
    notifications.onSystemResumed();
    TEST_CHECK(!dropped && holder(notifications) == "dnd by lockscreen");
    locked = false;
    focus.syncLockScreenDoNotDisturb();
    TEST_CHECK(!notifications.doNotDisturb());

    // The quiet of the Focus timer, which a pause releases.
    focus.timer().apply(focus_timer::Start{25min});
    TEST_CHECK(holder(notifications) == "dnd by timer");
    locked = true;
    watch();
    focus.timer().apply(focus_timer::Pause{});
    TEST_CHECK(!dropped && holder(notifications) == "dnd by lockscreen");
    locked = false;
    focus.syncLockScreenDoNotDisturb();
    TEST_CHECK(!notifications.doNotDisturb());

    // The user's own Do Not Disturb stays the user's through a lock and an unlock.
    notifications.setDoNotDisturb(true);
    locked = true;
    focus.syncLockScreenDoNotDisturb();
    TEST_CHECK(holder(notifications) == "dnd by user");
    locked = false;
    focus.syncLockScreenDoNotDisturb();
    TEST_CHECK(holder(notifications) == "dnd by user");
  }

} // namespace

TEST_MAIN(focus_module) {
  const auto root = std::filesystem::temp_directory_path() / ("andromeda-focus-module-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "state");
  std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
  std::ofstream(root / "config" / "andromeda" / "shell" / "config.toml") << "[lockscreen]\ndnd = true\n";
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  handOver();
  removeTree(root);
  return 0;
}
