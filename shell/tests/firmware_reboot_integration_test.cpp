#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "dbus/service_notice.h"
#include "i18n/i18n.h"
#include "launcher/session_provider.h"
#include "protocols/bus_names.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/session/session_action_runner.h"
#include "tests/test_check.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);
  auto mock = sdbus::createSessionBusConnection(sdbus::ServiceName{busname::kSystem1});
  auto login = sdbus::createObject(*mock, sdbus::ObjectPath{"/org/andromeda/System1/Login"});
  std::string availability;
  int queries = 0;
  int sent = 0;
  bool requestedInteractive = false;
  bool preflightError = false;
  std::string powerError;
  constexpr auto kDismissed = "org.andromeda.System1.Error.AuthorizationCancelled";
  struct Notice {
    service_notice::Level level;
    std::string title;
    std::string body;
  };
  std::vector<Notice> notices;
  login
      ->addVTable(
          sdbus::registerMethod("CanPower").implementedAs([&](const std::string& action) {
            TEST_CHECK(action == "reboot-to-firmware-setup");
            ++queries;
            if (preflightError) {
              throw sdbus::Error{sdbus::Error::Name{"org.freedesktop.DBus.Error.Failed"}, "fixture preflight error"};
            }
            return availability;
          }),
          sdbus::registerMethod("Power").implementedAs([&](const std::string& action, bool interactive, bool skip) {
            TEST_CHECK(action == "reboot-to-firmware-setup" && !skip);
            requestedInteractive = interactive;
            ++sent;
            if (!powerError.empty()) {
              throw sdbus::Error{sdbus::Error::Name{powerError}, "fixture power refusal"};
            }
          })
      )
      .forInterface("org.andromeda.System1.Login");
  const auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      while (mock->processPendingEvent()) {
      }
      DeferredCall::drainWakeFd();
      for (auto& fn : DeferredCall::takePending()) {
        fn();
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };

  char fixture[] = "/tmp/andromeda-firmware-launcher.XXXXXX";
  TEST_CHECK(mkdtemp(fixture) != nullptr);
  for (const auto* key : {"ANDROMEDA_CONFIG_HOME", "ANDROMEDA_STATE_HOME", "ANDROMEDA_DATA_HOME", "XDG_CONFIG_DIRS"}) {
    TEST_CHECK(setenv(key, fixture, 1) == 0);
  }
  const auto cfgDir = std::filesystem::path(fixture) / "andromeda/shell";
  std::filesystem::create_directories(cfgDir);
  {
    std::ofstream file(cfgDir / "fixture.toml");
    file << R"toml([[shell.session.actions]]
action = "reboot_uefi"
label = "Restart to firmware now"
)toml";
    TEST_CHECK(file.good());
  }
  ConfigService config;
  service_notice::setSink([&](service_notice::Level level, std::string, std::string title, std::string body) {
    notices.push_back({level, std::move(title), std::move(body)});
  });

  ShellWaylandConnection wayland;
  CompositorPlatform platform(wayland, CompositorPlatform::Role::Lock);
  LockScreen lockScreen;
  auto check = [&](const char* can, bool interactive, bool shouldSend) {
    queries = 0;
    sent = 0;
    notices.clear();
    availability = can;
    int hooks = 0;
    int failures = 0;
    SessionActionHooks runnerHooks;
    runnerHooks.onReboot = [&](auto done) {
      ++hooks;
      done(true);
    };
    SessionActionRunner runner(platform, lockScreen, runnerHooks);
    if (interactive) {
      runner.requestFirmwareReboot(true, [&] { ++failures; });
    } else {
      runner.invoke({.action = "reboot_uefi"}, [&] { ++failures; });
    }
    pump([&] { return shouldSend ? sent == 1 : failures == 1; });
    TEST_CHECK(queries == 1 && hooks == (shouldSend ? 1 : 0));
    if (shouldSend) {
      TEST_CHECK(requestedInteractive == interactive);
    } else {
      TEST_CHECK(sent == 0);
    }
    TEST_CHECK(notices.size() == (interactive && !shouldSend ? 1U : 0U));
  };
  check("challenge", true, true);
  check("challenge", false, false);
  check("yes", false, true);
  check("no", true, false);
  check("na", true, false);

  // Exercise configured Launcher selection, not just the action runner with a callback.
  auto checkLauncher = [&](std::string can, bool queryError, std::string error, bool dispatch) {
    queries = sent = 0;
    notices.clear();
    availability = std::move(can);
    preflightError = queryError;
    powerError = std::move(error);
    int hooks = 0;
    SessionActionHooks runnerHooks;
    runnerHooks.onReboot = [&](auto done) {
      ++hooks;
      done(true);
    };
    SessionActionRunner runner(platform, lockScreen, runnerHooks);
    SessionProvider launcher(&config, &runner);
    const auto results = launcher.query("");
    const auto item = std::ranges::find(results, "Restart to firmware now", &LauncherResult::title);
    TEST_CHECK(item != results.end() && launcher.activate(*item));
    pump([&] { return !notices.empty(); });
    TEST_CHECK(queries == 1 && sent == (dispatch ? 1 : 0) && hooks == (dispatch ? 1 : 0));
    TEST_CHECK(notices.size() == 1 && notices.front().title == i18n::tr("session.actions.reboot-uefi"));
    const auto& notice = notices.front();
    if (dispatch) {
      TEST_CHECK(requestedInteractive && notice.level == service_notice::Level::Error);
      TEST_CHECK(notice.body == "fixture power refusal");
    } else {
      TEST_CHECK(notice.level == service_notice::Level::Info &&
                 notice.body == i18n::tr("session.errors.firmware-reboot-unavailable"));
    }
  };
  checkLauncher("no", false, {}, false);
  checkLauncher("na", false, {}, false);
  checkLauncher("yes", true, {}, false);
  checkLauncher("challenge", false, "org.freedesktop.DBus.Error.AccessDenied", true);

  // The callback provides a deterministic completion barrier for the same runner used by Launcher.
  for (const auto* dismissal : {kDismissed, "org.freedesktop.PolicyKit1.Error.Cancelled"}) {
    queries = sent = 0;
    notices.clear();
    preflightError = false;
    availability = "challenge";
    powerError = dismissal;
    int completed = 0;
    SessionActionRunner runner(platform, lockScreen, {});
    runner.requestFirmwareReboot(true, [&] { ++completed; });
    pump([&] { return completed != 0; });
    TEST_CHECK(completed == 1 && queries == 1 && sent == 1 && requestedInteractive && notices.empty());
  }
  service_notice::setSink({});
  std::filesystem::remove_all(fixture);
}
