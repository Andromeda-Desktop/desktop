#pragma once

// What the Control Center and Settings both say about the connected Wi-Fi network: its share code and its figures.

#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_qr.h"
#include "dbus/network/network_types.h"
#include "i18n/i18n.h"
#include "notification/notification.h"
#include "tokens/share_qr.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/qr_image.h"

#include <array>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wifi_share {

  [[nodiscard]] inline bool wirelessConnected(const NetworkState& state) {
    return state.kind == NetworkConnectivity::Wireless && state.connected && !state.ssid.empty();
  }

  [[nodiscard]] inline const AccessPointInfo* activeAccessPoint(const INetworkService& network) {
    const std::string& ssid = network.state().ssid;
    for (const AccessPointInfo& ap : network.accessPoints()) {
      if (ap.active && (ssid.empty() || ap.ssid == ssid)) {
        return &ap;
      }
    }
    return nullptr;
  }

  // A code can carry an open or a personal network; an enterprise one has no key to share.
  [[nodiscard]] inline bool canShare(const INetworkService* network) {
    if (network == nullptr || !network->available() || !wirelessConnected(network->state())) {
      return false;
    }
    const AccessPointInfo* active = activeAccessPoint(*network);
    return active == nullptr || !active->isEnterprise();
  }

  // What the saved profile of `ssid` holds, once it was read.
  struct Secret {
    std::string ssid;
    bool ready = false;
    std::optional<std::string> psk;
    network_qr::Security security = network_qr::Security::Wpa;
    bool hidden = false;
  };

  struct Code {
    enum class Kind : std::uint8_t { NotConnected, Reading, Unsupported, Open, Saved, Typing };
    Kind kind = Kind::NotConnected;
    std::string ssid;
    std::string psk;     // Saved: the saved password; Typing: the typed one
    std::string payload; // empty: no code to show
  };

  // `typed` is the password the person entered for a network whose profile does not give it.
  [[nodiscard]] inline Code code(const INetworkService* network, const Secret& secret, const std::string& typed) {
    using Kind = Code::Kind;
    Code result;
    if (network == nullptr || !network->available() || !wirelessConnected(network->state())) {
      return result;
    }
    result.ssid = network->state().ssid;
    const AccessPointInfo* active = activeAccessPoint(*network);
    if (active != nullptr && active->isEnterprise()) {
      result.kind = Kind::Unsupported;
      return result;
    }
    const bool sae = active != nullptr && active->keyManagement == network_manager_security::KeyManagement::Sae;
    const bool openAccessPoint =
        active != nullptr && (!active->secured || active->keyManagement == network_manager_security::KeyManagement::Owe);
    network_qr::Security security = openAccessPoint ? network_qr::Security::Open : secret.security;
    const bool profileRead = secret.ready && secret.ssid == result.ssid;
    const bool hidden = profileRead && secret.hidden;
    if (!openAccessPoint && !profileRead) {
      result.kind = Kind::Reading;
      return result;
    }
    if (security == network_qr::Security::Unsupported) {
      result.kind = Kind::Unsupported;
      return result;
    }
    if (security == network_qr::Security::Open) {
      result.kind = Kind::Open;
      result.payload = network_qr::wifiPayload(result.ssid, security, {}, hidden);
      return result;
    }
    if (sae) {
      security = network_qr::Security::Sae;
    }
    result.kind = secret.psk.has_value() ? Kind::Saved : Kind::Typing;
    result.psk = secret.psk.has_value() ? *secret.psk : typed;
    if (!result.psk.empty()) {
      result.payload = network_qr::wifiPayload(result.ssid, security, result.psk, hidden);
    }
    return result;
  }

  [[nodiscard]] inline std::shared_ptr<const NotificationImageData> qrPixels(const qr_image::Image& image) {
    auto data = std::make_shared<NotificationImageData>();
    data->width = image.side;
    data->height = image.side;
    data->rowStride = image.side * 4;
    data->bitsPerSample = 8;
    data->channels = 4;
    data->data = image.rgba;
    return data;
  }

  // The white card a join code sits on.
  [[nodiscard]] inline std::unique_ptr<Flex> paperCard(FlexDirection direction, float padding, float scale) {
    auto card = std::make_unique<Flex>();
    card->setDirection(direction);
    card->setAlign(FlexAlign::Center);
    card->setPadding(padding * scale);
    card->setRadius(Style::scaledRadius(Tokens::componentShareQrRadius, scale));
    card->setFill(fixedColorSpec(rgbHex(qr_image::kPaperRgb)));
    return card;
  }

  // `side` is the code's drawn size before the content scale.
  [[nodiscard]] inline std::unique_ptr<Image> qrImage(Image*& out, float side, float scale) {
    auto image = std::make_unique<Image>();
    image->setFit(ImageFit::Contain);
    image->setSize(side * scale, side * scale);
    out = image.get();
    return image;
  }

  [[nodiscard]] inline std::string securityLabel(const std::string& security) {
    static constexpr std::array<std::pair<std::string_view, const char*>, 10> kLabels{{
        {"open", "control-center.detail.wifi.security-open"},
        {"wep", "control-center.detail.wifi.security-wep"},
        {"none", "control-center.detail.wifi.security-wep"},
        {"wpa-psk", "control-center.detail.wifi.security-wpa-psk"},
        {"psk", "control-center.detail.wifi.security-psk"},
        {"sae", "control-center.detail.wifi.security-sae"},
        {"owe", "control-center.detail.wifi.security-owe"},
        {"wpa-eap", "control-center.detail.wifi.security-wpa-eap"},
        {"wpa-eap-suite-b-192", "control-center.detail.wifi.security-wpa-eap-suite-b-192"},
        {"ieee8021x", "control-center.detail.wifi.security-802-1x"},
    }};
    for (const auto& [value, key] : kLabels) {
      if (security == value) {
        return i18n::tr(key);
      }
    }
    return security;
  }

  [[nodiscard]] inline std::string joinList(const std::vector<std::string>& items) {
    std::string out;
    for (const std::string& item : items) {
      if (!out.empty()) {
        out += ", ";
      }
      out += item;
    }
    return out;
  }

  [[nodiscard]] inline std::string addressText(const IpAddressInfo& address) {
    return address.prefix > 0 ? std::format("{}/{}", address.address, address.prefix) : address.address;
  }

} // namespace wifi_share
