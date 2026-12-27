#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/service_notice.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

  using Props = std::map<std::string, sdbus::Variant>;

  struct MockDevice {
    std::string path;
    std::string icon;
    std::atomic<bool> connected = false;
    std::atomic<bool> classicConnected = false;
    std::unique_ptr<sdbus::IObject> object;
  };

  void emitConnected(MockDevice& dev, const char* interface, bool connected) {
    dev.object->emitSignal("PropertiesChanged")
        .onInterface("org.freedesktop.DBus.Properties")
        .withArguments(std::string{interface}, Props{{"Connected", sdbus::Variant{connected}}}, std::vector<std::string>{});
  }

} // namespace

int main() {
  auto connection = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.bluez"});
  auto root = sdbus::createObject(*connection, sdbus::ObjectPath{"/"});
  root->addObjectManager();
  auto adapter = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/bluez/hci0"});
  adapter->addVTable(sdbus::registerProperty("Powered").withGetter([] { return true; })).forInterface("org.bluez.Adapter1");

  MockDevice phone{.path = "/org/bluez/hci0/dev_phone", .icon = "phone"};
  MockDevice headset{.path = "/org/bluez/hci0/dev_headset", .icon = "audio-headset"};
  for (MockDevice* dev : {&phone, &headset}) {
    dev->object = sdbus::createObject(*connection, sdbus::ObjectPath{dev->path});
    const std::string icon = dev->icon;
    dev->object
        ->addVTable(
            sdbus::registerProperty("Address").withGetter([icon] { return icon; }),
            sdbus::registerProperty("Alias").withGetter([icon] { return icon; }),
            sdbus::registerProperty("Icon").withGetter([icon] { return icon; }),
            sdbus::registerProperty("Paired").withGetter([] { return true; }),
            sdbus::registerProperty("Trusted").withGetter([] { return false; }),
            sdbus::registerProperty("Connected").withGetter([dev] { return dev->connected.load(); })
        )
        .forInterface("org.bluez.Device1");
  }
  phone.object
      ->addVTable(sdbus::registerProperty("Connected").withGetter([&phone] { return phone.classicConnected.load(); }))
      .forInterface("org.bluez.Bearer.BREDR1");
  connection->enterEventLoopAsync();

  std::mutex noticeMutex;
  std::vector<std::string> notices;
  service_notice::setSink([&](service_notice::Level, std::string, std::string title, std::string, NoticeTarget) {
    const std::scoped_lock lock(noticeMutex);
    notices.push_back(std::move(title));
  });
  auto noticeCount = [&] {
    const std::scoped_lock lock(noticeMutex);
    return notices.size();
  };
  auto lastNotice = [&] {
    const std::scoped_lock lock(noticeMutex);
    return notices.empty() ? std::string{} : notices.back();
  };

  SystemBus bus;
  BluetoothService service(bus, nullptr);
  auto settle = [&](const std::function<bool()>& ready) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      std::this_thread::sleep_for(1ms);
    }
    return ready();
  };
  auto deviceConnected = [&](const std::string& path, bool connected) {
    return [&service, path, connected] {
      for (const auto& dev : service.devices()) {
        if (dev.path == path) {
          return dev.connected == connected;
        }
      }
      return false;
    };
  };
  TEST_CHECK(settle([&] { return service.hasStateSnapshot() && service.devices().size() == 2; }));

  // An app's LE link to the phone (Link's standby, a watch companion) is not a connection the user made.
  phone.connected = true;
  emitConnected(phone, "org.bluez.Device1", true);
  TEST_CHECK(settle(deviceConnected(phone.path, true)));
  TEST_CHECK(noticeCount() == 0);

  phone.classicConnected = true;
  emitConnected(phone, "org.bluez.Bearer.BREDR1", true);
  TEST_CHECK(settle([&] { return noticeCount() == 1; }));
  TEST_CHECK(!lastNotice().contains("disconnected"));

  // The classic link ends while the LE link stays: the phone is gone for calls and audio.
  phone.classicConnected = false;
  emitConnected(phone, "org.bluez.Bearer.BREDR1", false);
  TEST_CHECK(settle([&] { return noticeCount() == 2; }));
  TEST_CHECK(lastNotice().contains("disconnected"));

  phone.connected = false;
  emitConnected(phone, "org.bluez.Device1", false);
  TEST_CHECK(settle(deviceConnected(phone.path, false)));
  TEST_CHECK(noticeCount() == 2);

  headset.connected = true;
  emitConnected(headset, "org.bluez.Device1", true);
  TEST_CHECK(settle([&] { return noticeCount() == 3; }));

  service_notice::setSink(nullptr);
  connection->leaveEventLoop();
}
