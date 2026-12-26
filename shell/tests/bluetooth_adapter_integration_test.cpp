// Two Bluetooth adapters, a built-in one and a dongle: the one that is left takes over when the used one goes.
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

int main() {
  auto connection = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.bluez"});
  auto root = sdbus::createObject(*connection, sdbus::ObjectPath{"/"});
  root->addObjectManager();
  const auto addAdapter = [&](const std::string& path, const std::string& alias) {
    auto adapter = sdbus::createObject(*connection, sdbus::ObjectPath{path});
    adapter
        ->addVTable(
            sdbus::registerProperty("Powered").withGetter([] { return true; }),
            sdbus::registerProperty("Alias").withGetter([alias] { return alias; })
        )
        .forInterface("org.bluez.Adapter1");
    return adapter;
  };
  std::vector<std::unique_ptr<sdbus::IObject>> adapters;
  adapters.push_back(addAdapter("/org/bluez/hci0", "adapter 0"));
  adapters.push_back(addAdapter("/org/bluez/hci1", "adapter 1"));

  SystemBus bus;
  BluetoothService service(bus, nullptr);
  const auto pump = [&](const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      while (connection->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  pump([&] { return service.hasStateSnapshot() && service.state().adapterPresent; });

  // BlueZ lists its objects in no order, so ask which one is used.
  const std::string used = service.state().adapterName;
  const std::size_t index = used == "adapter 0" ? 0 : 1;
  const std::string left = index == 0 ? "adapter 1" : "adapter 0";
  adapters[index]->emitInterfacesRemovedSignal({sdbus::InterfaceName{"org.bluez.Adapter1"}});
  adapters[index].reset();
  pump([&] { return service.state().adapterPresent && service.state().adapterName == left; });
  TEST_CHECK(service.state().powered);

  // With the last one gone there is none.
  adapters[1 - index]->emitInterfacesRemovedSignal({sdbus::InterfaceName{"org.bluez.Adapter1"}});
  adapters[1 - index].reset();
  pump([&] { return !service.state().adapterPresent; });
}
