#include "app/launcher_hooks.h"
#include "app/session_lock.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "dbus/service_notice.h"
#include "dbus/system_bus.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "launcher/session_provider.h"
#include "protocols/bus_names.h"
#include "render/scene/input_area.h"
#include "shell/control_center/sheet/power_menu_page.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/panel/panel_manager.h"
#include "shell/session/session_action_runner.h"
#include "shell/session/session_guard.h"
#include "tests/test_check.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <linux/input-event-codes.h>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

using namespace std::chrono_literals;

namespace {
  InputArea* restartInput(Node& node) {
    if (auto* button = dynamic_cast<Button*>(&node)) {
      for (const auto& child : button->children()) {
        auto* label = dynamic_cast<Label*>(child.get());
        if (label != nullptr && label->text() == i18n::tr("control-center.power-menu.restart")) {
          return button->inputArea();
        }
      }
    }
    for (const auto& child : node.children()) {
      if (auto* input = restartInput(*child)) {
        return input;
      }
    }
    return nullptr;
  }
} // namespace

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
  std::string authorizeError;
  int authorized = 0;
  bool authorizedInteractive = false;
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
          sdbus::registerMethod("AuthorizePower").implementedAs([&](const std::string& action, bool interactive) {
            TEST_CHECK(action == "reboot-to-firmware-setup" || action == "reboot" || action == "power-off");
            authorizedInteractive = interactive;
            ++authorized;
            if (!authorizeError.empty()) {
              throw sdbus::Error{sdbus::Error::Name{authorizeError}, "fixture authorization refusal"};
            }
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
  service_notice::setSink([&](service_notice::Level level, std::string, std::string title, std::string body, NoticeTarget) {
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
    SessionActionRunner runner(platform, sessionLockOf(lockScreen), runnerHooks);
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
    SessionActionRunner runner(platform, sessionLockOf(lockScreen), runnerHooks);
    SessionProvider launcher(&config, sessionHooksOf(runner));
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
    SessionActionRunner runner(platform, sessionLockOf(lockScreen), {});
    runner.requestFirmwareReboot(true, [&] { ++completed; });
    pump([&] { return completed != 0; });
    TEST_CHECK(completed == 1 && queries == 1 && sent == 1 && requestedInteractive && notices.empty());
  }
  preflightError = false;
  powerError.clear();

  // The authorization prompt comes before the reboot hooks: a dismissed or refused one runs none.
  for (const auto* refusal : {kDismissed, "org.freedesktop.PolicyKit1.Error.Cancelled",
                              "org.freedesktop.DBus.Error.AccessDenied", ""}) {
    queries = sent = authorized = 0;
    notices.clear();
    availability = "challenge";
    authorizeError = refusal;
    int hooks = 0;
    int hooksAfterAuthorization = 0;
    int completed = 0;
    SessionActionHooks runnerHooks;
    runnerHooks.onReboot = [&](auto done) {
      ++hooks;
      hooksAfterAuthorization += authorized == 1 ? 1 : 0;
      done(true);
    };
    SessionActionRunner runner(platform, sessionLockOf(lockScreen), runnerHooks);
    runner.requestFirmwareReboot(true, [&] { ++completed; });
    const bool granted = authorizeError.empty();
    pump([&] { return granted ? sent == 1 : completed == 1; });
    TEST_CHECK(authorized == 1 && authorizedInteractive);
    TEST_CHECK(hooks == (granted ? 1 : 0) && hooksAfterAuthorization == hooks && sent == (granted ? 1 : 0));
    const bool dismissed = authorizeError != "org.freedesktop.DBus.Error.AccessDenied" && !granted;
    TEST_CHECK(notices.size() == (!granted && !dismissed ? 1U : 0U));
  }
  authorizeError.clear();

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
  SessionActionRunner runner(platform, sessionLockOf(lockScreen));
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

  // Drive the real tile without a display or power service. A changed target cancels a held press.
  int firmwareClicks = 0;
  services.requestFirmwareReboot = [&] { ++firmwareClicks; };
  ordinaryRestarts = 0;
  PowerMenuPage page(services);
  auto root = page.create();
  auto* input = restartInput(*root);
  TEST_CHECK(input != nullptr);
  input->setSize(40.0F, 40.0F);
  const auto press = [&](bool down) { input->dispatchPress(10.0F, 10.0F, BTN_LEFT, down); };
  const auto alt = [&](bool down) { page.handleKey(XKB_KEY_Alt_L, 0, down, false); };

  press(true);
  alt(true);
  press(false);
  TEST_CHECK(firmwareClicks == 0 && ordinaryRestarts == 0);
  press(true);
  alt(false);
  press(false);
  TEST_CHECK(firmwareClicks == 0 && ordinaryRestarts == 0);
  press(true);
  alt(true);
  alt(false);
  press(false);
  TEST_CHECK(firmwareClicks == 0 && ordinaryRestarts == 0);

  press(true);
  press(false);
  TEST_CHECK(ordinaryRestarts == 1 && firmwareClicks == 0);
  alt(true);
  press(true);
  press(false);
  TEST_CHECK(ordinaryRestarts == 1 && firmwareClicks == 1);
  TEST_CHECK(input->activate()); // Assistive activation does not require a pointer press.
  TEST_CHECK(ordinaryRestarts == 1 && firmwareClicks == 2);

  press(true);
  page.onClose();
  auto rebuilt = page.create();
  TEST_CHECK(restartInput(*rebuilt) != nullptr);
  press(false);
  TEST_CHECK(ordinaryRestarts == 1 && firmwareClicks == 2 && sessions == 0);
  page.onClose();
  // Keep Restart's displayed and actual action stable until *both* Alt keys are released.
  // All callbacks below are fixture counters, never the real power backend.
  for (const auto first : {XKB_KEY_Alt_L, XKB_KEY_Alt_R}) {
    const auto second = first == XKB_KEY_Alt_L ? XKB_KEY_Alt_R : XKB_KEY_Alt_L;
    auto view = page.create();
    InputArea* target = restartInput(*view);
    TEST_CHECK(target != nullptr);
    target->setSize(40.0F, 40.0F);
    const int initialFirmware = firmwareClicks;
    const int initialOrdinary = ordinaryRestarts;
    page.handleKey(first, 0, true, false);
    page.handleKey(second, 0, true, false);
    target->dispatchPress(10, 10, BTN_LEFT, true);
    page.handleKey(first, 0, false, false);
    target->dispatchPress(10, 10, BTN_LEFT, false);
    TEST_CHECK(firmwareClicks == initialFirmware + 1 && ordinaryRestarts == initialOrdinary);
    page.handleKey(second, 0, false, false);
    target->dispatchPress(10, 10, BTN_LEFT, true);
    target->dispatchPress(10, 10, BTN_LEFT, false);
    TEST_CHECK(firmwareClicks == initialFirmware + 1 && ordinaryRestarts == initialOrdinary + 1);
    page.onClose();
  }
  service_notice::setSink({});
  std::filesystem::remove_all(fixture);
}
