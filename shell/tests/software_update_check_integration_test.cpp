// A check whose service dies after it took the call: the page stops saying that it checks, and says what happened.
#include "dbus/andromeda/software_update_service.h"
#include "dbus/session_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>

using namespace std::chrono_literals;

int main() {
  auto update = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.andromeda.Update1"});
  auto object = sdbus::createObject(*update, sdbus::ObjectPath{"/org/andromeda/Update1"});
  int checks = 0;
  object->addVTable(sdbus::registerMethod("Check").implementedAs([&] { ++checks; }))
      .forInterface("org.andromeda.Update1");

  SessionBus bus;
  SoftwareUpdateService service(bus, nullptr);
  const auto pumpFor = [&](std::chrono::milliseconds limit, const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      while (update != nullptr && update->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    return ready();
  };
  service.check();
  TEST_CHECK(pumpFor(5s, [&] { return checks == 1; }));
  (void)pumpFor(50ms, [] { return false; });
  TEST_CHECK(service.checking() && service.checkError().empty());

  object.reset();
  update.reset();
  TEST_CHECK(pumpFor(5s, [&] { return !service.checking(); }));
  TEST_CHECK(!service.checkError().empty());
}
