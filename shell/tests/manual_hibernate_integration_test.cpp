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
  auto logind = sdbus::createObject(*mock, sdbus::ObjectPath{"/org/andromeda/System1/Login"});
  struct Power {
    std::string action;
    bool interactive;
    bool skipInhibitors;
  };
  std::vector<Power> calls;
  std::vector<std::string> queries;
  std::string availability;
  bool reject = false;
  constexpr std::string_view accessDenied = "org.freedesktop.DBus.Error.AccessDenied";
  constexpr std::string_view connectionFailure = "org.freedesktop.DBus.Error.Failed";
  std::string_view errorName = accessDenied;
  logind
      ->addVTable(
          sdbus::registerMethod("CanPower").implementedAs([&](const std::string& action) {
            queries.push_back(action);
            return availability;
          }),
          sdbus::registerMethod("Power").implementedAs([&](const std::string& action, bool interactive, bool skip) {
            calls.push_back(Power{.action = action, .interactive = interactive, .skipInhibitors = skip});
            if (reject) {
              throw sdbus::Error{sdbus::Error::Name{std::string(errorName)}, "fixture refusal"};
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

  char fixture[] = "/tmp/andromeda-manual-hibernate.XXXXXX";
  TEST_CHECK(mkdtemp(fixture) != nullptr);
  const std::filesystem::path cfgDir = std::filesystem::path(fixture) / "andromeda/shell";
  for (const auto* variable : {"ANDROMEDA_CONFIG_HOME", "ANDROMEDA_STATE_HOME", "ANDROMEDA_DATA_HOME", "XDG_CONFIG_DIRS"}) {
    TEST_CHECK(setenv(variable, fixture, 1) == 0);
  }
  std::filesystem::create_directories(cfgDir);
  {
    std::ofstream cfg(cfgDir / "fixture.toml");
    cfg << R"toml([[shell.session.actions]]
action = "hibernate"
label = "Hibernate now"
[[shell.session.actions]]
action = "suspend_then_hibernate"
label = "Suspend then hibernate now"
[[shell.session.actions]]
action = "reboot_uefi"
label = "Firmware setup"
)toml";
    TEST_CHECK(cfg.good());
  }
  ConfigService config;
  ShellWaylandConnection wayland;
  CompositorPlatform platform(wayland, CompositorPlatform::Role::Lock);
  LockScreen lockScreen;
  using Mode = SessionActionRunner::PowerInteraction;
  struct Notice {
    service_notice::Level level;
    std::string app;
    std::string title;
    std::string body;
  };
  std::vector<Notice> notices;
  service_notice::setSink([&](service_notice::Level level, std::string app, std::string title, std::string body) {
    notices.push_back({level, std::move(app), std::move(title), std::move(body)});
  });
  auto check = [&](const char* action, const char* verb, const char* can, Mode mode, bool dispatch,
                   bool refuse = false, bool idle = false, std::string_view launcherLabel = {},
                   std::string_view outcome = "org.freedesktop.DBus.Error.AccessDenied") {
    calls.clear();
    queries.clear();
    notices.clear();
    availability = can;
    reject = refuse;
    errorName = outcome;
    int failed = 0;
    int arms = 0;
    int aborts = 0;
    SessionActionHooks hooks;
    hooks.onBeforePlainSuspend = [&] { ++arms; };
    hooks.onPlainSuspendAborted = [&] { ++aborts; };
    SessionActionRunner runner(platform, lockScreen, hooks);
    if (!launcherLabel.empty()) {
      SessionProvider launcher(&config, &runner);
      const auto results = launcher.query("");
      const auto action = std::ranges::find(results, launcherLabel, &LauncherResult::title);
      TEST_CHECK(action != results.end());
      TEST_CHECK(launcher.activate(*action));
    } else if (idle) {
      runner.requestHibernate([&] { ++failed; });
    } else {
      runner.invoke({.action = action}, [&] { ++failed; }, mode);
    }
    const bool didNotStart = !dispatch || refuse;
    const bool viaLauncher = !launcherLabel.empty();
    pump([&] {
      return didNotStart ? (viaLauncher ? !notices.empty() : failed != 0) : !calls.empty();
    });
    TEST_CHECK(queries == std::vector<std::string>{verb});
    TEST_CHECK(calls.size() == (dispatch ? 1U : 0U));
    TEST_CHECK(failed == (didNotStart && !viaLauncher ? 1 : 0));
    const bool showNotice = mode == Mode::Manual && didNotStart;
    TEST_CHECK(notices.size() == (showNotice ? 1U : 0U));
    if (showNotice) {
      const auto& notice = notices.front();
      TEST_CHECK(notice.level == service_notice::Level::Info && notice.app == "Andromeda");
      TEST_CHECK(notice.title == i18n::tr(std::string_view(action) == "hibernate" ? "session.actions.hibernate"
                                                                                 : "session.actions.suspend-then-hibernate"));
      const char* message = !refuse ? "session.errors.hibernate-unavailable"
          : outcome == accessDenied ? "session.errors.hibernate-authorization-incomplete"
                                    : "session.errors.hibernate-result-unknown";
      TEST_CHECK(notice.body == i18n::tr(message));
    }
    if (dispatch) {
      TEST_CHECK(calls.front().action == verb && !calls.front().skipInhibitors);
      TEST_CHECK(calls.front().interactive == (mode == Mode::Manual));
    }
    const bool plainSuspend =
        mode == Mode::Unattended && std::string_view(action) == "suspend_then_hibernate";
    TEST_CHECK(arms == (plainSuspend ? 1 : 0));
    TEST_CHECK(aborts == (plainSuspend && (!dispatch || refuse) ? 1 : 0));
  };

  check("hibernate", "hibernate", "challenge", Mode::Manual, true, false, false, "Hibernate now");
  check("reboot_uefi", "reboot-to-firmware-setup", "challenge", Mode::Manual, true, false, false, "Firmware setup");
  check("suspend_then_hibernate", "suspend-then-hibernate", "challenge", Mode::Manual, true, false, false,
        "Suspend then hibernate now");
  check("hibernate", "hibernate", "na", Mode::Manual, false, false, false, "Hibernate now");
  check("hibernate", "hibernate", "challenge", Mode::Manual, true, true, false, "Hibernate now");
  check("suspend_then_hibernate", "suspend-then-hibernate", "no", Mode::Manual, false, false, false,
        "Suspend then hibernate now");
  check("suspend_then_hibernate", "suspend-then-hibernate", "challenge", Mode::Manual, true, true, false,
        "Suspend then hibernate now");
  check("hibernate", "hibernate", "challenge", Mode::Manual, true, true, false, "Hibernate now", connectionFailure);
  check("hibernate", "hibernate", "challenge", Mode::Unattended, false);
  check("suspend_then_hibernate", "suspend-then-hibernate", "challenge", Mode::Unattended, false);
  check("hibernate", "hibernate", "challenge", Mode::Unattended, false, false, true);
  check("hibernate", "hibernate", "yes", Mode::Unattended, true, false, true);
  check("hibernate", "hibernate", "yes", Mode::Manual, true);
  for (const auto* unavailable : {"no", "na", "unknown"}) {
    check("hibernate", "hibernate", unavailable, Mode::Manual, false);
  }
  check("suspend_then_hibernate", "suspend-then-hibernate", "challenge", Mode::Manual, true, true);
  check("suspend_then_hibernate", "suspend-then-hibernate", "yes", Mode::Unattended, true, true);
  service_notice::setSink({});
  std::filesystem::remove_all(fixture);
}
