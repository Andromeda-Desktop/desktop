#pragma once

#include "shell/settings/settings_row_pieces.h"

#include <functional>
#include <string>

class Flex;
class INetworkService;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;
  class VpnPage;

  struct SettingsNetworkContext {
    float scale = 1.0F;
    INetworkService* network = nullptr;
    VpnPage* vpn = nullptr;
    // Empty: the page itself; otherwise one of VpnPage's details.
    std::string detail;
    // A dragged file is over the window.
    bool dropping = false;
    SettingsControlFactory* factory = nullptr;
    const SettingEntry* offlineMode = nullptr;
    OpenPart parts;
    std::function<void(std::string)> openPage;
    std::function<void(std::string)> openDetail;
    std::function<void()> back;
    std::function<void()> paste;
    std::function<void(std::string)> copy;
    std::function<void(std::string title, std::string body, std::string action, std::function<void()> confirmed)>
        confirm;
  };

  // The Network and VPN page: the saved VPNs with their switches, then what this computer is connected to. A VPN is
  // added on a page of its own, and each has one.
  void addSettingsNetwork(Flex& content, const SettingsNetworkContext& ctx);

  // settings_content_vpn.cpp
  void addVpnList(Flex& content, const SettingsNetworkContext& ctx);
  void addVpnAdd(Flex& content, const SettingsNetworkContext& ctx);
  void addVpnDetails(Flex& content, const SettingsNetworkContext& ctx);

} // namespace settings
