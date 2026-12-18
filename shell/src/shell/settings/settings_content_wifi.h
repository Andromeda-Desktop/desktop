#pragma once

#include "dbus/network/network_types.h"

#include <functional>
#include <string>

class Flex;
class INetworkService;

namespace network_sign_in {
  class EnterpriseSignIn;
}

namespace settings {

  struct SettingsWifiContext {
    float scale = 1.0F;
    INetworkService* network = nullptr;
    // "wifi:<ssid>" while a network's detail page is open, else empty.
    std::string detail;
    std::string joinSsid;
    // Why the last Join did nothing, e.g. a missing password.
    std::string joinError;
    // Reads the typed text at click time: typing does not rebuild the row.
    std::function<std::string()> password;
    // The 802.1X sign-in sheet; open for one network at a time, or null when none was ever opened.
    network_sign_in::EnterpriseSignIn* signIn = nullptr;
    std::function<void(std::string)> openDetail;
    std::function<void(std::string)> setJoinSsid;
    std::function<void(std::string)> setPassword;
    std::function<void(std::string)> setJoinError;
    std::function<void(const AccessPointInfo&)> openSignIn;
    // Called when the build draws the password row for joinSsid.
    std::function<void()> joinRowShown;
    // Called when the build draws the sign-in sheet.
    std::function<void()> signInShown;
    std::function<void()> back;
  };

  // Wi-Fi page (direction A, .agent/DESIGN.md): hero card, Known networks, Other networks; or one network's details.
  void addSettingsWifi(Flex& content, const SettingsWifiContext& ctx);

} // namespace settings
