// The agents that give NetworkManager and iwd a password, against fakes of both on a private bus (dbus-run-session): an
// agent is registered again after a failure and after a restart of its service, and a Wi-Fi password only goes to the
// network it was typed for.
#include "core/timer_manager.h"
#include "dbus/network/iwd_secret_agent.h"
#include "dbus/network/iwd_service.h"
#include "dbus/network/network_secret_agent.h"
#include "dbus/system_bus.h"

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

  using OrderedNetwork = sdbus::Struct<sdbus::ObjectPath, std::int16_t>;

  const sdbus::ServiceName kIwd{"net.connman.iwd"};
  const sdbus::ObjectPath kStation{"/net/connman/iwd/0/3"};
  const sdbus::ObjectPath kHome{"/net/connman/iwd/0/3/686f6d65_psk"};
  const sdbus::ObjectPath kCafe{"/net/connman/iwd/0/3/63616665_psk"};
  const sdbus::ObjectPath kHidden{"/net/connman/iwd/0/3/686964_psk"};

  // One run of iwd: it owns the name until it is destroyed.
  struct FakeIwd {
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection();
    std::vector<std::unique_ptr<sdbus::IObject>> objects;
    std::vector<sdbus::Result<>> connects; // held, as iwd answers when the join is over
    int refusals = 0;
    int registrations = 0;
    std::string agent;

    explicit FakeIwd(int refuse) : refusals(refuse) {
      auto root = sdbus::createObject(*connection, sdbus::ObjectPath{"/"});
      root->addObjectManager();
      objects.push_back(std::move(root));
      auto manager = sdbus::createObject(*connection, sdbus::ObjectPath{"/net/connman/iwd"});
      sdbus::IObject* raw = manager.get();
      manager
          ->addVTable(
              sdbus::registerMethod("RegisterAgent").implementedAs([this, raw](const sdbus::ObjectPath& /*path*/) {
                ++registrations;
                if (refusals > 0) {
                  --refusals;
                  throw sdbus::Error{sdbus::Error::Name{"net.connman.iwd.Failed"}, "not ready"};
                }
                agent = raw->getCurrentlyProcessedMessage().getSender();
              }),
              sdbus::registerMethod("UnregisterAgent").implementedAs([](const sdbus::ObjectPath& /*path*/) {})
          )
          .forInterface("net.connman.iwd.AgentManager");
      objects.push_back(std::move(manager));
      auto station = sdbus::createObject(*connection, kStation);
      station->addVTable(sdbus::registerProperty("Name").withGetter([] { return std::string{"wlan0"}; }))
          .forInterface("net.connman.iwd.Device");
      station
          ->addVTable(
              sdbus::registerProperty("State").withGetter([] { return std::string{"disconnected"}; }),
              sdbus::registerMethod("GetOrderedNetworks").implementedAs([] {
                return std::vector<OrderedNetwork>{{kHome, std::int16_t{-5000}}, {kCafe, std::int16_t{-6000}}};
              }),
              sdbus::registerMethod("ConnectHiddenNetwork")
                  .implementedAs([this](sdbus::Result<>&& result, const std::string& /*ssid*/) {
                    connects.push_back(std::move(result));
                  })
          )
          .forInterface("net.connman.iwd.Station");
      objects.push_back(std::move(station));
      for (const auto& [path, name] : {std::pair{kHome, "home"}, std::pair{kCafe, "cafe"}}) {
        auto network = sdbus::createObject(*connection, path);
        network
            ->addVTable(
                sdbus::registerProperty("Name").withGetter([name] { return std::string{name}; }),
                sdbus::registerProperty("Type").withGetter([] { return std::string{"psk"}; }),
                sdbus::registerMethod("Connect").implementedAs([this](sdbus::Result<>&& result) {
                  connects.push_back(std::move(result));
                })
            )
            .forInterface("net.connman.iwd.Network");
        objects.push_back(std::move(network));
      }
      connection->requestName(kIwd);
    }
  };

  // One run of NetworkManager, with nothing but its list of agents.
  struct FakeNetworkManager {
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> manager;
    int refusals = 0;
    std::vector<std::uint32_t> registered; // the capabilities of each agent

    explicit FakeNetworkManager(int refuse) : refusals(refuse) {
      manager = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/freedesktop/NetworkManager/AgentManager"});
      manager
          ->addVTable(
              sdbus::registerMethod("RegisterWithCapabilities")
                  .implementedAs([this](const std::string& /*identifier*/, std::uint32_t capabilities) {
                    if (refusals > 0) {
                      --refusals;
                      throw sdbus::Error{sdbus::Error::Name{"org.freedesktop.NetworkManager.AgentManager.Failed"}, "busy"};
                    }
                    registered.push_back(capabilities);
                  }),
              sdbus::registerMethod("Unregister").implementedAs([] {})
          )
          .forInterface("org.freedesktop.NetworkManager.AgentManager");
      connection->requestName(sdbus::ServiceName{"org.freedesktop.NetworkManager"});
    }
  };

  template <typename Fake>
  void run(SystemBus& bus, Fake* fake, const std::function<bool()>& ready, std::chrono::milliseconds limit = 5s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      while (fake != nullptr && fake->connection->processPendingEvent()) {
      }
      TimerManager::instance().tick();
      std::this_thread::sleep_for(1ms);
    }
  }

  // What iwd gets when it asks for the password of a network: the password, or "refused".
  std::string ask(SystemBus& bus, FakeIwd& iwd, const sdbus::ObjectPath& network) {
    auto proxy = sdbus::createProxy(
        *iwd.connection, sdbus::ServiceName{iwd.agent}, sdbus::ObjectPath{"/net/connman/iwd/Agent"}
    );
    std::optional<std::string> answer;
    proxy->callMethodAsync("RequestPassphrase")
        .onInterface("net.connman.iwd.Agent")
        .withArguments(network)
        .uponReplyInvoke([&answer](std::optional<sdbus::Error> error, const std::string& passphrase) {
          answer = error.has_value() ? "refused" : passphrase;
        });
    run(bus, &iwd, [&] { return answer.has_value(); });
    return answer.value_or("no answer");
  }

  void networkManagerRestarts(SystemBus& bus) {
    auto manager = std::make_unique<FakeNetworkManager>(1);
    NetworkSecretAgent agent(bus);
    const auto registered = [&] { return !manager->registered.empty(); };
    run(bus, manager.get(), registered);
    CHECK(manager->registered == std::vector<std::uint32_t>{1});
    manager.reset();
    manager = std::make_unique<FakeNetworkManager>(0);
    run(bus, manager.get(), registered);
    CHECK(manager->registered == std::vector<std::uint32_t>{1});
    // It leaves first: the agent's last call would wait for an answer of this thread.
    manager.reset();
    run<FakeNetworkManager>(bus, nullptr, [] { return false; }, 100ms);
  }

} // namespace

