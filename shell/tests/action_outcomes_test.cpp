#include "dbus/andromeda/software_update_service.h"
#include "dbus/service_notice.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"
#include "dbus/system_interactive_call.h"
#include "dbus/udisks/udisks_service.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>

using namespace std::chrono_literals;

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);
  auto fake = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.andromeda.UpdateHelper1"});
  const std::string denied = "org.freedesktop.DBus.Error.AccessDenied";
  const std::string cancelled = "org.freedesktop.PolicyKit1.Error.Cancelled";
  auto reason = denied;
  auto refuse = [&] { throw sdbus::Error(sdbus::Error::Name{reason}, "same message"); };
  auto helper = sdbus::createObject(*fake, sdbus::ObjectPath{"/org/andromeda/UpdateHelper1"});
  helper->addVTable(
      sdbus::registerMethod("UpgradeAndromeda").implementedAs(refuse),
      sdbus::registerMethod("ScheduleTonight").implementedAs([&](bool) { refuse(); })
  ).forInterface("org.andromeda.UpdateHelper1");
  fake->requestName(sdbus::ServiceName{"org.freedesktop.UDisks2"});
  const std::string block = "/org/freedesktop/UDisks2/block_devices/test";
  auto fs = sdbus::createObject(*fake, sdbus::ObjectPath{block});
  fs->addVTable(sdbus::registerMethod("Unmount").implementedAs(
      [&](const std::map<std::string, sdbus::Variant>&) { refuse(); }
  )).forInterface("org.freedesktop.UDisks2.Filesystem");

  SystemBus bus;
  SessionBus user;
  auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      while (fake->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  int notices = 0;
  std::string lastBody;
  service_notice::setSink([&](service_notice::Level level, std::string, std::string title, std::string body, NoticeTarget) {
    TEST_CHECK(level == service_notice::Level::Error && !title.empty());
    lastBody = std::move(body);
    ++notices;
  });

  SoftwareUpdateService updates(user, &bus);
  updates.upgradeAndromeda();
  pump([&] { return updates.runState() != UpdateRunState::Running; });
  TEST_CHECK(updates.runState() == UpdateRunState::Failed);
  TEST_CHECK(!updates.resultMessage().empty() && updates.resultMessage() != "same message");
  reason = cancelled;
  updates.retry();
  pump([&] { return updates.runState() != UpdateRunState::Running; });
  TEST_CHECK(updates.runState() == UpdateRunState::Idle && updates.resultMessage().empty());
  TEST_CHECK(notices == 0);

  reason = denied;
  updates.scheduleTonight(true);
  pump([&] { return notices == 1; });
  TEST_CHECK(!updates.tonight() && lastBody == service_notice::failureReason(denied));
  UDisksService drives(bus);
  reason = "org.freedesktop.UDisks2.Error.DeviceBusy";
  drives.eject(block);
  pump([&] { return notices == 2; });
  TEST_CHECK(lastBody == service_notice::failureReason(reason));
  service_notice::actionFailed(
      "Drives", "Eject", NoticeTarget::Nothing{}, "org.freedesktop.UDisks2.Error.NotAuthorizedDismissed"
  );
  TEST_CHECK(notices == 2);

  std::string received;
  dbus::callInteractive(bus, "org.andromeda.UpdateHelper1", "/org/andromeda/UpdateHelper1",
                        "org.andromeda.UpdateHelper1", "UpgradeAndromeda", [](sd_bus_message*) { return 0; },
                        [&](sd_bus_message* result, std::string, std::string_view name) {
                          TEST_CHECK(!result);
                          received = name;
                        });
  pump([&] { return !received.empty(); });
  TEST_CHECK(received == reason);
  service_notice::setSink({});
}
