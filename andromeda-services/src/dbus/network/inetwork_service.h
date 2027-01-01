#pragma once

#include "dbus/network/enterprise_credentials.h"
#include "dbus/network/network_qr.h"
#include "dbus/network/network_types.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class VpnSetup;

// Abstract interface shared by the NetworkManager, wpa_supplicant, and iwd
// backends. UI code should use this type so it works with any backend.

class INetworkService {
public:
  using ChangeCallback = std::function<void(const NetworkState&, NetworkChangeOrigin)>;
  using WirelessEnabledCompletion = std::function<void(bool success)>;
  // The saved key of a network (nullopt: not readable, or none), how the network authenticates, and whether its
  // saved profile is for a network that does not broadcast its name.
  using WifiSecretCallback =
      std::function<void(std::optional<std::string> psk, network_qr::Security security, bool hidden)>;

  virtual ~INetworkService() = default;

  virtual void setChangeCallback(ChangeCallback callback) = 0;
  virtual void refresh() = 0;

  // False while the backend daemon is off the bus. State then reads as defaults and actions are no-ops;
  // the UI presents the network as unavailable.
  [[nodiscard]] virtual bool available() const noexcept { return true; }
  [[nodiscard]] virtual const NetworkState& state() const noexcept = 0;
  [[nodiscard]] virtual bool hasStateSnapshot() const noexcept = 0;
  [[nodiscard]] virtual const std::vector<AccessPointInfo>& accessPoints() const noexcept = 0;
  [[nodiscard]] virtual const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept = 0;
  // Empty for backends whose profiles have no UUID.
  [[nodiscard]] virtual const std::vector<SavedNetwork>& savedNetworks() const noexcept = 0;

  virtual void requestScan() = 0;
  // Asks now whether the connection reaches the internet; the answer arrives in NetworkState::internet. The daemon
  // itself looks only every few minutes.
  virtual void checkInternet() {}
  virtual bool activateAccessPoint(const AccessPointInfo& ap) = 0;
  virtual bool activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) = 0;

  // 802.1X association. Backends that cannot build an EAP profile keep the
  // defaults, and the UI offers the enterprise form only where it is supported.
  [[nodiscard]] virtual bool supportsEnterprise() const noexcept { return false; }
  virtual bool activateEnterpriseAccessPoint(
      const AccessPointInfo& /*ap*/, const network_enterprise::EnterpriseCredentials& /*credentials*/
  ) {
    return false;
  }
  // Joins a network that does not broadcast its name. The key is a WPA passphrase and is ignored for Open; a
  // failed join is reported like any other (NetworkState::joinFailure where the backend has one).
  enum class HiddenSecurity : std::uint8_t { Open, Password };
  [[nodiscard]] virtual bool supportsHiddenJoin() const noexcept { return false; }
  virtual bool joinHiddenNetwork(
      const std::string& /*ssid*/, HiddenSecurity /*security*/, const std::string& /*psk*/
  ) {
    return false;
  }
  // Whether a page on screen lists the networks, and so shows a failed join itself: then no notification says it.
  virtual void setHeldByPage(bool /*held*/) {}
  // What a switch shows: the wish while a request is open, else the state.
  [[nodiscard]] virtual bool wirelessWanted() const { return state().wirelessEnabled; }
  [[nodiscard]] virtual bool vpnWanted(const VpnConnectionInfo& vpn) const { return vpn.active; }
  virtual bool activateVpnConnection(const VpnConnectionInfo& vpn) = 0;
  virtual bool deactivateVpnConnection(const VpnConnectionInfo& vpn) = 0;
  // Null for backends that keep no VPN profiles, and while NetworkManager is off the bus: ask again at each use.
  [[nodiscard]] virtual VpnSetup* vpnSetup() noexcept { return nullptr; }
  [[nodiscard]] virtual bool canActivateWiredConnection() const noexcept { return false; }
  virtual bool activateWiredConnection() { return false; }
  // Disconnects the wired device only; false when no wired connection is up or the request cannot be sent.
  virtual bool deactivateWiredConnection() { return false; }
  // GNOME-style mobile-data control over a saved cellular (gsm) connection.
  // Activation brings up the modem and the data connection; deactivation drops
  // the data connection but leaves the modem registered. Only backends that own
  // cellular profiles (NetworkManager) implement this.
  [[nodiscard]] virtual bool canActivateCellularConnection() const noexcept { return false; }
  virtual bool activateCellularConnection() { return false; }
  virtual bool deactivateCellularConnection() { return false; }
  virtual void setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete = {}) = 0;
  virtual void disconnect() = 0;
  virtual void forgetSsid(const std::string& ssid) = 0;
  [[nodiscard]] virtual bool hasSavedConnection(const std::string& ssid) const = 0;

  // Details of the connected Wi-Fi network, read over the bus. The callback runs on the main thread, once, with
  // nullopt when nothing is connected or the read failed; it never runs after the service is destroyed.
  using ConnectionDetailsCallback = std::function<void(std::optional<ConnectionDetails>)>;
  virtual void requestConnectionDetails(ConnectionDetailsCallback callback) = 0;
  // False for backends that keep no per-network autoconnect flag; setAutoconnect then returns false.
  [[nodiscard]] virtual bool supportsAutoconnect() const noexcept = 0;
  // False when the request could not be sent; otherwise onComplete reports whether the backend applied it.
  using AutoconnectCompletion = std::function<void(bool success)>;
  virtual bool setAutoconnect(const std::string& ssid, bool enabled, AutoconnectCompletion onComplete = {}) = 0;
  // Reads the key of the saved connection of `ssid` for a share code; `callback` runs once, possibly before this
  // returns. Backends that cannot read a saved key (iwd and wpa_supplicant keep it out of D-Bus) answer without
  // one, with Security::Wpa: the caller asks the user to type the password.
  virtual void requestWifiSecret(const std::string& /*ssid*/, WifiSecretCallback callback) {
    if (callback) {
      callback(std::nullopt, network_qr::Security::Wpa, false);
    }
  }
};
