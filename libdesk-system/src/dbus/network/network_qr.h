#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace network_qr {

  // How a saved Wi-Fi network authenticates, as far as a share code can say it. Open also covers OWE (Android writes
  // both as nopass). Unsupported: a network no code can carry (802.1X, WEP).
  enum class Security : std::uint8_t { Wpa, Sae, Open, Unsupported };

  // The Wi-Fi join code that Android and iOS cameras read (ZXing "WIFI:" format; WPA3 is `T:SAE`, as Android's
  // WifiQrCode writes it). Empty for Unsupported.
  [[nodiscard]] std::string wifiPayload(std::string_view ssid, Security security, std::string_view psk, bool hidden);

} // namespace network_qr
