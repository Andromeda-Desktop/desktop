// Joins that end early, against a fake NetworkManager and andromeda-system on a private bus
// (dbus-run-session).
#include "core/timer_manager.h"
#include "dbus/network/network_manager_service.h"
#include "dbus/system_bus.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

  int gFailed = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                        \
      ++gFailed;                                                                                                       \
    }                                                                                                                  \
  } while (false)

  using VariantMap = std::map<std::string, sdbus::Variant>;
  using Settings = std::map<std::string, VariantMap>;

  struct FakeBus {
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> manager;
    std::unique_ptr<sdbus::IObject> system;
    std::vector<std::string> deleted;

    FakeBus() {
      manager = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/freedesktop/NetworkManager"});
      manager
          ->addVTable(
              sdbus::registerProperty("ActiveConnections").withGetter([] { return std::vector<sdbus::ObjectPath>{}; }),
              // The join has ended, and its object is gone, before anyone can look at it.
              sdbus::registerMethod("AddAndActivateConnection2")
                  .implementedAs([](const Settings& /*settings*/, const sdbus::ObjectPath& /*device*/,
                                    const sdbus::ObjectPath& /*object*/, const VariantMap& /*options*/) {
                    return std::tuple{
                        sdbus::ObjectPath{"/org/freedesktop/NetworkManager/Settings/7"},
                        sdbus::ObjectPath{"/org/freedesktop/NetworkManager/ActiveConnection/7"}, VariantMap{}
                    };
                  })
          )
          .forInterface("org.freedesktop.NetworkManager");
      system = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/andromeda/System1/Network"});
      system
          ->addVTable(
              sdbus::registerMethod("DeleteConnection").implementedAs([this](const sdbus::ObjectPath& path) {
                deleted.push_back(path);
              })
          )
          .forInterface("org.andromeda.System1.Network");
      connection->requestName(sdbus::ServiceName{"org.andromeda.System1"});
      connection->requestName(sdbus::ServiceName{"org.freedesktop.NetworkManager"});
    }
  };

  void run(SystemBus& bus, FakeBus& fake, const std::function<bool()>& ready, std::chrono::milliseconds limit = 5s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      while (fake.connection->processPendingEvent()) {
      }
      TimerManager::instance().tick();
      std::this_thread::sleep_for(1ms);
    }
  }

  void joinThatEndsAtOnce(SystemBus& bus, FakeBus& fake, NetworkManagerService& service) {
    AccessPointInfo ap;
    ap.path = "/org/freedesktop/NetworkManager/AccessPoint/1";
    ap.devicePath = "/org/freedesktop/NetworkManager/Devices/1";
    ap.ssid = "home";
    ap.secured = true;
    CHECK(service.activateAccessPoint(ap, "a password"));
    run(bus, fake, [&] { return !fake.deleted.empty() && service.state().joinFailure.has_value(); }, 2s);
    CHECK(fake.deleted == std::vector<std::string>{"/org/freedesktop/NetworkManager/Settings/7"});
    CHECK(service.state().joinFailure.has_value() && service.state().joinFailure->ssid == "home");
  }

} // namespace

int main() {
  setenv("DBUS_SYSTEM_BUS_ADDRESS", std::getenv("DBUS_SESSION_BUS_ADDRESS"), 1);
  FakeBus fake;
  SystemBus bus;
  NetworkManagerService service(bus);
  run(bus, fake, [&] { return service.available() && service.hasStateSnapshot(); });
  CHECK(service.available());
  joinThatEndsAtOnce(bus, fake, service);
  return gFailed == 0 ? 0 : 1;
}
