#include "auth/fingerprint_hold.h"

#include "auth/pam_fingerprint.h"
#include "core/log.h"

#include <chrono>
#include <sdbus-c++/sdbus-c++.h>
#include <thread>
#include <utility>

namespace {

  constexpr Logger kLog("pam-fingerprint");

  const sdbus::ServiceName kFprintBusName{"net.reactivated.Fprint"};
  constexpr auto kDeviceInterface = "net.reactivated.Fprint.Device";
  constexpr auto kCallTimeout = std::chrono::seconds(3);
  // The lock screen's own release of the reader is still on its way when the helper starts.
  constexpr auto kClaimPatience = std::chrono::milliseconds(1500);
  constexpr auto kClaimRetry = std::chrono::milliseconds(50);

  [[nodiscard]] bool hasPrints(sdbus::IProxy& device) {
    try {
      std::vector<std::string> fingers;
      device.callMethod("ListEnrolledFingers")
          .onInterface(kDeviceInterface)
          .withTimeout(kCallTimeout)
          .withArguments(std::string{})
          .storeResultsTo(fingers);
      return !fingers.empty();
    } catch (const sdbus::Error&) {
      return false; // NoEnrolledPrints
    }
  }

  [[nodiscard]] bool claim(sdbus::IProxy& device) {
    const auto deadline = std::chrono::steady_clock::now() + kClaimPatience;
    for (;;) {
      try {
        device.callMethod("Claim").onInterface(kDeviceInterface).withTimeout(kCallTimeout).withArguments(std::string{});
        return true;
      } catch (const sdbus::Error& e) {
        const bool inUse = e.getName() == sdbus::Error::Name{"net.reactivated.Fprint.Error.AlreadyInUse"};
        if (!inUse || std::chrono::steady_clock::now() >= deadline) {
          kLog.info("cannot hold the fingerprint reader: {}", e.what());
          return false;
        }
      }
      std::this_thread::sleep_for(kClaimRetry);
    }
  }

} // namespace

FingerprintHold::FingerprintHold(const std::string& service) {
  if (!pam_fingerprint::optionalIn({"/etc/pam.d", "/usr/lib/pam.d"}, service)) {
    return;
  }
  try {
    m_bus = sdbus::createSystemBusConnection();
    const auto manager =
        sdbus::createProxy(*m_bus, kFprintBusName, sdbus::ObjectPath{"/net/reactivated/Fprint/Manager"});
    std::vector<sdbus::ObjectPath> devices;
    manager->callMethod("GetDevices")
        .onInterface("net.reactivated.Fprint.Manager")
        .withTimeout(kCallTimeout)
        .storeResultsTo(devices);
    for (const auto& path : devices) {
      auto device = sdbus::createProxy(*m_bus, kFprintBusName, path);
      if (hasPrints(*device) && claim(*device)) {
        m_claimed.push_back(std::move(device));
      }
    }
  } catch (const sdbus::Error& e) {
    kLog.info("no fingerprint reader to hold: {}", e.what());
  }
}

FingerprintHold::~FingerprintHold() {
  for (const auto& device : m_claimed) {
    try {
      device->callMethod("Release").onInterface(kDeviceInterface).withTimeout(kCallTimeout);
    } catch (const sdbus::Error& e) {
      kLog.debug("could not release the fingerprint reader: {}", e.what());
    }
  }
}
