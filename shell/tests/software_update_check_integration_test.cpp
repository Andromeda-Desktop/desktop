// A check whose service dies after it took the call: the page stops saying that it checks, and says what happened.
#include "dbus/andromeda/software_update_service.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <utility>

using namespace std::chrono_literals;

int main() {
  auto update = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.andromeda.Update1"});
  auto object = sdbus::createObject(*update, sdbus::ObjectPath{"/org/andromeda/Update1"});
  const sdbus::InterfaceName updateInterface{"org.andromeda.Update1"};
  int checks = 0;
  std::string channel = "early";
  bool waiting = false;
  object->addVTable(
      sdbus::registerMethod("Check").implementedAs([&] { ++checks; }),
      sdbus::registerMethod("CheckIfOld").implementedAs([] {}),
      sdbus::registerProperty("Channel").withGetter([&] { return channel; }),
      sdbus::registerProperty("WaitingForStable").withGetter([&] { return waiting; })
  ).forInterface(updateInterface);
  auto helper = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.andromeda.UpdateHelper1"});
  auto root = sdbus::createObject(*helper, sdbus::ObjectPath{"/org/andromeda/UpdateHelper1"});
  std::optional<sdbus::Result<>> reply;
  std::string requested;
  root->addVTable(sdbus::registerMethod("SetChannel").implementedAs(
      [&](sdbus::Result<>&& result, const std::string& value) {
        requested = value;
        reply.emplace(std::move(result));
      }
  )).forInterface("org.andromeda.UpdateHelper1");

  SessionBus bus;
  SystemBus system;
  SoftwareUpdateService service(bus, &system);
  const auto pumpFor = [&](std::chrono::milliseconds limit, const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      system.processPendingEvents();
      while (update != nullptr && update->processPendingEvent()) {
      }
      while (helper->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    return ready();
  };
  service.refresh();
  TEST_CHECK(pumpFor(5s, [&] { return service.channel() == SoftwareUpdateChannel::Early; }));
  service.setChannel(SoftwareUpdateChannel::Stable);
  TEST_CHECK(pumpFor(5s, [&] { return reply.has_value(); }));
  TEST_CHECK(requested == "stable" && service.changingChannel() && service.channel() == SoftwareUpdateChannel::Early);
  reply->returnError(sdbus::Error{sdbus::Error::Name{"org.freedesktop.DBus.Error.AccessDenied"}, "Denied"});
  reply.reset();
  TEST_CHECK(pumpFor(5s, [&] { return !service.changingChannel(); }));
  TEST_CHECK(service.channel() == SoftwareUpdateChannel::Early && !service.checkError().empty());

  service.setChannel(SoftwareUpdateChannel::Stable);
  TEST_CHECK(pumpFor(5s, [&] { return reply.has_value(); }));
  channel = "stable";
  waiting = true;
  reply->returnResults();
  reply.reset();
  TEST_CHECK(pumpFor(5s, [&] { return service.channel() == SoftwareUpdateChannel::Stable && service.waitingForStable(); }));
  TEST_CHECK(!service.changingChannel() && service.checkError().empty());

  service.check();
  TEST_CHECK(pumpFor(5s, [&] { return checks == 1; }));
  (void)pumpFor(50ms, [] { return false; });
  TEST_CHECK(service.checking() && service.checkError().empty());

  object.reset();
  update.reset();
  TEST_CHECK(pumpFor(5s, [&] { return !service.checking(); }));
  TEST_CHECK(!service.checkError().empty());
}
