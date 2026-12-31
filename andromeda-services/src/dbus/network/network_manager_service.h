#pragma once

#include "core/latest_request.h"
#include "core/requested.h"
#include "core/timer_manager.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/nm_vpn_activation.h"
#include "dbus/network/nm_vpn_setup.h"
#include "dbus/name_owner_watch.h"
#include "dbus/network/vpn_keeper.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/Types.h>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class SystemBus;

namespace sdbus {
  class Error;
  class IProxy;
}

class NetworkManagerService : public INetworkService {
public:
  static constexpr std::string_view kBusName = "org.freedesktop.NetworkManager";

  using ChangeCallback = std::function<void(const NetworkState&, NetworkChangeOrigin)>;

  explicit NetworkManagerService(SystemBus& bus);
  ~NetworkManagerService() override;

  NetworkManagerService(const NetworkManagerService&) = delete;
  NetworkManagerService& operator=(const NetworkManagerService&) = delete;

  void setChangeCallback(ChangeCallback callback) override;
  void refresh() override;

  // Follows the org.freedesktop.NetworkManager bus name: NetworkManager may start after the shell or
  // restart mid-session. Nothing is sent to it while it is off the bus.
  [[nodiscard]] bool available() const noexcept override { return m_nm != nullptr; }
  [[nodiscard]] const NetworkState& state() const noexcept override { return m_state; }
  [[nodiscard]] bool hasStateSnapshot() const noexcept override { return m_hasStateSnapshot; }
  [[nodiscard]] const std::vector<AccessPointInfo>& accessPoints() const noexcept override { return m_accessPoints; }
  [[nodiscard]] const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override {
    return m_vpnConnections;
  }
  [[nodiscard]] const std::vector<SavedNetwork>& savedNetworks() const noexcept override { return m_savedNetworks; }

  // Trigger a Wi-Fi scan on every wifi device. Results arrive via PropertiesChanged.
  void requestScan() override;
  void checkInternet() override;
  void setHeldByPage(bool held) override { m_heldByPage = held; }

  // Activate a saved connection for the given access point, or create an
  // in-memory profile for a new network and persist it after activation succeeds.
  // NM picks the matching saved connection automatically when the first argument is "/".
  // Returns false only on an immediate D-Bus error.
  bool activateAccessPoint(const AccessPointInfo& ap) override;
  bool activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) override;

  [[nodiscard]] bool supportsEnterprise() const noexcept override { return true; }
  bool activateEnterpriseAccessPoint(
      const AccessPointInfo& ap, const network_enterprise::EnterpriseCredentials& credentials
  ) override;

  // Adds an in-memory profile with the hidden flag on the first Wi-Fi device and activates it. False when no
  // Wi-Fi device is known or the request cannot be sent.
  [[nodiscard]] bool supportsHiddenJoin() const noexcept override { return true; }
  bool joinHiddenNetwork(const std::string& ssid, HiddenSecurity security, const std::string& psk) override;

  // Activate / deactivate a saved VPN connection profile. Deactivate also
  // aborts a connection that is stuck activating.
  bool activateVpnConnection(const VpnConnectionInfo& vpn) override;
  bool deactivateVpnConnection(const VpnConnectionInfo& vpn) override;
  [[nodiscard]] bool vpnWanted(const VpnConnectionInfo& vpn) const override {
    const auto wish = m_vpnWishes.find(vpn.path);
    return wish != m_vpnWishes.end() ? wish->second.value(vpn.active) : vpn.active;
  }
  [[nodiscard]] VpnSetup* vpnSetup() noexcept override { return m_vpnSetup.get(); }
  [[nodiscard]] bool canActivateWiredConnection() const noexcept override;
  bool activateWiredConnection() override;
  bool deactivateWiredConnection() override;
  [[nodiscard]] bool canActivateCellularConnection() const noexcept override;
  bool activateCellularConnection() override;
  bool deactivateCellularConnection() override;

  // Enable / disable the Wi-Fi radio.
  void setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete = {}) override;

  // Disconnect the active physical connection.
  void disconnect() override;

  // Delete every saved connection whose 802-11-wireless SSID matches.
  void forgetSsid(const std::string& ssid) override;

  // Whether any saved connection matches the SSID (uses cached snapshot refreshed on every refresh()).
  [[nodiscard]] bool hasSavedConnection(const std::string& ssid) const override;

  // Reads the active Wi-Fi connection's IP configuration, device address and link speed, access point frequency and
  // saved profile (security, autoconnect). nullopt when no Wi-Fi network is connected.
  void requestConnectionDetails(ConnectionDetailsCallback callback) override;
  [[nodiscard]] bool supportsAutoconnect() const noexcept override { return true; }
  // Rewrites connection.autoconnect on every saved profile of the SSID. False when NetworkManager is off the bus.
  bool setAutoconnect(const std::string& ssid, bool enabled, AutoconnectCompletion onComplete = {}) override;
  // GetSecrets of the saved Wi-Fi profile of `ssid`; answers without a key when NetworkManager has none or refuses.
  void requestWifiSecret(const std::string& ssid, WifiSecretCallback callback) override;

