#include "compositors/compositor_platform.h"
#include "core/deferred_call.h"
#include "dbus/system_bus.h"
#include "ipc/ipc_service.h"
#include "protocols/bus_names.h"
#include "shell/control_center/sheet/power_menu_page.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/panel/panel_manager.h"
#include "shell/session/session_action_runner.h"
#include "shell/session/session_guard.h"
#include "tests/test_check.h"
#include "ui/controls/flex.h"

#include <chrono>
#include <cstdlib>
#include <nlohmann/json.hpp>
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
  SystemBus bus;
  const auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      while (mock->processPendingEvent()) {
      }
      bus.processPendingEvents();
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

  // Alt + Restart in Control Center is a manual action, not an unattended session command.
  PanelManager panels;
  IpcService ipc;
  int sessions = 0;
  int ordinaryRestarts = 0;
  ipc.bind(noctalia::cli::msg::session, [&](const std::string&) {
    ++sessions;
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::powerOverlay, [&](const std::string& args) {
    TEST_CHECK(args == "end reboot");
    ++ordinaryRestarts;
    return "ok\n";
  });
  availability = "challenge";
  SessionGuard guard;
  guard.initialize(&bus, &ipc);
  pump([&] { return guard.firmwareSetup(); });

  queries = sent = 0;
  requestedInteractive = false;
  SessionActionRunner runner(platform, lockScreen);
  ControlCenterServices services{.ipc = &ipc, .sessionGuard = &guard};
  runSessionAction("reboot", services, true);
  TEST_CHECK(sessions == 0 && ordinaryRestarts == 0); // Missing callback must not restart normally.
  int manualRequests = 0;
  services.requestFirmwareReboot = [&] {
    ++manualRequests;
    runner.requestFirmwareReboot(true);
  };
  // A firmware-labelled click must fail closed if its capability disappears.
  SessionGuard unavailable;
  services.sessionGuard = &unavailable;
  runSessionAction("reboot", services, true);
  services.sessionGuard = nullptr;
  runSessionAction("reboot", services, true);
  TEST_CHECK(manualRequests == 0 && ordinaryRestarts == 0 && sessions == 0);
  // If the ordinary Restart label was shown, it stays ordinary even if capability arrives.
  services.sessionGuard = &guard;
  runSessionAction("reboot", services);
  TEST_CHECK(manualRequests == 0 && ordinaryRestarts == 1 && sessions == 0);
  runSessionAction("reboot", services, true);
  TEST_CHECK(manualRequests == 1 && sessions == 0 && ordinaryRestarts == 1);
  pump([&] { return sent == 1; });
  TEST_CHECK(queries == 1 && requestedInteractive);
}
