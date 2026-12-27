#pragma once

#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_types.h"
#include "shell/network/hotspot_view.h"
#include "shell/network/wifi_share.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class Flex;
class InputArea;
class NmHotspot;
class Renderer;

namespace network_sign_in {
  class EnterpriseSignIn;
}

namespace settings {

  // What the Wi-Fi page has open and what was typed into it. The window keeps it between rebuilds.
  struct WifiPageState {
    enum class Open : std::uint8_t { Nothing, Share, Details };
    Open open = Open::Nothing;
    bool showAll = false;
    // The network whose Forget button was pressed once.
    std::string forget;

    wifi_share::Secret secret;
    std::string typed; // the share password, when the saved one cannot be read
    bool revealed = false;

    std::optional<ConnectionDetails> details;
    std::string detailsFor;

    // The form for a network that does not show its name.
    bool other = false;
    std::string otherName;
    std::string otherPassword;
    std::string otherError;
    INetworkService::HiddenSecurity otherSecurity = INetworkService::HiddenSecurity::Password;

    // Guards replies that arrive after the window went.
    std::shared_ptr<const void> alive = std::make_shared<char>();

    WifiPageState() = default;
    WifiPageState(const WifiPageState&) = delete;
    WifiPageState& operator=(const WifiPageState&) = delete;
    ~WifiPageState() { reset(); }
    [[nodiscard]] bool holdsTyping() const noexcept { return other || !typed.empty(); }
    // Closes everything and wipes the passwords.
    void reset();
  };

  struct SettingsWifiContext {
    float scale = 1.0F;
    INetworkService* network = nullptr;
    NmHotspot* hotspot = nullptr;
    Renderer* renderer = nullptr;
    WifiPageState* page = nullptr;
    // "wifi:<ssid>" while a saved network's own view is open, else empty.
    std::string detail;
    std::string joinSsid;
    // Why the last Join did nothing, e.g. a missing password.
    std::string joinError;
    // Reads the typed text at click time: typing does not rebuild the row.
    std::function<std::string()> password;
    // The 802.1X sign-in sheet; open for one network at a time, or null when none was ever opened.
    network_sign_in::EnterpriseSignIn* signIn = nullptr;
    std::function<void()> rebuild;
    std::function<void(std::string)> openDetail;
    std::function<void(std::string)> setJoinSsid;
    std::function<void(std::string)> setPassword;
    std::function<void(std::string)> setJoinError;
    std::function<void(const AccessPointInfo&)> openSignIn;
    // Called when the build draws the password row for joinSsid.
    std::function<void()> joinRowShown;
    // Gives the keyboard to a field this build drew.
    std::function<void(InputArea*)> focusArea;
    // Called when the build draws the sign-in sheet.
    std::function<void()> signInShown;
    std::function<void()> back;
    std::function<void(const std::string&)> copy;
    // Opens the network's sign-in page; empty when the system cannot say where it is.
    std::function<void()> openPortal;
    std::function<void()> openNetworkPage;
  };

  using HotspotCopy = std::function<void(const std::string&)>;
  // The hotspot's page as this window's cards: the switch, the join code with name and password, the devices on it.
  [[nodiscard]] std::unique_ptr<Flex>
  hotspotCards(const HotspotView& view, Renderer* renderer, float scale, const HotspotCopy& copy);

  // The Wi-Fi page: the network the computer is on, the networks around, other ways to connect; or one saved network.
  void addSettingsWifi(Flex& content, const SettingsWifiContext& ctx);

} // namespace settings
