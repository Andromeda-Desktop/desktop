// What the shell shows of a phone ends with the phone's connection and with the daemon: calls, transfers, a ringing
// phone, and the notifications whose buttons would ask a daemon that no longer knows them.
#include "clipboard/clipboard_service.h"
#include "core/process/async_process_manager.h"
#include "dbus/link/link_service.h"
#include "dbus/link/quickshare_service.h"
#include "dbus/session_bus.h"
#include "notification/notification_manager.h"
#include "security/secret_store.h"
#include "security/storage_key_provider.h"
#include "tests/test_check.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace {

  const sdbus::ServiceName kName{"org.andromeda.Link1"};
  const sdbus::ObjectPath kPath{"/org/andromeda/Link1"};
  const sdbus::InterfaceName kInterface{"org.andromeda.Link1"};
  const sdbus::InterfaceName kQuickShare{"org.andromeda.Link1.QuickShare"};

  using Device = sdbus::Struct<std::string, std::string, bool>;
  using Status = sdbus::Struct<std::uint32_t, bool, std::string, std::int32_t>;
  using OfferedFile = sdbus::Struct<std::string, std::uint64_t>;
  using SharedFile = sdbus::Struct<std::string, std::int64_t>;
  using SharedText = sdbus::Struct<std::string, std::string>;

  // The bus side of andromeda-linkd: two paired phones, "a" and "b".
  struct Daemon {
    std::unique_ptr<sdbus::IConnection> bus = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> object = sdbus::createObject(*bus, kPath);
    std::map<std::string, bool> connected{{"a", true}, {"b", true}};
    std::map<std::string, Status> status{{"a", Status{50, false, "wifi", 3}}, {"b", Status{60, false, "wifi", 3}}};
    bool remoteControl = false; // "a" shows and drives this desktop's screen
    std::string remoteStopped;
    std::string shared; // the last "device kind text"

    Daemon() {
      object
          ->addVTable(
              sdbus::registerProperty("Devices").withGetter([this] {
                return std::vector<Device>{{"a", "Phone A", connected["a"]}, {"b", "Phone B", connected["b"]}};
              }),
              sdbus::registerProperty("DeviceStatus").withGetter([this] { return status; }),
              sdbus::registerProperty("DeviceInfo").withGetter([this] {
                return std::map<std::string, std::map<std::string, sdbus::Variant>>{
                    {"a", {{"remote_control", sdbus::Variant{remoteControl}}}}
                };
              }),
              sdbus::registerMethod("StopRemoteControl")
                  .implementedAs([this](const std::string& deviceId, const std::string& /*reason*/) {
                    remoteStopped = deviceId;
                  }),
              sdbus::registerMethod("Share").implementedAs(
                  [this](const std::string& deviceId, const std::string& kind, const std::string& text) {
                    shared = deviceId + " " + kind + " " + text;
                  }
              ),
              sdbus::registerSignal("Call")
                  .withParameters<std::string, std::string, std::string, std::string, std::string>(),
              sdbus::registerSignal("LinkApp").withParameters<std::string, std::string, std::string, std::string>(),
              sdbus::registerSignal("Received").withParameters<std::string, std::string, std::string>(),
              sdbus::registerSignal("TransferOffered")
                  .withParameters<std::string, std::string, std::vector<OfferedFile>>(),
              sdbus::registerSignal("TransferProgress").withParameters<std::string, std::uint64_t, std::uint64_t>(),
              sdbus::registerSignal("PhoneRinging").withParameters<std::string, bool>(),
              sdbus::registerSignal("Hotspot").withParameters<std::string, std::string>(),
              sdbus::registerSignal("HotspotRequested").withParameters<std::string, std::string>()
          )
          .forInterface(kInterface);
      object
          ->addVTable(
              sdbus::registerProperty("Visible").withGetter([] { return true; }),
              sdbus::registerSignal("Offer")
                  .withParameters<std::uint64_t, std::string, std::string, std::vector<SharedFile>,
                                  std::vector<std::string>>(),
              sdbus::registerSignal("Finished")
                  .withParameters<std::uint64_t, std::string, std::vector<std::string>, std::vector<SharedText>,
                                  std::string>()
          )
          .forInterface(kQuickShare);
      bus->requestName(kName);
    }

    template <typename... Args> void emit(const char* signal, const Args&... args) {
      object->emitSignal(signal).onInterface(kInterface).withArguments(args...);
    }
    void call(const std::string& deviceId, const std::string& state) {
      emit("Call", deviceId, state, std::string("+1 555 0100"), std::string("Ada"), std::string());
    }
    // A phone that misses a heartbeat is not connected but keeps its session, and with it its status.
    void setAnswering(const std::string& deviceId, bool on) {
      connected[deviceId] = on;
      object->emitPropertiesChangedSignal(kInterface, {sdbus::PropertyName{"Devices"}});
    }
    void setConnected(const std::string& deviceId, bool on) {
      if (on) {
        status.insert_or_assign(deviceId, Status{50, false, "wifi", 3});
      } else {
        status.erase(deviceId);
      }
      setAnswering(deviceId, on);
      object->emitPropertiesChangedSignal(kInterface, {sdbus::PropertyName{"DeviceStatus"}});
    }
    void setRemoteControl(bool on) {
      remoteControl = on;
      object->emitPropertiesChangedSignal(kInterface, {sdbus::PropertyName{"DeviceInfo"}});
    }
  };
  // An Android app, "Maps", that opens every address below https://maps.example/; running, it shows `shown`.
  class Maps {
  public:
    Maps() {
      std::string path = (std::filesystem::temp_directory_path() / "andromeda-link-maps-XXXXXX").string();
      TEST_CHECK(mkdtemp(path.data()) != nullptr);
      m_dir = path;
      std::filesystem::create_directories(m_dir / "data/applications");
      std::ofstream(m_dir / "data/applications/droiduin-org.maps.desktop")
          << "[Desktop Entry]\nType=Application\nName=Maps\nIcon=maps\nExec=droiduin run org.maps --view %u\n";
      std::ofstream(m_dir / "droiduin") << "#!/bin/sh\ncase \"$1 $2\" in\n'opens https://maps.example/'*) echo org.maps;;\n"
                                           "'link org.maps') cat '" << (m_dir / "shown").string() << "';;\nesac\n";
      std::filesystem::permissions(m_dir / "droiduin", std::filesystem::perms::owner_all);
      setenv("XDG_DATA_HOME", (m_dir / "data").c_str(), 1);
      setenv("PATH", (m_dir.string() + ":" + std::getenv("PATH")).c_str(), 1);
    }
    ~Maps() { std::filesystem::remove_all(m_dir); }
    Maps(const Maps&) = delete;
    Maps& operator=(const Maps&) = delete;
    void show(const std::string& url) const { std::ofstream(m_dir / "shown") << url << '\n'; }

  private:
    std::filesystem::path m_dir;
  };

} // namespace