private:
  // full = false: access points and state only, for scan results and signal strength.
  void runRefresh(bool full);
  void refreshAccessPoints(const std::function<void()>& onComplete);
  void refreshSavedConnections(const std::function<void()>& onComplete);
  // Rebuilds the VPN profile list and, from one pass over NM's active
  // connections, the derived flags those profiles share with cellular
  // (m_anyVpnConnected, m_anyCellularActive).
  void refreshVpnAndActiveConnections(const std::function<void()>& onComplete);
  // Notifies why the VPN did not connect.
  void onVpnFailed(const std::string& profilePath, VpnFailureKind kind);
  void onVpnDropped(const std::string& profilePath);
  void tellVpnFailed(const std::string& profilePath, VpnFailureKind kind);
  Requested<bool>& vpnWish(const std::string& profilePath);
  void publishVpnWish();
  [[nodiscard]] VpnKeeper::Link vpnLink() const;
  void reconcileVpnActiveWatchers(const std::set<std::string>& activePaths);
  void finishSavedConnections(
      std::vector<std::string>& ssids, std::vector<std::string>& wiredConnectionPaths,
      std::vector<std::string>& cellularConnectionPaths, std::vector<SavedNetwork>& networks,
      const std::function<void()>& onComplete
  );
  void finishRefreshAccessPoints(std::vector<AccessPointInfo>& aps, const std::function<void()>& onComplete);
  // What one join attempt carries to the point where it succeeds or fails.
  struct JoinAttempt {
    std::optional<network_enterprise::EapMethod> method; // Set only by an enterprise sign-in made here.
    // The private copies NM reads instead of the files the user chose; unset for a join without a certificate.
    std::optional<network_enterprise::CertificatePaths> storedPaths;
    // Copies made for this attempt; removed again when it fails.
    std::vector<std::string> storedFiles;
    // True when neither a CA file nor a trusted server certificate was given: the system store judged the server.
    bool systemStore = false;
    std::string devicePath; // The device the attempt ran on; set once it is watched.
  };
  // Copies the chosen certificate files into the private store off the loop, then joins with the copies; a file that
  // cannot be kept records a BadCertificate join failure.
  void joinWithCertificates(
      const AccessPointInfo& ap, const network_enterprise::EnterpriseCredentials& credentials, JoinAttempt attempt
  );
  bool addAndActivateAccessPoint(
      const AccessPointInfo& ap, std::optional<std::string_view> psk,
      const network_enterprise::EnterpriseCredentials* credentials, JoinAttempt attempt
  );
  // AddAndActivateConnection2 (persist=memory) with the older AddAndActivateConnection as fallback.
  bool dispatchAddAndActivate(
      const std::map<std::string, std::map<std::string, sdbus::Variant>>& settings, const std::string& devicePath,
      const std::string& specificObject, const std::string& ssid, const JoinAttempt& attempt
  );
  void watchPendingAccessPointActivation(
      const std::string& ssid, const std::string& devicePath, const std::string& connectionPath,
      const std::string& activePath, JoinAttempt attempt
  );
  void clearJoinFailure(const std::string& ssid);
  // Records the failure and notifies; the caller refreshes.
  void setJoinFailure(std::optional<JoinFailure> failure);
  // Says a join failed, unless a page on screen lists that network and so shows it.
  void tellJoinFailed(const std::string& ssid, std::string body) const;
  void publishJoinFailure(JoinFailure failure);
  // A rejected enterprise sign-in may be the server's certificate failing: asks andromeda-system what the supplicant
  // saw and publishes UntrustedServer or the plain Rejected.
  void publishRejectedJoin(const std::string& ssid, const JoinAttempt& attempt);
  // A join NM refused before the device began: drops the attempt's copies, records the named failure, notifies.
  void failJoinRequest(const std::string& ssid, const JoinAttempt& attempt, const sdbus::Error& err);
  void handlePendingAccessPointActivationState(const std::string& activePath, std::uint32_t state);
  void persistConnectionToDisk(const std::string& connectionPath, const std::string& ssid);
  void deleteUnsavedConnection(const std::string& connectionPath, const std::string& ssid);
  // Deletes the saved client profiles for ssid; keepPath (a profile that just connected) and, when replacing,
  // hotspot profiles survive.
  void deleteSavedProfiles(const std::string& ssid, const std::string& keepPath);
  // Async rebind pipeline. All proxy destruction happens in async reply
  // context, never inside a proxy's own signal handler.
  void requestRebind();
  // allowActivatedAsPrimary: when false (no NM PrimaryConnection yet), a fully
  // activated physical device must not be reported as the connected primary — it
  // may be a bridge/bond slave or a link that has not become the default route.
  // Only mid-activation links are surfaced (resolving state).
  void resolvePhysicalPrimary(
      bool allowActivatedAsPrimary, const std::function<void(std::string connectionPath, std::string devicePath)>& done
  );
  void adoptActiveConnection(const std::string& connectionPath, const std::string& devicePath);
  void rebindActiveDevice(const std::string& devicePath);
  void rebindActiveAccessPoint(const std::string& apPath);
  void ensureWifiDeviceSubscribed(const std::string& devicePath);
  void collectWifiDevices(
      const std::function<void(std::vector<std::string> devicePaths, std::int64_t lastScanBaseline)>& done
  );
  void tryActivateWiredConnection(const std::shared_ptr<std::vector<std::string>>& candidates, std::size_t index);
  void tryActivateCellularConnection(const std::shared_ptr<std::vector<std::string>>& candidates, std::size_t index);
  // Shared deactivate-by-profile-paths machinery used by the VPN and cellular
  // toggles. Deactivates active (or stuck-activating) connections whose profile
  // path is in the set. Returns false only on an immediate dispatch error.
  bool deactivateConnectionsByProfilePaths(const std::set<std::string>& profilePaths, std::string_view kindTag);
  // Subscribe to the running NetworkManager and read its state.
  void attach();
  // Drop every proxy, cached object path, and derived state of the instance that left.
  void detach();
  void readStateAsync(const std::function<void(NetworkState)>& onComplete);
  [[nodiscard]] NetworkChangeOrigin consumeWirelessEnabledChangeOrigin(bool enabled);
  void beginScan(std::int64_t lastScanBaseline);
  void endScan();
  sdbus::IProxy& system1Network();

  struct PendingAccessPointActivation;

  SystemBus& m_bus;
  NameOwnerWatch m_nmOwner;
  std::unique_ptr<sdbus::IProxy> m_nm;
  std::unique_ptr<NmVpnActivation> m_vpnActivation; // Set while m_nm is.
  std::unique_ptr<NmVpnSetup> m_vpnSetup; // Set while m_vpnActivation is.
  std::unique_ptr<sdbus::IProxy> m_system1Network; // NetworkManager writes go through org.andromeda.System1.
  std::unique_ptr<sdbus::IProxy> m_activeConnection;
  std::unique_ptr<sdbus::IProxy> m_activeDevice;
  std::unique_ptr<sdbus::IProxy> m_activeAp;
  std::unordered_map<std::string, std::unique_ptr<sdbus::IProxy>> m_wifiDevices;
  std::unordered_map<std::string, std::unique_ptr<sdbus::IProxy>> m_vpnActiveWatchers;
  std::string m_activeConnectionPath;
  std::string m_activeDevicePath;
  std::string m_activeApPath;
  NetworkState m_state;
  std::optional<JoinFailure> m_joinFailure; // Copied into every state read; written only by setJoinFailure.
  // Advanced on every write of m_joinFailure, so a late server-certificate reply cannot replace a newer failure.
  RequestEpoch m_joinFailureEpoch;
  std::vector<AccessPointInfo> m_accessPoints;
  std::vector<VpnConnectionInfo> m_vpnConnections;
  std::map<std::string, VpnFailureKind> m_vpnFailures; // by profile path
  std::map<std::string, Requested<bool>> m_vpnWishes; // by profile path
  std::map<std::string, Requested<bool>::Ticket> m_vpnTurnOns; // wishes to connect that are not up yet
  VpnKeeper m_vpnKeeper;
  std::vector<std::string> m_savedSsids;
  std::vector<std::string> m_savedWiredConnectionPaths;
  std::vector<std::string> m_savedCellularConnectionPaths;
  std::vector<SavedNetwork> m_savedNetworks;
  std::map<std::string, std::string> m_activatedProfiles; // profile path to active connection path
  std::unordered_map<std::string, std::unique_ptr<PendingAccessPointActivation>> m_pendingApActivations;
  // Finished activations whose proxy may still be executing its own handler;
  // freed at the next refresh completion (an async reply context).
  std::vector<std::unique_ptr<PendingAccessPointActivation>> m_retiredApActivations;
  std::shared_ptr<int> m_lifetimeToken;
  std::uint64_t m_wifiChoice = 0; // the user's latest Wi-Fi action; a join still storing its certificates yields to it
  bool m_refreshInFlight = false;
  // Ordered: a full refresh covers a partial one.
  enum class QueuedRefresh { None, Partial, Full };
  QueuedRefresh m_refreshQueued = QueuedRefresh::None;
  bool m_rebindInFlight = false;
  bool m_rebindQueued = false;
  bool m_emitOnNextRefresh = false;
  bool m_heldByPage = false;
  bool m_scanning = false;
  bool m_anyVpnConnected = false;
  bool m_anyCellularActive = false;
  std::int64_t m_scanBaselineLastScan = 0;
  Timer m_scanTimeoutTimer;
  LatestRequest m_scan;
  std::optional<bool> m_pendingLocalWirelessEnabled;
  std::vector<std::shared_ptr<WirelessEnabledCompletion>> m_pendingWirelessCompletions;
  bool m_hasStateSnapshot = false;
  ChangeCallback m_changeCallback;

  static constexpr std::chrono::seconds kScanTimeout = std::chrono::seconds(30);
};
