// A D-Bus-only app has no Exec to fall back on: with no session bus the dock's attempt must end as not sent.
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tests/test_deferred.h"

#include <chrono>
#include <cstdlib>
#include <memory>

TEST_MAIN(dock_launch_nobus) {
  using desktop_entry_launch::Attempt;
  using Stage = Attempt::Stage;
  setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/andromeda-test-bus", 1);
  const DesktopEntry app{.id = "dev.andromeda.TestLaunch", .dbusActivatable = true};
  auto attempt = std::make_shared<Attempt>(1, Attempt::Clock::now() + std::chrono::seconds(8));
  TEST_CHECK(desktop_entry_launch::launchEntry(app, {.attempt = attempt}));
  const auto end = Attempt::Clock::now() + std::chrono::seconds(7);
  while (Attempt::Clock::now() < end && attempt->stage == Stage::Waiting) {
    (void)runDeferredOnce(std::chrono::milliseconds(20));
  }
  TEST_CHECK(attempt->stage == Stage::NotSent);
  return 0;
}
