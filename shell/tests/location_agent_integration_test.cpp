// The location agent against a GeoClue and a permission store on the test bus: a Flatpak app gets the location no
// finer than its stored accuracy, and a restarted GeoClue gets the agent again.
#include "dbus/session_bus.h"
#include "system/app_permissions.h"
#include "system/location_agent.h"
#include "tests/test_check.h"

#include <algorithm>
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
#include <utility>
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
    std::map<std::pair<std::string, std::uint32_t>, Answer> answers;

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

    void ask(const std::string& app, std::uint32_t requested) {
      agent->callMethodAsync("AuthorizeApp")
          .onInterface("org.freedesktop.GeoClue2.Agent")
          .withArguments(app, requested)
          .uponReplyInvoke([this, app, requested](std::optional<sdbus::Error> error, bool allowed, std::uint32_t level) {
            TEST_CHECK(!error.has_value());
            answers[{app, requested}] = {allowed, level};
          });
    }
  };

} // namespace

int main() {
  const auto storeBus =
      sdbus::createSessionBusConnection(sdbus::ServiceName{"org.freedesktop.impl.portal.PermissionStore"});
  const auto store =
      sdbus::createObject(*storeBus, sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"});
  std::map<std::string, Table> tables = {{"location", {
      {"org.maps", {"EXACT", "0"}},
      {"org.weather", {"CITY", "123"}},
      {"org.refused", {"NONE", "0"}},
      {"org.unknown", {"PRECISE", "0"}},
      {"org.lowercase", {"exact", "0"}},
      {"org.empty", {}},
  }}};
  bool broken = false; // the table of remembered accuracies answers nothing but errors
  const auto failWhenBroken = [&broken](const std::string& table) {
    if (broken && table != "location") {
      throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.IOError"}, "broken");
    }
  };
  store
      ->addVTable(
          sdbus::registerMethod("Lookup").implementedAs([&tables, failWhenBroken](const std::string& table, const std::string& id) {
            failWhenBroken(table);
            TEST_CHECK(id == "location");
            if (!tables.contains(table)) {
              throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.portal.Error.NotFound"}, "no entry");
            }
            return std::tuple<Table, sdbus::Variant>{tables.at(table), sdbus::Variant{false}};
          }),
          sdbus::registerMethod("SetPermission")
              .implementedAs([&tables, failWhenBroken](const std::string& table, bool create, const std::string& id,
                                                       const std::string& app, const std::vector<std::string>& values) {
                failWhenBroken(table);
                TEST_CHECK(id == "location" && (create || tables.contains(table)));
                tables[table][app] = values;
              })
      )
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
  constexpr std::uint32_t kCountry = 1;
  constexpr std::uint32_t kCity = 4;
  constexpr std::uint32_t kStreet = 6;
  constexpr std::uint32_t kExact = 8;
  const std::map<std::pair<std::string, std::uint32_t>, Answer> expected = {
      {{"org.maps", kExact}, {true, kExact}},
      {{"org.maps", kStreet}, {true, kStreet}},
      {{"org.maps", 7}, {false, 0}},
      {{"org.maps", 99}, {false, 0}},
      {{"org.weather", kExact}, {true, kCity}},
      {{"org.weather", kCity}, {true, kCity}},
      {{"org.weather", kCountry}, {true, kCountry}},
      {{"org.refused", kExact}, {false, 0}},
      {{"org.unknown", kExact}, {false, 0}},
      {{"org.lowercase", kExact}, {false, 0}},
      {{"org.empty", kExact}, {false, 0}},
      {{"org.never-asked", kExact}, {false, 0}},
  };
  for (const auto& [question, answer] : expected) {
    geoclue->ask(question.first, question.second);
  }
  pump([&] { return geoclue->answers.size() == expected.size(); });
  TEST_CHECK(geoclue->answers == expected);

  // Turned off and on in Settings, an app has the accuracy it had; one refused from the start gets the exact location.
  AppPermissions settings(bus);
  const auto set = [&](const std::string& app, bool allowed, bool works = true) {
    bool replied = false;
    const AppPermissions::Kind kind{.table = "location", .id = "location"};
    settings.load(kind, [&](AppPermissions::Grants grants) {
      const auto grant = std::ranges::find(grants, app, &AppPermissions::Grant::app);
      TEST_CHECK(grant != grants.end());
      settings.setAllowed(kind, *grant, allowed, [&](bool ok) {
        TEST_CHECK(ok == works);
        replied = true;
      });
    });
    pump([&] { return replied; });
    geoclue->answers.clear();
    geoclue->ask(app, kExact);
    pump([&] { return !geoclue->answers.empty(); });
    return geoclue->answers.at({app, kExact});
  };
  TEST_CHECK(set("org.weather", false) == Answer(false, 0));
  TEST_CHECK(set("org.weather", false) == Answer(false, 0));
  TEST_CHECK(set("org.weather", true) == Answer(true, kCity));
  TEST_CHECK((tables["location"]["org.weather"] == std::vector<std::string>{"CITY", "123"}));
  TEST_CHECK(set("org.refused", true) == Answer(true, kExact));

  // While the accuracy can't be kept or read back, the switch does nothing: no app gets more than it had.
  broken = true;
  TEST_CHECK(set("org.weather", false, false) == Answer(true, kCity));
  broken = false;
  TEST_CHECK(set("org.weather", false) == Answer(false, 0));
  broken = true;
  TEST_CHECK(set("org.weather", true, false) == Answer(false, 0));
  broken = false;
  TEST_CHECK(set("org.weather", true) == Answer(true, kCity));

  geoclue.reset();
  geoclue = std::make_unique<Geoclue>();
  pump([&] { return geoclue->agent != nullptr; });
}
