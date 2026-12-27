// Joins and VPNs that end early, against a fake NetworkManager and andromeda-system on a private bus
// (dbus-run-session).
#include "core/timer_manager.h"
#include "dbus/network/network_manager_service.h"
#include "dbus/network/nm_vpn_activation.h"
#include "dbus/system_bus.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <utility>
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

  constexpr auto kActiveInterface = "org.freedesktop.NetworkManager.Connection.Active";
  constexpr std::uint32_t kActivated = 2;
  constexpr std::uint32_t kDeactivated = 4;
  constexpr std::uint32_t kReasonUserDisconnected = 2;

  // An active connection, as NetworkManager shows it.
  struct Active {
    std::unique_ptr<sdbus::IObject> object;
    std::uint32_t state = 1;

    Active(sdbus::IConnection& bus, const std::string& path, const std::string& profile)
        : object(sdbus::createObject(bus, sdbus::ObjectPath{path})) {
      object
          ->addVTable(
              sdbus::registerProperty("Connection").withGetter([profile] { return sdbus::ObjectPath{profile}; }),
              sdbus::registerProperty("State").withGetter([this] { return state; }),
              sdbus::registerSignal("StateChanged").withParameters<std::uint32_t, std::uint32_t>()
          )
          .forInterface(kActiveInterface);
    }

    void change(std::uint32_t next, std::uint32_t reason) {
      state = next;
      object->emitSignal("StateChanged").onInterface(kActiveInterface).withArguments(next, reason);
    }
  };

  struct FakeBus {
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> manager;
    std::unique_ptr<sdbus::IObject> system;
    std::map<std::string, std::unique_ptr<Active>> actives;
    std::vector<sdbus::Result<sdbus::ObjectPath>> activations; // held until the test answers
    std::vector<std::string> deactivated;
    std::vector<std::string> deleted;

    FakeBus() {
      manager = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/freedesktop/NetworkManager"});
      manager
          ->addVTable(
              sdbus::registerProperty("ActiveConnections").withGetter([this] {
                std::vector<sdbus::ObjectPath> paths;
                for (const auto& [path, active] : actives) {
                  paths.emplace_back(path);
                }
                return paths;
              }),
              sdbus::registerMethod("ActivateConnection")
                  .implementedAs([this](sdbus::Result<sdbus::ObjectPath>&& result, const sdbus::ObjectPath& /*profile*/,
                                        const sdbus::ObjectPath& /*device*/, const sdbus::ObjectPath& /*object*/) {
                    activations.push_back(std::move(result));
                  }),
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
              sdbus::registerMethod("DeactivateConnection").implementedAs([this](const sdbus::ObjectPath& path) {
                deactivated.push_back(path);
              }),
              sdbus::registerMethod("DeleteConnection").implementedAs([this](const sdbus::ObjectPath& path) {
                deleted.push_back(path);
              })
          )
          .forInterface("org.andromeda.System1.Network");
      connection->requestName(sdbus::ServiceName{"org.andromeda.System1"});
      connection->requestName(sdbus::ServiceName{"org.freedesktop.NetworkManager"});
    }

    Active& start(const std::string& path, const std::string& profile) {
      return *(actives[path] = std::make_unique<Active>(*connection, path, profile));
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

  // Every attempt reports its end, also one that another program ended.
  void vpnEndIsReported(SystemBus& bus, FakeBus& fake) {
    std::vector<std::string> log;
    NmVpnActivation vpn(
        bus, NmVpnActivation::Hooks{
                 .failed = [&](const std::string& path, VpnFailureKind) { log.push_back("failed " + path); },
                 .answered = [] {},
                 .cameUp = [&](const std::string& path) { log.push_back("up " + path); },
                 .unwanted = [&](const std::string& path) { log.push_back("unwanted " + path); },
                 .ended =
                     [&](const std::string& path, std::optional<VpnFailureKind> kind) {
                       log.push_back((kind.has_value() ? "lost " : "off ") + path);
                     },
                 .abandoned = [&](const std::string& path) { log.push_back("abandoned " + path); },
             }
    );
    const auto asked = [&](std::size_t count) { return [&, count] { return fake.activations.size() == count; }; };
    CHECK(vpn.activate("/vpn/1"));
    run(bus, fake, asked(1));
    Active& first = fake.start("/active/1", "/vpn/1");
    fake.activations[0].returnResults(sdbus::ObjectPath{"/active/1"});
    run(bus, fake, [] { return false; }, 50ms);
    first.change(kDeactivated, kReasonUserDisconnected);
    run(bus, fake, [&] { return !log.empty(); }, 1s);
    CHECK((log == std::vector<std::string>{"abandoned /vpn/1", "off /vpn/1"}));

    // Turned off before the answer; then on again: only the first request is unwanted.
    log.clear();
    CHECK(vpn.activate("/vpn/2"));
    vpn.turnOff("/vpn/2");
    CHECK(vpn.activate("/vpn/2"));
    run(bus, fake, asked(3));
    fake.activations[1].returnResults(sdbus::ObjectPath{"/active/2"});
    fake.activations[2].returnResults(sdbus::ObjectPath{"/active/3"});
    run(bus, fake, [] { return false; }, 50ms);
    CHECK(log == std::vector<std::string>{"unwanted /vpn/2"});
    log.clear();
    CHECK(vpn.activate("/vpn/2"));
    run(bus, fake, asked(4));
    fake.activations[3].returnResults(sdbus::ObjectPath{"/active/4"});
    run(bus, fake, [] { return false; }, 50ms);
    CHECK(log.empty());
    fake.activations.clear();
    fake.actives.clear();
  }

  void vpnTurnedOffEarly(SystemBus& bus, FakeBus& fake, NetworkManagerService& service) {
    const VpnConnectionInfo vpn{.path = "/vpn/late", .name = "late"};
    CHECK(service.activateVpnConnection(vpn));
    run(bus, fake, [&] { return fake.activations.size() == 1; });
    CHECK(service.deactivateVpnConnection(vpn));
    run(bus, fake, [] { return false; }, 100ms);
    CHECK(fake.deactivated.empty());
    fake.start("/active/late", "/vpn/late");
    fake.activations[0].returnResults(sdbus::ObjectPath{"/active/late"});
    run(bus, fake, [&] { return !fake.deactivated.empty(); }, 2s);
    CHECK(fake.deactivated == std::vector<std::string>{"/active/late"});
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
  vpnEndIsReported(bus, fake);
  NetworkManagerService service(bus);
  run(bus, fake, [&] { return service.available() && service.hasStateSnapshot(); });
  CHECK(service.available());
  joinThatEndsAtOnce(bus, fake, service);
  vpnTurnedOffEarly(bus, fake, service);
  return gFailed == 0 ? 0 : 1;
}
