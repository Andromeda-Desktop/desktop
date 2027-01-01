// The location agent against a GeoClue and a permission store on the test bus: a Flatpak app gets the location only
// with a stored yes, and a restarted GeoClue gets the agent again.
#include "dbus/session_bus.h"
#include "system/location_agent.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace std::chrono_literals;

namespace {

  using Table = std::map<std::string, std::vector<std::string>>;
  using Answer = std::tuple<bool, std::uint32_t>;

  // One run of GeoClue: a connection of its own, so its unique name ends with it.
  struct Geoclue {
    std::unique_ptr<sdbus::IConnection> connection =
        sdbus::createSessionBusConnection(sdbus::ServiceName{"org.freedesktop.GeoClue2"});
    std::unique_ptr<sdbus::IObject> manager =
        sdbus::createObject(*connection, sdbus::ObjectPath{"/org/freedesktop/GeoClue2/Manager"});
    std::unique_ptr<sdbus::IProxy> agent;
    std::string desktopId;
    std::map<std::string, Answer> answers;

    Geoclue() {
      manager
          ->addVTable(sdbus::registerMethod("AddAgent").implementedAs([this](const std::string& id) {
            desktopId = id;
            agent = sdbus::createProxy(
                *connection, sdbus::ServiceName{std::string{manager->getCurrentlyProcessedMessage().getSender()}},
                sdbus::ObjectPath{"/org/freedesktop/GeoClue2/Agent"}
            );
          }))
          .forInterface("org.freedesktop.GeoClue2.Manager");
    }

    void ask(const std::string& app) {
      agent->callMethodAsync("AuthorizeApp")
          .onInterface("org.freedesktop.GeoClue2.Agent")
          .withArguments(app, std::uint32_t{6})
          .uponReplyInvoke([this, app](std::optional<sdbus::Error> error, bool allowed, std::uint32_t level) {
            TEST_CHECK(!error.has_value());
            answers[app] = {allowed, level};
          });
    }
  };

} // namespace

int main() {
  const auto storeBus =
      sdbus::createSessionBusConnection(sdbus::ServiceName{"org.freedesktop.impl.portal.PermissionStore"});
  const auto store =
      sdbus::createObject(*storeBus, sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"});
  store
      ->addVTable(sdbus::registerMethod("Lookup").implementedAs([](const std::string& table, const std::string& id) {
        TEST_CHECK(table == "location" && id == "location");
        return std::tuple<Table, sdbus::Variant>{
            Table{{"org.maps", {"EXACT", "0"}}, {"org.refused", {"NONE", "0"}}}, sdbus::Variant{false}
        };
      }))
      .forInterface("org.freedesktop.impl.portal.PermissionStore");

  auto geoclue = std::make_unique<Geoclue>();
  SessionBus bus;
  const LocationAgent agent(bus.connection(), &bus);

  const auto pump = [&](const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready()) {
      TEST_CHECK(std::chrono::steady_clock::now() < end);
      bus.processPendingEvents();
      for (sdbus::IConnection* connection : {storeBus.get(), geoclue ? geoclue->connection.get() : nullptr}) {
        while (connection != nullptr && connection->processPendingEvent()) {
        }
      }
      std::this_thread::sleep_for(20us);
    }
  };

  pump([&] { return geoclue->agent != nullptr; });
  TEST_CHECK(geoclue->desktopId == LocationAgent::kDesktopId);
  for (const char* app : {"org.maps", "org.refused", "org.never-asked"}) {
    geoclue->ask(app);
  }
  pump([&] { return geoclue->answers.size() == 3; });
  TEST_CHECK(geoclue->answers.at("org.maps") == Answer(true, 6));
  TEST_CHECK(geoclue->answers.at("org.refused") == Answer(false, 0));
  TEST_CHECK(geoclue->answers.at("org.never-asked") == Answer(false, 0));

  geoclue.reset();
  geoclue = std::make_unique<Geoclue>();
  pump([&] { return geoclue->agent != nullptr; });
}
