#pragma once

#include "dbus/name_owner_watch.h"
#include "core/latest_request.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/standalone_wireless_write.h"
#include "security/secure_buffer.h"

#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/Types.h>
#include <string>
#include <unordered_map>
#include <vector>

class SystemBus;

namespace sdbus {
  class IProxy;
}

// Network backend for systems running iwd without NetworkManager.
class IwdService : public INetworkService {
public:
  explicit IwdService(SystemBus& bus, standalone_wireless::RadioSwitch radioSwitch = standalone_wireless::setSoftBlocked);
  ~IwdService() override;

  IwdService(const IwdService&) = delete;
  IwdService& operator=(const IwdService&) = delete;

  void setChangeCallback(ChangeCallback callback) override;
  void refresh() override;

  [[nodiscard]] const NetworkState& state() const noexcept override { return m_state; }
  [[nodiscard]] bool hasStateSnapshot() const noexcept override { return m_hasStateSnapshot; }
  [[nodiscard]] const std::vector<AccessPointInfo>& accessPoints() const noexcept override { return m_accessPoints; }
  [[nodiscard]] const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override {
    return m_vpnConnections;
  }
  [[nodiscard]] const std::vector<SavedNetwork>& savedNetworks() const noexcept override { return m_noProfiles; }

  void requestScan() override;
  bool activateAccessPoint(const AccessPointInfo& ap) override;
  bool activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) override;
  // Station.ConnectHiddenNetwork; the passphrase reaches iwd through the secret agent, as for a listed network.
  [[nodiscard]] bool supportsHiddenJoin() const noexcept override { return true; }
  bool joinHiddenNetwork(const std::string& ssid, HiddenSecurity security, const std::string& psk) override;
  bool activateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
  bool deactivateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
  void setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete = {}) override;
  void disconnect() override;
  void forgetSsid(const std::string& ssid) override;
  [[nodiscard]] bool hasSavedConnection(const std::string& ssid) const override;

  // iwd keeps no IP configuration: the addresses, gateway and DNS stay empty.
  void requestConnectionDetails(ConnectionDetailsCallback callback) override;
  [[nodiscard]] bool supportsAutoconnect() const noexcept override { return true; }
  bool setAutoconnect(const std::string& ssid, bool enabled, AutoconnectCompletion onComplete = {}) override;

  void setSecretAgent(std::unique_ptr<class IwdSecretAgent> agent);

private:
  void subscribeObject(
      const std::string& path, const std::map<std::string, std::map<std::string, sdbus::Variant>>& interfaces
  );
  struct RefreshPass;
  void applyObjects(LatestRequest::Ticket ticket, std::map<sdbus::ObjectPath, std::map<std::string, std::map<std::string, sdbus::Variant>>> objects);
  void stationReplyDone();
  void finishRefresh();
  // Async on a proxy that outlives the call (a local proxy would cancel it).
  void callOnObject(const std::string& path, const char* interface, const char* method);
  bool connectNetwork(const AccessPointInfo& ap);
  // The passphrase of the join in flight belongs to this network.
  [[nodiscard]] bool pendingPskIsFor(const std::string& networkPath) const;
  void emitChangedIfNeeded(NetworkState next);

  SystemBus& m_bus;
  standalone_wireless::RadioSwitch m_radioSwitch;
  std::unique_ptr<sdbus::IProxy> m_iwd;
  NetworkState m_state;
  std::vector<AccessPointInfo> m_accessPoints;
  const std::vector<VpnConnectionInfo> m_vpnConnections; // always empty
  const std::vector<SavedNetwork> m_noProfiles;
  // ssid -> known network object path.
  std::unordered_map<std::string, std::string> m_knownNetworks;
  // station path -> device name.
  std::unordered_map<std::string, std::string> m_deviceNames;
  std::unordered_map<std::string, std::unique_ptr<sdbus::IProxy>> m_objectProxies;
  std::unique_ptr<sdbus::IProxy> m_connectProxy; // keeps an in-flight async Connect alive
  std::unique_ptr<IwdSecretAgent> m_secretAgent;
  // What the user typed for the join in flight; each new join replaces or clears it.
  struct PendingPsk {
    std::string networkPath; // empty for a hidden network: iwd makes its object while it joins
    std::string ssid;
    security::SecureBuffer psk;
  };
  std::optional<PendingPsk> m_pendingPsk;
  bool m_hasStateSnapshot = false;
  // The refresh that runs (GetManagedObjects, then station calls); a reply for an older ticket is dropped.
  std::unique_ptr<RefreshPass> m_refresh;
  LatestRequest m_refreshRequest;
  bool m_refreshQueued = false;
  ChangeCallback m_changeCallback;
  standalone_wireless::Writes m_wirelessWrites;
  bool m_ownerAvailable = true;
  NameOwnerWatch m_iwdOwner;
  // Expires with the service so a reply to a details or autoconnect call never reaches a dead object.
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
};
