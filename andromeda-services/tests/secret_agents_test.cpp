// The agents that give NetworkManager and iwd a password, against fakes of both on a private bus (dbus-run-session): an
// agent is registered again after a failure and after a restart of its service, and a Wi-Fi password only goes to the
// network it was typed for.
#include "core/timer_manager.h"
#include "dbus/network/iwd_secret_agent.h"
#include "dbus/network/iwd_service.h"
#include "dbus/network/network_secret_agent.h"
#include "dbus/system_bus.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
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

  // NetworkManager's requests and cancels, the user's answers and NetworkManager restarts in random order.
  void networkManagerRandomOrder(SystemBus& bus) {
    using Settings = std::map<std::string, std::map<std::string, sdbus::Variant>>;
    constexpr auto kAgent = "org.freedesktop.NetworkManager.SecretAgent";
    constexpr auto kNoSecrets = "org.freedesktop.NetworkManager.SecretManager.NoSecrets";
    constexpr auto kUserCanceled = "org.freedesktop.NetworkManager.SecretManager.UserCanceled";
    const std::array<sdbus::ObjectPath, 2> paths{
        sdbus::ObjectPath{"/org/freedesktop/NetworkManager/Settings/1"},
        sdbus::ObjectPath{"/org/freedesktop/NetworkManager/Settings/2"},
    };
    const std::array<std::string, 5> settings{"vpn", "wireguard", "802-11-wireless-security", "802-1x", "gsm"};

    auto manager = std::make_unique<FakeNetworkManager>(0);
    NetworkSecretAgent agent(bus);
    std::uint64_t shown = 0; // the id of the request on screen; 0 after its end
    agent.setRequestCallback([&shown](const NetworkSecretAgent::SecretRequest* request) {
      shown = request != nullptr ? request->id : 0;
    });
    run(bus, manager.get(), [&] { return !manager->registered.empty(); });
    const sdbus::ServiceName agentName = bus.connection().getUniqueName();
    const auto proxyOf = [&agentName](FakeNetworkManager& from) {
      return sdbus::createProxy(
          *from.connection, agentName, sdbus::ObjectPath{"/org/freedesktop/NetworkManager/SecretAgent"}
      );
    };
    auto proxy = proxyOf(*manager);

    // Twice: the agent has then read all NetworkManager sent, and NetworkManager all the agent sent back.
    const auto roundTrip = [&] {
      for (int i = 0; i < 2; ++i) {
        bool pong = false;
        proxy->callMethodAsync("Ping")
            .onInterface("org.freedesktop.DBus.Peer")
            .uponReplyInvoke([&pong](std::optional<sdbus::Error> /*error*/) { pong = true; });
        const auto end = std::chrono::steady_clock::now() + 5s;
        while (!pong && std::chrono::steady_clock::now() < end) {
          bus.processPendingEvents();
          while (manager->connection->processPendingEvent()) {
          }
          std::this_thread::sleep_for(20us);
        }
        CHECK(pong);
      }
    };

    struct Prompt {
      std::size_t call;
      std::size_t path;
      std::string setting;
      std::uint64_t id;
    };
    std::optional<Prompt> open;
    std::uint64_t lastId = 0;
    // Per GetSecrets call: empty while unanswered, else the setting it filled or the error name.
    std::vector<std::string> replies;
    std::vector<std::string> expected;
    const auto finish = [&](std::string reply) {
      if (open.has_value()) {
        expected[open->call] = std::move(reply);
        open.reset();
      }
    };

    for (std::uint32_t seed = 1; seed <= 4; ++seed) {
      std::mt19937 rng(seed);
      for (int step = 0; step < 250; ++step) {
        const std::size_t path = rng() % paths.size();
        // VPN settings more often, so prompts meet cancels and answers.
        const std::string setting = settings[(rng() & 1U) != 0 ? rng() % 2 : rng() % settings.size()];
        switch (rng() % 8) {
        case 0:
        case 1:
        case 2: {
          const std::size_t call = replies.size();
          replies.emplace_back();
          expected.emplace_back();
          const std::uint32_t flags = rng() % 8 == 0 ? 0U : 1U;
          proxy->callMethodAsync("GetSecrets")
              .onInterface(kAgent)
              .withArguments(
                  Settings{{"connection", {{"id", sdbus::Variant{std::string{"work"}}}}}}, paths[path], setting,
                  std::vector<std::string>{}, flags
              )
              .uponReplyInvoke([&replies, call](std::optional<sdbus::Error> error, const Settings& secrets) {
                replies[call] = error.has_value() ? std::string{error->getName()}
                    : secrets.size() == 1         ? secrets.begin()->first
                                                  : std::string{"no setting"};
              });
          if (flags == 0U) {
            expected[call] = kNoSecrets;
          } else if (setting == "802-11-wireless-security" || setting == "802-1x") {
            expected[call] = kUserCanceled;
          } else if ((setting != "vpn" && setting != "wireguard") || open.has_value()) {
            expected[call] = kNoSecrets;
          } else {
            open = Prompt{.call = call, .path = path, .setting = setting, .id = ++lastId};
          }
          break;
        }
        case 3:
          proxy->callMethodAsync("CancelGetSecrets")
              .onInterface(kAgent)
              .withArguments(paths[path], setting)
              .uponReplyInvoke([](std::optional<sdbus::Error> error) { CHECK(!error.has_value()); });
          if (open.has_value() && open->path == path && open->setting == setting) {
            finish(kUserCanceled);
          }
          break;
        case 4:
          agent.submit({"secret"});
          if (open.has_value()) {
            finish(open->setting);
          }
          break;
        case 5:
          agent.cancel();
          finish(kUserCanceled);
          break;
        case 6:
          if (rng() % 8 == 0) {
            auto left = std::move(manager);
            auto leftProxy = std::move(proxy);
            left->connection->releaseName(sdbus::ServiceName{"org.freedesktop.NetworkManager"});
            manager = std::make_unique<FakeNetworkManager>(0);
            proxy = proxyOf(*manager);
            finish(kUserCanceled);
            run(bus, manager.get(), [&] { return !manager->registered.empty(); });
            CHECK(!manager->registered.empty());
            roundTrip();
            // The one that left still gets the answer to its open request.
            while (left->connection->processPendingEvent()) {
            }
          }
          break;
        default:
          break;
        }
        const int failures = gFailed;
        roundTrip();
        const NetworkSecretAgent::SecretRequest* request = agent.pendingRequest();
        CHECK((request != nullptr) == open.has_value());
        CHECK((request != nullptr ? request->id : 0) == (open.has_value() ? open->id : 0));
        CHECK(shown == (open.has_value() ? open->id : 0));
        CHECK(replies == expected);
        if (gFailed != failures) {
          std::fprintf(stderr, "seed %u step %d\n", seed, step);
          return;
        }
      }
    }
    agent.cancel();
    finish(kUserCanceled);
    roundTrip();
    CHECK(replies == expected);
    CHECK(std::ranges::count(replies, std::string{}) == 0);
    // It leaves first: the agent's last call would wait for an answer of this thread.
    manager->connection->releaseName(sdbus::ServiceName{"org.freedesktop.NetworkManager"});
    roundTrip();
  }

} // namespace

int main() {
  setenv("DBUS_SYSTEM_BUS_ADDRESS", std::getenv("DBUS_SESSION_BUS_ADDRESS"), 1);
  auto iwd = std::make_unique<FakeIwd>(1);
  SystemBus bus;
  networkManagerRestarts(bus);
  networkManagerRandomOrder(bus);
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
