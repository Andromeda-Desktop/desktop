#include "core/deferred_call.h"
#include "dbus/network/iwd_service.h"
#include "dbus/network/wpa_supplicant_service.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);
  const sdbus::ServiceName iwdName{"net.connman.iwd"};
  const sdbus::ServiceName wpaName{"fi.w1.wpa_supplicant1"};
  const auto denied = sdbus::Error{sdbus::Error::Name{"org.freedesktop.DBus.Error.AccessDenied"}, "simulated refusal"};

  auto fake = sdbus::createSessionBusConnection();
  fake->requestName(iwdName);
  fake->requestName(wpaName);
  auto iwdRoot = sdbus::createObject(*fake, sdbus::ObjectPath{"/"});
  iwdRoot->addObjectManager();
  auto iwdDevice = sdbus::createObject(*fake, sdbus::ObjectPath{"/net/connman/iwd/0/0"});
  bool powered = true;
  bool refuseIwd = true;
  iwdDevice->addVTable(
      sdbus::registerProperty("Name").withGetter([] { return std::string{"fixture0"}; }),
      sdbus::registerProperty("Powered").withGetter([&] { return powered; }).withSetter([&](bool on) {
        if (refuseIwd) {
          throw denied;
        }
        powered = on;
      })
  ).forInterface("net.connman.iwd.Device");

  const sdbus::ObjectPath wpaDevicePath{"/fi/w1/wpa_supplicant1/Interfaces/0"};
  auto wpaRoot = sdbus::createObject(*fake, sdbus::ObjectPath{"/fi/w1/wpa_supplicant1"});
  wpaRoot->addVTable(
      sdbus::registerProperty("Interfaces").withGetter([&] { return std::vector{wpaDevicePath}; })
  ).forInterface("fi.w1.wpa_supplicant1");
  auto wpaDevice = sdbus::createObject(*fake, wpaDevicePath);
  std::vector<sdbus::Result<>> held;
  wpaDevice->addVTable(
      sdbus::registerProperty("Ifname").withGetter([] { return std::string{"fixture0"}; }),
      sdbus::registerMethod("Disconnect").implementedAs([&](sdbus::Result<>&& reply) {
        held.push_back(std::move(reply));
      }),
      sdbus::registerMethod("Reconnect").implementedAs([&](sdbus::Result<>&& reply) {
        held.push_back(std::move(reply));
      })
  ).forInterface("fi.w1.wpa_supplicant1.Interface");

  SystemBus bus;
  auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      DeferredCall::drainWakeFd();
      for (const auto& fn : DeferredCall::takePending()) {
        fn();
      }
      bus.processPendingEvents();
      while (fake->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  // Force the fallback, without querying or writing the host's rfkill devices.
  const auto noRadioSwitch = [](const std::vector<std::string>&, bool) { return false; };
  bool iwdRadioChanged = false;
  IwdService iwd(bus, [&](const std::vector<std::string>&, bool) { return iwdRadioChanged; });
  WpaSupplicantService wpa(bus, noRadioSwitch);
  pump([&] { return iwd.state().wirelessEnabled && wpa.state().wirelessEnabled; });

  std::vector<bool> iwdResults;
  std::vector<bool> wpaResults;
  const auto iwdDone = [&](bool ok) { iwdResults.push_back(ok); };
  const auto wpaDone = [&](bool ok) { wpaResults.push_back(ok); };
  iwd.setWirelessEnabled(false, iwdDone);
  TEST_CHECK(iwdResults.empty() && iwd.state().wirelessEnabled);
  pump([&] { return iwdResults.size() == 1; });
  TEST_CHECK(!iwdResults.front() && iwd.state().wirelessEnabled && powered);
  // The existing rfkill path succeeded, but iwd still rejected the change to its Powered state.
  iwdRadioChanged = true;
  iwd.setWirelessEnabled(false, iwdDone);
  pump([&] { return iwdResults.size() == 2; });
  TEST_CHECK(!iwdResults.back() && iwd.state().wirelessEnabled && powered);
  refuseIwd = false;
  iwd.setWirelessEnabled(false, iwdDone);
  TEST_CHECK(iwdResults.size() == 2);
  pump([&] { return iwdResults.size() == 3 && !iwd.state().wirelessEnabled; });
  TEST_CHECK(iwdResults.back() && !powered);

  wpa.setWirelessEnabled(false, wpaDone);
  pump([&] { return held.size() == 1; });
  TEST_CHECK(wpaResults.empty() && wpa.state().wirelessEnabled);
  held[0].returnError(denied);
  pump([&] { return wpaResults.size() == 1; });
  TEST_CHECK(!wpaResults.back() && wpa.state().wirelessEnabled);
  wpa.setWirelessEnabled(false, wpaDone);
  pump([&] { return held.size() == 2; });
  held[1].returnResults();
  pump([&] { return wpaResults.size() == 2; });
  TEST_CHECK(wpaResults.back() && !wpa.state().wirelessEnabled);

  // A late success from the earlier request must never overwrite the newer successful state.
  wpa.setWirelessEnabled(false, wpaDone);
  wpa.setWirelessEnabled(true, wpaDone);
  pump([&] { return held.size() == 4; });
  held[3].returnResults();
  pump([&] { return wpaResults.size() == 3; });
  TEST_CHECK(wpa.state().wirelessEnabled);
  held[2].returnResults();
  pump([&] { return wpaResults.size() == 4; });
  TEST_CHECK(wpa.state().wirelessEnabled);

  wpa.setWirelessEnabled(false, wpaDone);
  pump([&] { return held.size() == 5; });
  fake->releaseName(wpaName);
  pump([&] { return wpaResults.size() == 5; });
  TEST_CHECK(!wpaResults.back());
  DeferredCall::drainWakeFd();
  for (const auto& fn : DeferredCall::takePending()) {
    fn();
  }
}