int main() {
  setenv("DBUS_SYSTEM_BUS_ADDRESS", std::getenv("DBUS_SESSION_BUS_ADDRESS"), 1);
  auto iwd = std::make_unique<FakeIwd>(1);
  SystemBus bus;
  networkManagerRestarts(bus);
  IwdService service(bus);
  service.setSecretAgent(std::make_unique<IwdSecretAgent>(bus));

  run(bus, iwd.get(), [&] { return !iwd->agent.empty() && service.accessPoints().size() == 2; });
  CHECK(iwd->registrations == 2 && !iwd->agent.empty());
  CHECK(service.accessPoints().size() == 2);
  AccessPointInfo home;
  AccessPointInfo cafe;
  for (const AccessPointInfo& ap : service.accessPoints()) {
    (ap.ssid == "home" ? home : cafe) = ap;
  }
  const auto joined = [&](std::size_t count) { return [&, count] { return iwd->connects.size() == count; }; };

  CHECK(service.activateAccessPoint(home, "for-home"));
  run(bus, iwd.get(), joined(1));
  CHECK(ask(bus, *iwd, kCafe) == "refused");
  CHECK(ask(bus, *iwd, kHome) == "for-home");
  CHECK(ask(bus, *iwd, kHome) == "refused");

  // Another network is picked before iwd asked for the first one's password.
  CHECK(service.activateAccessPoint(home, "for-home"));
  CHECK(service.activateAccessPoint(cafe));
  run(bus, iwd.get(), joined(3));
  CHECK(ask(bus, *iwd, kCafe) == "refused");
  CHECK(ask(bus, *iwd, kHome) == "refused");

  // A hidden network has no object until iwd joins it.
  CHECK(service.joinHiddenNetwork("hid", INetworkService::HiddenSecurity::Password, "for-hidden"));
  run(bus, iwd.get(), joined(4));
  CHECK(ask(bus, *iwd, kCafe) == "refused");
  CHECK(ask(bus, *iwd, kHidden) == "for-hidden");
  CHECK(service.joinHiddenNetwork("hid", INetworkService::HiddenSecurity::Password, "for-hidden"));
  CHECK(service.joinHiddenNetwork("open", INetworkService::HiddenSecurity::Open, ""));
  run(bus, iwd.get(), joined(6));
  CHECK(ask(bus, *iwd, kHidden) == "refused");

  iwd.reset();
  run<FakeIwd>(bus, nullptr, [&] { return service.accessPoints().empty(); });
  iwd = std::make_unique<FakeIwd>(0);
  run(bus, iwd.get(), [&] { return !iwd->agent.empty() && service.accessPoints().size() == 2; });
  CHECK(iwd->registrations == 1);
  if (!iwd->agent.empty()) {
    CHECK(service.activateAccessPoint(cafe, "for-cafe"));
    run(bus, iwd.get(), joined(1));
    CHECK(ask(bus, *iwd, kCafe) == "for-cafe");
  }

  // Leave iwd's name free first, so nothing waits for an answer of this thread.
  iwd.reset();
  run<FakeIwd>(bus, nullptr, [&] { return service.accessPoints().empty(); });
  return gFailed == 0 ? 0 : 1;
}
