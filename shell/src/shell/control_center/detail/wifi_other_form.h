#pragma once

#include "dbus/network/inetwork_service.h"

#include <cstddef>
#include <string_view>

namespace control_center {

  // A WPA passphrase is 8 to 63 bytes and an SSID at most 32; every backend refuses anything outside that.
  inline constexpr std::size_t kMinWifiPassphraseBytes = 8;
  inline constexpr std::size_t kMaxWifiPassphraseBytes = 63;
  inline constexpr std::size_t kMaxSsidBytes = 32;

  [[nodiscard]] constexpr bool hiddenJoinEnabled(
      std::string_view ssid, INetworkService::HiddenSecurity security, std::string_view psk
  ) noexcept {
    if (ssid.empty() || ssid.size() > kMaxSsidBytes) {
      return false;
    }
    return security == INetworkService::HiddenSecurity::Open
        || (psk.size() >= kMinWifiPassphraseBytes && psk.size() <= kMaxWifiPassphraseBytes);
  }

} // namespace control_center
