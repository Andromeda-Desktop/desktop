#include "dbus/andromeda/software_update_service.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <print>
#include <sdbus-c++/sdbus-c++.h>
#include <source_location>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace {

  using Words = std::vector<std::string>;
  using Row = std::map<std::string, sdbus::Variant>;
  using UpdateRow = sdbus::Struct<std::string, std::string, std::string, std::string, std::uint64_t>;
  using Job = sdbus::Struct<std::uint32_t, std::string, std::string, std::string, std::uint64_t, std::uint64_t, std::string,
                            std::string, std::string>;

  const std::string kStore = "org.andromeda.Store1";

  // The store and the update services on one bus. An update ends when the test says so.
  struct Fake {
    std::map<std::string, Words> wants{{"org.gimp.GIMP", {}}, {"org.kde.krita", {"files:host"}}, {"org.videolan.VLC", {}}};
    std::uint32_t shared = 1;
    bool offline = false;
    std::vector<std::pair<std::string, Words>> asked;
    std::vector<Job> jobs;
    std::unique_ptr<sdbus::IConnection> bus = sdbus::createSessionBusConnection(sdbus::ServiceName{kStore});
    std::unique_ptr<sdbus::IObject> store = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/andromeda/Store1"});
    std::unique_ptr<sdbus::IObject> update = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/andromeda/Update1"});
    std::unique_ptr<sdbus::IObject> helper = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/andromeda/UpdateHelper1"});

    Fake() {
      bus->requestName(sdbus::ServiceName{"org.andromeda.Update1"});
      bus->requestName(sdbus::ServiceName{"org.andromeda.UpdateHelper1"});
      store->addVTable(
          sdbus::registerMethod("Updates").implementedAs([this] {
            if (offline) {
              throw sdbus::Error(sdbus::Error::Name{kStore + ".Error.Failed"}, "network: no source answers");
            }
            std::vector<Row> rows;
            for (const auto& [id, words] : wants) {
              rows.push_back({{"id", sdbus::Variant(id)}, {"name", sdbus::Variant("The " + id)},
                              {"wants", sdbus::Variant(words)}, {"kept", sdbus::Variant(id == "org.videolan.VLC")}});
            }
            return std::tuple<std::vector<Row>, std::uint32_t, std::uint64_t>(rows, shared, 1000);
          }),
          sdbus::registerMethod("Update").implementedAs([this](const std::string& id, const Words& accepted) {
            return start("update", id, accepted);
          }),
          sdbus::registerMethod("UpdateShared").implementedAs([this] { return start("shared", "", {}); }),
          sdbus::registerProperty("Jobs").withGetter([this] { return jobs; })
      ).forInterface(kStore);
      update->addVTable(
          sdbus::registerMethod("Check").implementedAs([] {}),
          sdbus::registerProperty("Updates").withGetter([this] {
            std::vector<UpdateRow> rows;
            for (const auto& [id, words] : wants) {
              rows.emplace_back("apps", id, "", "2", 1000);
            }
            return rows;
          }),
          sdbus::registerProperty("News").withGetter([] {
            return std::vector<sdbus::Struct<std::string, std::string, std::int64_t>>{};
          }),
          sdbus::registerProperty("NewsBlocksSystem").withGetter([] { return false; }),
          sdbus::registerProperty("LastCheck").withGetter([] { return std::int64_t{1}; }),
          sdbus::registerProperty("Checking").withGetter([] { return false; })
      ).forInterface("org.andromeda.Update1");
      helper->addVTable(sdbus::registerMethod("Upgrade").implementedAs([](bool) {})).forInterface("org.andromeda.UpdateHelper1");
    }

    std::uint32_t start(const std::string& kind, const std::string& id, const Words& accepted) {
      asked.emplace_back(id, accepted);
      const auto number = static_cast<std::uint32_t>(jobs.size() + 1);
      jobs.emplace_back(number, kind, id, "running", 1, 2, "", "", "flathub");
      changed();
      return number;
    }

    void end(const std::string& id, const std::string& reason) {
      for (Job& job : jobs) {
        if (job.get<2>() == id && job.get<3>() == "running") {
          job.get<3>() = reason.empty() ? "done" : "failed";
          job.get<6>() = reason;
          if (reason.empty()) {
            wants.erase(id);
          }
        }
      }
      changed();
    }

    void changed() {
      store->emitPropertiesChangedSignal(sdbus::InterfaceName{kStore}, {sdbus::PropertyName{"Jobs"}});
    }
  };

} // namespace

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);
  Fake fake;
  SystemBus bus;
  SessionBus user;
  const auto pump = [&](auto ready, std::source_location from = std::source_location::current()) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      user.processPendingEvents();
      while (fake.bus->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    if (!ready()) {
      std::println(stderr, "line {}: it did not happen", from.line());
      std::exit(1);
    }
  };
  SoftwareUpdateService updates(user, &bus);
  updates.refresh();
  pump([&] { return updates.updates().size() == 3; });

  // Update Now brings what wants nothing new, and what apps share. The one that wants more waits, the kept one stays.
  updates.upgrade();
  TEST_CHECK(updates.appsUpdating());
  pump([&] { return fake.asked.size() == 2; });
  TEST_CHECK(fake.asked[0] == std::pair(std::string("org.gimp.GIMP"), Words{}) && fake.asked[1].first.empty());
  TEST_CHECK(updates.appsAsking().size() == 1 && updates.appsAsking()[0].name == "The org.kde.krita");
  TEST_CHECK(updates.appsAsking()[0].wants == Words{"files:host"} && !updates.appsAsking()[0].allowed);
  fake.end("org.gimp.GIMP", "");
  fake.shared = 0;
  pump([&, turns = 0]() mutable { return ++turns > 50; });
  TEST_CHECK(updates.appsUpdating()); // what apps share is still on its way
  fake.end("", "");
  pump([&] { return !updates.appsUpdating() && updates.updates().size() == 2; });
  TEST_CHECK(updates.appsFailure().name.empty() && updates.appsAsking().size() == 1);

  // The yes covers what was shown. A version that wants more by now fails in the store, and the page asks again.
  updates.allowApp("org.kde.krita");
  TEST_CHECK(updates.appsAsking()[0].allowed);
  pump([&] { return fake.asked.size() == 3; });
  TEST_CHECK(fake.asked[2] == std::pair(std::string("org.kde.krita"), Words{"files:host"}));
  fake.wants["org.kde.krita"] = {"files:host", "network"};
  fake.end("org.kde.krita", "permissions");
  pump([&] { return updates.appsAsking().size() == 1 && updates.appsAsking()[0].wants.size() == 2; });
  TEST_CHECK(!updates.appsAsking()[0].allowed && fake.asked.size() == 3);
  pump([&] { return !updates.appsUpdating(); });

  // Any other failure leaves the question.
  updates.allowApp("org.kde.krita");
  pump([&] { return fake.asked.size() == 4; });
  fake.end("org.kde.krita", "space");
  pump([&] { return updates.appsFailure().name == "space"; });
  TEST_CHECK(updates.appsAsking().size() == 1 && !updates.appsAsking()[0].allowed);
  updates.allowApp("org.kde.krita");
  pump([&] { return fake.asked.size() == 5; });
  fake.end("org.kde.krita", "");
  pump([&] { return updates.appsAsking().empty() && updates.updates().size() == 1; });
  TEST_CHECK(updates.appsFailure().name.empty());

  // Without the store's answer nothing is updated: it alone knows what wants more.
  fake.offline = true;
  updates.upgrade();
  pump([&] { return updates.appsFailure().name == "network"; });
  TEST_CHECK(!updates.appsUpdating() && fake.asked.size() == 5);
}
