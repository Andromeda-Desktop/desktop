#pragma once

#include "core/requested.h"
#include "dbus/network/inetwork_service.h"

#include <cstdint>
#include <functional>
#include <memory>

// The one network service the shell shows (C13, K25): NetworkManager while its bus name has an owner, else a
// standalone wpa_supplicant or iwd. The choice is made again on every NetworkManager owner change, so a late or
// restarted NetworkManager replaces the standalone daemon, and one that starts late is found too. The pointer stays the
// same across every switch.
class NetworkBackend final : public INetworkService {
public:
  // Null when no standalone daemon is on the bus.
  using StandaloneFactory = std::function<std::unique_ptr<INetworkService>()>;
  // Pending: the NetworkManager owner is not known yet; Pending and None show the NetworkManager service (unavailable).
  enum class Active : std::uint8_t { Pending, NetworkManager, Standalone, None };

  NetworkBackend(std::unique_ptr<INetworkService> networkManager, StandaloneFactory standalone);
  ~NetworkBackend() override;

  // The NetworkManager bus name got (true) or lost (false) its owner; the first call ends Pending.
  void setNetworkManagerOwned(bool owned);
  // A standalone daemon came on the bus: it is taken when there is no network service so far.
  void standaloneAppeared();
  [[nodiscard]] Active active() const noexcept { return m_active; }

  void setChangeCallback(ChangeCallback callback) override;
  void refresh() override { current().refresh(); }
  [[nodiscard]] bool available() const noexcept override { return current().available(); }
  [[nodiscard]] const NetworkState& state() const noexcept override { return current().state(); }
  [[nodiscard]] bool hasStateSnapshot() const noexcept override { return current().hasStateSnapshot(); }
  [[nodiscard]] const std::vector<AccessPointInfo>& accessPoints() const noexcept override {
    return current().accessPoints();
  }
  [[nodiscard]] const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override {
    return current().vpnConnections();
  }
  [[nodiscard]] const std::vector<SavedNetwork>& savedNetworks() const noexcept override {
    return current().savedNetworks();
  }
  void requestScan() override { current().requestScan(); }
  void checkInternet() override { current().checkInternet(); }
  void setHeldByPage(bool held) override { current().setHeldByPage(held); }
  bool activateAccessPoint(const AccessPointInfo& ap) override { return current().activateAccessPoint(ap); }
  bool activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) override {
    return current().activateAccessPoint(ap, psk);
  }
  [[nodiscard]] bool supportsEnterprise() const noexcept override { return current().supportsEnterprise(); }
  bool activateEnterpriseAccessPoint(
      const AccessPointInfo& ap, const network_enterprise::EnterpriseCredentials& credentials
  ) override {
    return current().activateEnterpriseAccessPoint(ap, credentials);
  }
  [[nodiscard]] bool supportsHiddenJoin() const noexcept override { return current().supportsHiddenJoin(); }
  bool joinHiddenNetwork(const std::string& ssid, HiddenSecurity security, const std::string& psk) override {
    return current().joinHiddenNetwork(ssid, security, psk);
  }
  bool activateVpnConnection(const VpnConnectionInfo& vpn) override { return current().activateVpnConnection(vpn); }
  bool deactivateVpnConnection(const VpnConnectionInfo& vpn) override { return current().deactivateVpnConnection(vpn); }
  [[nodiscard]] bool wirelessWanted() const override { return m_wireless.value(state().wirelessEnabled); }
  [[nodiscard]] bool vpnWanted(const VpnConnectionInfo& vpn) const override { return current().vpnWanted(vpn); }
  [[nodiscard]] VpnSetup* vpnSetup() noexcept override { return current().vpnSetup(); }
  [[nodiscard]] bool canActivateWiredConnection() const noexcept override {
    return current().canActivateWiredConnection();
  }
  bool activateWiredConnection() override { return current().activateWiredConnection(); }
  bool deactivateWiredConnection() override { return current().deactivateWiredConnection(); }
  [[nodiscard]] bool canActivateCellularConnection() const noexcept override {
    return current().canActivateCellularConnection();
  }
  bool activateCellularConnection() override { return current().activateCellularConnection(); }
  bool deactivateCellularConnection() override { return current().deactivateCellularConnection(); }
  void setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete = {}) override;
  void disconnect() override { current().disconnect(); }
  void forgetSsid(const std::string& ssid) override { current().forgetSsid(ssid); }
  [[nodiscard]] bool hasSavedConnection(const std::string& ssid) const override {
    return current().hasSavedConnection(ssid);
  }
  void requestConnectionDetails(ConnectionDetailsCallback callback) override {
    current().requestConnectionDetails(std::move(callback));
  }
  [[nodiscard]] bool supportsAutoconnect() const noexcept override { return current().supportsAutoconnect(); }
  bool setAutoconnect(const std::string& ssid, bool enabled, AutoconnectCompletion onComplete = {}) override {
    return current().setAutoconnect(ssid, enabled, std::move(onComplete));
  }
  void requestWifiSecret(const std::string& ssid, WifiSecretCallback callback) override {
    current().requestWifiSecret(ssid, std::move(callback));
  }

private:
  [[nodiscard]] INetworkService& current() const noexcept;
  void useStandalone();
  void emitCurrent();
  void cancelWirelessRequest();
  void giveUpWirelessRequest();
  void forward(const NetworkState& state, NetworkChangeOrigin origin);

  std::unique_ptr<INetworkService> m_networkManager;
  StandaloneFactory m_makeStandalone;
  // Set only in Active::Standalone.
  std::unique_ptr<INetworkService> m_standalone;
  Active m_active = Active::Pending;
  ChangeCallback m_callback;
  Requested<bool> m_wireless{[this] { giveUpWirelessRequest(); }};
  WirelessEnabledCompletion m_wirelessCompletion;
};
