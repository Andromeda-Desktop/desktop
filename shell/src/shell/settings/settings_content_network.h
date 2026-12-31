#pragma once

#include "shell/settings/settings_row_pieces.h"

#include <functional>
#include <string>
#include <vector>

class Flex;
class INetworkService;
struct ProxyEntry;
struct SavedNetwork;

namespace settings {

  class ProxyPage;
  class SettingsControlFactory;
  struct SettingEntry;
  class VpnPage;

  struct SettingsNetworkContext {
    float scale = 1.0F;
    INetworkService* network = nullptr;
    VpnPage* vpn = nullptr;
    ProxyPage* proxy = nullptr;
    // Empty: the page itself; otherwise one of VpnPage's or ProxyPage's details.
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

  // The Network and VPN page: the saved VPNs with their switches, the proxies, then what this computer is connected
  // to. A VPN and a proxy are each added on a page of their own, and each has one.
  void addSettingsNetwork(Flex& content, const SettingsNetworkContext& ctx);

  // settings_content_vpn.cpp
  void addVpnList(Flex& content, const SettingsNetworkContext& ctx);
  void addVpnAdd(Flex& content, const SettingsNetworkContext& ctx);
  void addVpnDetails(Flex& content, const SettingsNetworkContext& ctx);

  // settings_content_proxy.cpp
  struct ProxyStatus {
    std::string words;
    bool failing = false;
  };
  // The words of a proxy's row, with `networks` naming its networks.
  [[nodiscard]] ProxyStatus proxyStatus(const ProxyEntry& proxy, const std::vector<SavedNetwork>& networks);
  // Nothing while the proxy service is missing.
  void addProxyList(Flex& content, const SettingsNetworkContext& ctx);
  void addProxyAdd(Flex& content, const SettingsNetworkContext& ctx);
  void addProxyDetails(Flex& content, const SettingsNetworkContext& ctx);

} // namespace settings