int main() {
  const Maps maps;
  Daemon daemon;
  SessionBus bus;
  NotificationManager notifications;
  security::SecretStore secrets;
  security::StorageKeyProvider keys(secrets);
  ClipboardService clipboard(keys);
  LinkService link(bus, notifications, clipboard, {});
  QuickShareService quickShare(bus, notifications, clipboard);

  const auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      process::AsyncProcessManager::instance().pumpOnce(0ms);
      while (daemon.bus->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  const auto shown = [&] { return notifications.all().size(); };
  const auto isConnected = [&](std::size_t device) {
    return link.devices().size() == 2 && link.devices()[device].connected
        && link.status(link.devices()[device].id) != nullptr;
  };
  pump([&] { return link.available() && quickShare.available() && isConnected(0) && isConnected(1); });

  // A ringing call as a notification: another phone's end leaves it, its own phone's end closes it.
  daemon.call("a", "ringing");
  pump([&] { return link.activeCall().has_value() && shown() == 1; });
  daemon.setConnected("b", false);
  pump([&] { return !isConnected(1); });
  TEST_CHECK(link.activeCall().has_value() && shown() == 1);
  daemon.setAnswering("a", false);
  pump([&] { return !link.devices().front().connected; });
  TEST_CHECK(link.activeCall().has_value() && shown() == 1);
  daemon.setConnected("a", false);
  pump([&] { return link.status("a") == nullptr; });
  TEST_CHECK(!link.activeCall().has_value() && shown() == 0);
  daemon.setConnected("a", true);
  pump([&] { return isConnected(0); });
  TEST_CHECK(!link.activeCall().has_value());

  // An answered call in the island: the island hears that it ended.
  int activityChanges = 0;
  link.setActivityCallback([&] { ++activityChanges; });
  daemon.call("a", "active");
  pump([&] { return link.activeCall().has_value(); });
  activityChanges = 0;
  daemon.setConnected("a", false);
  pump([&] { return !link.activeCall().has_value(); });
  TEST_CHECK(activityChanges == 1);
  daemon.setConnected("a", true);
  pump([&] { return isConnected(0); });

  // DeviceInfo's remote_control lists the phone that shows this screen, and Stop reaches the daemon.
  TEST_CHECK(link.remoteControlDevices().empty());
  daemon.setRemoteControl(true);
  pump([&] { return !link.remoteControlDevices().empty(); });
  TEST_CHECK(link.remoteControlDevices() == (std::vector<std::pair<std::string, std::string>>{{"a", "Phone A"}}));
  link.stopRemoteControl("a");
  pump([&] { return daemon.remoteStopped == "a"; });
  daemon.setRemoteControl(false);
  pump([&] { return link.remoteControlDevices().empty(); });

  // A transfer in the island goes with the daemon.
  daemon.emit("TransferProgress", std::string("t0"), std::uint64_t{1}, std::uint64_t{4});
  pump([&] { return link.activeTransfer().has_value(); });
  activityChanges = 0;
  daemon.bus->releaseName(kName);
  pump([&] { return !link.available(); });
  TEST_CHECK(!link.activeTransfer().has_value() && activityChanges == 1);
  daemon.bus->requestName(kName);
  pump([&] { return link.available() && isConnected(0); });

  // So does everything shown as a notification that asks the daemon; a received text stays, its Copy works here.
  link.setActivityCallback({});
  daemon.call("a", "ringing");
  daemon.emit("TransferOffered", std::string("t1"), std::string("a"), std::vector<OfferedFile>{{"photo.jpg", 4}});
  daemon.emit("TransferProgress", std::string("t2"), std::uint64_t{1}, std::uint64_t{4});
  daemon.emit("PhoneRinging", std::string("a"), true);
  daemon.emit("Hotspot", std::string("a"), std::string("Phone A Wi-Fi"));
  daemon.emit("HotspotRequested", std::string("a"), std::string("Phone A Wi-Fi"));
  daemon.emit("Received", std::string("a"), std::string("text"), std::string("kept words"));
  pump([&] { return shown() == 6; });
  TEST_CHECK(link.phoneRinging("a") && link.activeTransfer().has_value());
  daemon.bus->releaseName(kName);
  pump([&] { return !link.available(); });
  TEST_CHECK(!link.activeCall().has_value() && !link.activeTransfer().has_value() && !link.phoneRinging("a"));
  TEST_CHECK(shown() == 1 && notifications.all().front().body == "kept words");
  notifications.close(notifications.all().front().id);
  daemon.bus->requestName(kName);
  pump([&] { return link.available() && quickShare.available(); });

  // A Quick Share offer whose sender leaves takes its Accept button along; the other offer keeps its own.
  const auto offer = [&](std::uint64_t id, const std::string& sender) {
    daemon.object->emitSignal("Offer").onInterface(kQuickShare).withArguments(
        id, sender, std::string("1234"), std::vector<SharedFile>{{"photo.jpg", 4}}, std::vector<std::string>{}
    );
  };
  offer(7, "First");
  pump([&] { return shown() == 1; });
  const std::uint32_t first = notifications.all().front().id;
  offer(8, "Second");
  pump([&] { return shown() == 2; });
  daemon.object->emitSignal("Finished").onInterface(kQuickShare).withArguments(
      std::uint64_t{7}, std::string("cancelled"), std::vector<std::string>{}, std::vector<SharedText>{}, std::string()
  );
  pump([&] { return shown() == 1; });
  TEST_CHECK(notifications.all().front().id != first);
  notifications.close(notifications.all().front().id);

  // A link from the phone goes on in the Android app that opens it; any other link is the browser's.
  const auto hasAction = [&](const std::string& key) { return std::ranges::contains(notifications.all().front().actions, key); };
  daemon.emit("Received", std::string("a"), std::string("link"), std::string("https://maps.example/place/1"));
  pump([&] { return shown() == 1; });
  TEST_CHECK(hasAction("continue") && hasAction("browser") && !hasAction("open"));
  TEST_CHECK(notifications.all().front().body == "https://maps.example/place/1");
  notifications.close(notifications.all().front().id);
  daemon.emit("Received", std::string("a"), std::string("link"), std::string("https://news.example/1"));
  pump([&] { return shown() == 1; });
  TEST_CHECK(hasAction("open") && !hasAction("continue"));
  notifications.close(notifications.all().front().id);
  daemon.emit("LinkApp", std::string("a"), std::string("https://news.example/2"), std::string("org.news"), std::string("News"));
  daemon.emit("Received", std::string("a"), std::string("link"), std::string("https://news.example/2"));
  pump([&] { return shown() == 1; });
  TEST_CHECK(hasAction("get") && hasAction("browser") && !hasAction("open"));
  notifications.close(notifications.all().front().id);

  // What a running app shows goes to the phone as a link. An app that gives none, or no web address, sends nothing.
  maps.show("https://maps.example/place/2");
  link.continueOnPhone("a", "org.maps", "Maps");
  pump([&] { return !daemon.shared.empty(); });
  TEST_CHECK(daemon.shared == "a link https://maps.example/place/2" && shown() == 0);
  daemon.shared.clear();
  maps.show("file:///etc/passwd");
  link.continueOnPhone("a", "org.maps", "Maps");
  pump([&] { return shown() == 1; });
  TEST_CHECK(daemon.shared.empty());
  return 0;
}
