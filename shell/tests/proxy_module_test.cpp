// The proxy module against a fake relay on a private bus: the address that started apps get, when another program's
// proxy is there, what the notice of a failing proxy says, and what a stop leaves.
#include "app/modules/proxy_module.h"
#include "config/config_service.h"
#include "core/process/process.h"
#include "dbus/network/network_types.h"
#include "dbus/session_bus.h"
#include "i18n/i18n_service.h"
#include "notification/notification_manager.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <functional>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

  using VariantMap = std::map<std::string, sdbus::Variant>;

  struct FakeRelay {
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> object =
        sdbus::createObject(*connection, sdbus::ObjectPath{"/org/andromeda/Proxy1"});
    std::vector<VariantMap> proxies;
    std::string address;
    std::string foreign;
    std::string foreignGnome;

    FakeRelay() {
      object
          ->addVTable(
              sdbus::registerProperty("Proxies").withGetter([this] { return proxies; }),
              sdbus::registerProperty("ListProblem").withGetter([] { return std::string(); }),
              sdbus::registerProperty("Address").withGetter([this] { return address; }),
              sdbus::registerProperty("ForeignProxy").withGetter([this] { return foreign; }),
              sdbus::registerProperty("ForeignGnomeProxy").withGetter([this] { return foreignGnome; })
          )
          .forInterface("org.andromeda.Proxy1");
      connection->requestName(sdbus::ServiceName{"org.andromeda.Proxy1"});
    }

    void changed(const char* property) {
      object->emitPropertiesChangedSignal(
          sdbus::InterfaceName{"org.andromeda.Proxy1"}, {sdbus::PropertyName{property}}
      );
    }

    void office(const std::string& state, const std::string& reason) {
      proxies = {{
          {"id", sdbus::Variant(std::string("a"))},
          {"name", sdbus::Variant(std::string("Office"))},
          {"state", sdbus::Variant(state)},
          {"reason", sdbus::Variant(reason)},
      }};
      changed("Proxies");
    }
  };

} // namespace

int main() {
  i18n::Service::instance().init("en");
  SessionBus bus;
  FakeRelay relay;
  relay.address = "http://127.0.0.1:4000";
  NotificationManager notifications;
  int changes = 0;
  ProxyModule module(bus, notifications, {.changed = [&changes] { ++changes; }});

  const auto until = [&](const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      while (relay.connection->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  const auto list = [&module]() -> const ProxyList* {
    const ProxyService* service = module.service();
    return service != nullptr && service->list().has_value() ? &*service->list() : nullptr;
  };

  TEST_CHECK(module.service() == nullptr);
  module.start(Config{});
  module.setNetwork({.connected = true, .interfaceName = "wlan0"});
  until([&] { return process::relayProxy() == relay.address; });
  TEST_CHECK(changes > 0);

  // A proxy that another program set in the environment: nothing is added to what starts.
  relay.foreign = "http://other:1";
  relay.changed("ForeignProxy");
  until([&] { return process::relayProxy().empty(); });
  // One in GNOME's setting only leaves the variables.
  relay.foreign.clear();
  relay.foreignGnome = "gnome.other:3128";
  relay.changed("ForeignProxy");
  relay.changed("ForeignGnomeProxy");
  until([&] {
    return process::relayProxy() == relay.address
        && list() != nullptr
        && list()->foreignGnomeProxy == relay.foreignGnome;
  });

  relay.office("failing", "no-answer");
  until([&] { return notifications.all().size() == 1; });
  TEST_CHECK(notifications.all().back().summary == "Office does not answer");
  TEST_CHECK(notifications.all().back().body.empty());
  TEST_CHECK(notifications.all().back().actions == (std::vector<std::string>{"open", "Open Settings"}));

  relay.office("in-use", "");
  until([&] { return list() != nullptr && list()->proxies.front().state == ProxyState::InUse; });
  relay.office("failing", "wrong-password");
  until([&] { return notifications.all().size() == 2; });
  TEST_CHECK(notifications.all().back().summary == "The proxy Office is not working");
  TEST_CHECK(notifications.all().back().body == "The name or password is wrong");

  module.stop();
  TEST_CHECK(module.service() == nullptr && process::relayProxy().empty());
  return EXIT_SUCCESS;
}
