#include "compositors/compositor_platform.h"
#include "core/deferred_call.h"
#include "protocols/bus_names.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/session/session_action_runner.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>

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
  login
      ->addVTable(
          sdbus::registerMethod("CanPower").implementedAs([&](const std::string& action) {
            TEST_CHECK(action == "reboot-to-firmware-setup");
            ++queries;
            return availability;
          }),
          sdbus::registerMethod("Power").implementedAs([&](const std::string& action, bool interactive, bool skip) {
            TEST_CHECK(action == "reboot-to-firmware-setup" && !skip);
            requestedInteractive = interactive;
            ++sent;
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

  ShellWaylandConnection wayland;
  CompositorPlatform platform(wayland, CompositorPlatform::Role::Lock);
  LockScreen lockScreen;
  auto check = [&](const char* can, bool interactive, bool shouldSend) {
    queries = 0;
    sent = 0;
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
  };
  check("challenge", true, true);
  check("challenge", false, false);
  check("yes", false, true);
  check("no", true, false);
  check("na", true, false);
}
