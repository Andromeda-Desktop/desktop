// logind's idle block as the shell counts it, across a restart of System1: what changed while System1 was away is read
// from the new one, which announces only later changes.
#include "dbus/idle/screensaver_service.h"
#include "dbus/system_bus.h"
#include "protocols/bus_names.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {
  using Inhibitor = sdbus::Struct<std::string, std::string, std::string, std::string, std::uint32_t, std::uint32_t>;

  struct System1 {
    std::unique_ptr<sdbus::IConnection> connection =
        sdbus::createSessionBusConnection(sdbus::ServiceName{busname::kSystem1});
    std::unique_ptr<sdbus::IObject> login =
        sdbus::createObject(*connection, sdbus::ObjectPath{"/org/andromeda/System1/Login"});

    explicit System1(const bool& blocked) {
      login
          ->addVTable(
              sdbus::registerMethod("ListInhibitors").implementedAs([&blocked] {
                return blocked ? std::vector{Inhibitor{"idle", "a film", "plays", "block", 1000U, 1U}}
                               : std::vector<Inhibitor>{};
              }),
              sdbus::registerSignal("ManagerPropertiesChanged").withParameters<std::vector<std::string>>("names")
          )
          .forInterface("org.andromeda.System1.Login");
    }
  };
} // namespace

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);

  auto logind = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.freedesktop.login1"});
  bool blocked = true;
  auto system1 = std::make_unique<System1>(blocked);
  SystemBus bus;
  ScreenSaverService service(&bus);
  const auto pump = [&](const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      service.processPendingEvents();
      while (system1 != nullptr && system1->connection->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  pump([&] { return service.inhibitLocks() == 1; });

  // The film ends while System1 restarts.
  system1.reset();
  blocked = false;
  system1 = std::make_unique<System1>(blocked);
  pump([&] { return service.inhibitLocks() == 0; });

  // And one starts.
  system1.reset();
  blocked = true;
  system1 = std::make_unique<System1>(blocked);
  pump([&] { return service.inhibitLocks() == 1; });
}
