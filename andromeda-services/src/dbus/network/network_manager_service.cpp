#include "dbus/network/network_manager_service.h"
#include "protocols/async_file_writer.h"
#include "protocols/bus_names.h"

#include "core/log.h"
#include "dbus/network/enterprise_cert_store.h"
#include "dbus/network/enterprise_retry_advice.h"
#include "dbus/network/network_manager_security.h"
#include "dbus/network/nm_profile.h"
#include "dbus/network/nm_vpn_settings.h"
#include "dbus/network/property_read.h"
#include "dbus/network/vpn_notes.h"
#include "dbus/system_bus.h"
#include "i18n/i18n.h"
#include "dbus/service_notice.h"
#include "system/rfkill_helper.h"

#include <algorithm>
#include <tuple>
#include <array>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("network");

  const sdbus::ServiceName kNmBusName{std::string(NetworkManagerService::kBusName)};
  const sdbus::ObjectPath kNmObjectPath{"/org/freedesktop/NetworkManager"};
  constexpr auto kNmInterface = "org.freedesktop.NetworkManager";
  constexpr auto kNmDeviceInterface = "org.freedesktop.NetworkManager.Device";
  constexpr auto kNmDeviceWirelessInterface = "org.freedesktop.NetworkManager.Device.Wireless";
  constexpr auto kNmSettingsInterface = "org.freedesktop.NetworkManager.Settings";
  const sdbus::ObjectPath kNmSettingsObjectPath{"/org/freedesktop/NetworkManager/Settings"};
  constexpr auto kNmSettingsConnectionInterface = "org.freedesktop.NetworkManager.Settings.Connection";

  // NM80211ApSecurityFlags bits we care about.
  constexpr std::uint32_t k_nm80211ApSecNone = 0x0;
  constexpr auto kNmActiveConnectionInterface = "org.freedesktop.NetworkManager.Connection.Active";
  constexpr auto kNmVpnConnectionInterface = "org.freedesktop.NetworkManager.VPN.Connection";
  constexpr auto kNmAccessPointInterface = "org.freedesktop.NetworkManager.AccessPoint";
  constexpr auto k_nmIp4ConfigInterface = "org.freedesktop.NetworkManager.IP4Config";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  const sdbus::ServiceName kSystem1BusName{busname::kSystem1};
  const sdbus::ObjectPath kSystem1NetworkPath{"/org/andromeda/System1/Network"};
  constexpr auto kSystem1NetworkInterface = "org.andromeda.System1.Network";

  using ConnectionSettings = std::map<std::string, std::map<std::string, sdbus::Variant>>;
  using VariantMap = std::map<std::string, sdbus::Variant>;
  constexpr std::string_view kNmWiredConnectionType = "802-3-ethernet";
  constexpr std::string_view kNmCellularConnectionType = "gsm";
  constexpr std::string_view kNmVpnConnectionType = "vpn";
  constexpr std::string_view kNmWireguardConnectionType = "wireguard";

  // NMDeviceType values from NetworkManager D-Bus API.
  constexpr std::uint32_t kNmDeviceTypeEthernet = 1;
  constexpr std::uint32_t kNmDeviceTypeWifi = 2;
  // Cellular modem managed through ModemManager (wwan).
  constexpr std::uint32_t kNmDeviceTypeModem = 8;
  // Aggregating/virtual links that carry a wired L3 connection (a default-route
  // bridge/bond is the user's real LAN link, shown as wired).
  constexpr std::uint32_t kNmDeviceTypeBond = 10;
  constexpr std::uint32_t kNmDeviceTypeVlan = 11;
  constexpr std::uint32_t kNmDeviceTypeBridge = 13;
  constexpr std::uint32_t kNmDeviceTypeTeam = 15;

  // NMDeviceState: a device between Prepare and Activated is mid-activation.
  constexpr std::uint32_t kNmDeviceStatePrepare = 40;
  constexpr std::uint32_t kNmDeviceStateActivated = 100;
  constexpr std::uint32_t kNmDeviceStateFailed = 120;

  // NMDeviceStateReason
  constexpr std::uint32_t kNmDeviceReasonUnknown = 1;

  // NMActiveConnectionState
  constexpr std::uint32_t kNmActiveConnectionStateActivating = 1;
  constexpr std::uint32_t kNmActiveConnectionStateActivated = 2;
  constexpr std::uint32_t kNmActiveConnectionStateDeactivated = 4;

  // NMSettingsConnectionFlags / NMSettingsUpdate2Flags.
  constexpr std::uint32_t kNmSettingsConnectionFlagUnsaved = 0x01;
  constexpr std::uint32_t k_nmSettingsUpdate2FlagToDisk = 0x01;

  // NetworkManager answered that it has no such object (any more); a reply that did not come says nothing.
  bool objectGone(const sdbus::Error& error) {
    const std::string_view name{error.getName()};
    return name == "org.freedesktop.DBus.Error.UnknownObject"
        || name == "org.freedesktop.DBus.Error.UnknownMethod"
        || name == "org.freedesktop.DBus.Error.UnknownInterface";
  }

  void wirelessFailed(std::string_view name = {}) {
    service_notice::actionFailed(i18n::tr("notifications.internal.network"),
                                 i18n::tr("notifications.internal.network-wireless-failed"),
                                 NoticeTarget::SettingsPage{"wifi"}, name);
  }

  void disconnectFailed(const sdbus::Error& e) {
    service_notice::actionFailed(i18n::tr("notifications.internal.network"),
                                 i18n::tr("notifications.internal.network-disconnect-failed"),
                                 NoticeTarget::SettingsPage{"wifi"}, e.getName());
  }

  void notifyConnectFailed(const std::string& ssid, std::string body) {
    service_notice::error(
        i18n::tr("notifications.internal.network"),
        i18n::tr("notifications.internal.network-connect-failed-title", "ssid", ssid), std::move(body),
        NoticeTarget::SettingsPage{"wifi"}
    );
  }

  // Body for a connect request NetworkManager rejected before activation began.
  std::string connectRequestErrorBody(const sdbus::Error& err) {
    const auto& name = err.getName();
    if (name == sdbus::Error::Name{"org.freedesktop.NetworkManager.PermissionDenied"}
        || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.AccessDenied"}) {
      return i18n::tr("notifications.internal.network-connect-failed-permission");
    }
    if (name == sdbus::Error::Name{"org.freedesktop.DBus.Error.NoReply"}
        || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.Timeout"}) {
      return i18n::tr("notifications.internal.network-connect-failed-no-reply");
    }
    return err.getMessage();
  }

  std::string vpnFailureBody(VpnFailureKind kind) {
    switch (kind) {
    case VpnFailureKind::Rejected:
      return i18n::tr("notifications.internal.vpn-connect-failed-rejected");
    case VpnFailureKind::NoAnswer:
      return i18n::tr("notifications.internal.vpn-connect-failed-no-answer");
    case VpnFailureKind::ServerNotFound:
      return i18n::tr("notifications.internal.vpn-connect-failed-server-not-found");
    case VpnFailureKind::BadAddress:
      return i18n::tr("notifications.internal.vpn-connect-failed-address");
    case VpnFailureKind::ProgramMissing:
      return i18n::tr("notifications.internal.vpn-connect-failed-program-missing");
    case VpnFailureKind::ProgramStopped:
      return i18n::tr("notifications.internal.vpn-connect-failed-program-stopped");
    case VpnFailureKind::NoNetwork:
      return i18n::tr("notifications.internal.vpn-connect-failed-no-network");
    case VpnFailureKind::NotAllowed:
      return i18n::tr("notifications.internal.vpn-connect-failed-not-allowed");
    case VpnFailureKind::NoSecret:
    case VpnFailureKind::Other:
      break;
    }
    return i18n::tr("notifications.internal.network-connect-failed-generic");
  }

  // Body for an activation that started and then failed on the device.
  std::string connectFailureBody(JoinFailureKind kind) {
    switch (kind) {
    case JoinFailureKind::Rejected:
      return i18n::tr("notifications.internal.network-connect-failed-auth");
    case JoinFailureKind::UntrustedServer:
      return i18n::tr("notifications.internal.network-connect-failed-untrusted-server");
    case JoinFailureKind::NoAnswer:
      return i18n::tr("notifications.internal.network-connect-failed-timeout");
    case JoinFailureKind::NotFound:
      return i18n::tr("notifications.internal.network-connect-failed-not-found");
    case JoinFailureKind::NoAddress:
      return i18n::tr("notifications.internal.network-connect-failed-ip");
    case JoinFailureKind::BadCertificate:
    case JoinFailureKind::Other:
      break;
    }
    return i18n::tr("notifications.internal.network-connect-failed-generic");
  }

  void discardStoredCertificates(const std::vector<std::string>& files) {
    for (const auto& file : files) {
      network_enterprise::removeStoredCertificate(file);
    }
  }

  struct StoredCertificates {
    network_enterprise::CertificatePaths paths;
    std::vector<std::string> files;
  };

  // nullopt, with no copy left behind, when one of the chosen files cannot be kept.
  std::optional<StoredCertificates> storeCertificates(const network_enterprise::EnterpriseCredentials& credentials) {
    const auto chosen = network_enterprise::certificatePaths(credentials);
    StoredCertificates stored;
    const auto keep = [&stored](const std::optional<std::string>& copy, std::string& path) {
      if (!copy.has_value()) {
        discardStoredCertificates(stored.files);
        return false;
      }
      stored.files.push_back(*copy);
      path = *copy;
      return true;
    };
    if (credentials.eap == network_enterprise::EapMethod::Tls) {
      if (!keep(network_enterprise::storeCertificateCopy(chosen.clientCert), stored.paths.clientCert)) {
        return std::nullopt;
      }
      if (chosen.privateKey == chosen.clientCert) {
        stored.paths.privateKey = stored.paths.clientCert;
      } else if (!keep(network_enterprise::storeCertificateCopy(chosen.privateKey), stored.paths.privateKey)) {
        return std::nullopt;
      }
    }
    if (!credentials.trustedServerCert.empty()) {
      if (!keep(network_enterprise::storeCertificateBytes(credentials.trustedServerCert), stored.paths.caCert)) {
        return std::nullopt;
      }
    } else if (!chosen.caCert.empty()) {
      if (!keep(network_enterprise::storeCertificateCopy(chosen.caCert), stored.paths.caCert)) {
        return std::nullopt;
      }
    }
    return stored;
  }

  network_enterprise::EnterpriseCredentials copyOf(const network_enterprise::EnterpriseCredentials& from) {
    return {
        .eap = from.eap,
        .phase2 = from.phase2,
        .identity = from.identity,
        .anonymousIdentity = from.anonymousIdentity,
        .password = security::SecureBuffer(from.password.bytes()),
        .caCertPath = from.caCertPath,
        .trustedServerCert = from.trustedServerCert,
        .domainSuffixMatch = from.domainSuffixMatch,
        .clientCertPath = from.clientCertPath,
        .privateKeyPath = from.privateKeyPath,
        .privateKeyPassword = security::SecureBuffer(from.privateKeyPassword.bytes()),
    };
  }

  std::string ipv4FromUint(std::uint32_t addrLe) {
    // NM stores IPv4 addresses as native-byte-order uint32 in network order bytes.
    // I.e. the bytes a.b.c.d are laid out in memory low->high as a,b,c,d.
    std::array<std::uint8_t, 4> bytes{};
    bytes[0] = static_cast<std::uint8_t>(addrLe & 0xffU);
    bytes[1] = static_cast<std::uint8_t>((addrLe >> 8) & 0xffU);
    bytes[2] = static_cast<std::uint8_t>((addrLe >> 16) & 0xffU);
    bytes[3] = static_cast<std::uint8_t>((addrLe >> 24) & 0xffU);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
    return std::string(buf);
  }

  // Tracks in-flight async refresh operations so we only emit state changes after all complete.
  struct PendingRefresh {
    std::vector<AccessPointInfo> capturedAps;
    std::vector<VpnConnectionInfo> capturedVpns;
    std::vector<std::string> capturedSaved;
    std::vector<std::string> capturedWired;
    std::vector<std::string> capturedCellular;
    std::vector<SavedNetwork> capturedNetworks;
    int pendingOps = 0;
  };

  struct SavedConnectionsState {
    std::vector<std::string> ssids;
    std::vector<std::string> wiredConnectionPaths;
    std::vector<std::string> cellularConnectionPaths;
    std::vector<SavedNetwork> networks;
    int pending = 0;
  };

  struct VpnRefreshState {
    std::vector<VpnConnectionInfo> vpns;
    std::set<std::string> vpnPaths;
    int pending = 0;
  };

  struct ActiveConnectionScan {
    std::set<std::string> activeProfilePaths;    // profiles activating or activated
    std::map<std::string, std::string> activatedProfilePaths; // fully activated only: profile to active connection
    std::set<std::string> vpnActivePaths;        // active-connection object paths belonging to VPN profiles
    bool anyCellularActive = false;              // a gsm active connection is activating or activated
    int pending = 0;
  };

  struct DeviceAccessPointsState {
    std::vector<AccessPointInfo> aps;
    int pendingDevices = 0;
  };

  struct AccessPointBatchState {
    std::vector<AccessPointInfo> aps;
    int pendingAps = 0;
  };

  // Best physical (ethernet/wifi) device with an active connection found so far.
  struct PhysicalPrimaryScan {
    std::string connectionPath;
    std::string devicePath;
    int score = 0;
    int pending = 0;
    std::function<void(std::string, std::string)> done;
  };

  struct WifiDeviceScan {
    std::vector<std::string> devicePaths;
    std::int64_t lastScanBaseline = 0;
    int pending = 0;
    std::function<void(std::vector<std::string>, std::int64_t)> done;
  };

  struct DeactivateLookup {
    bool dispatched = false;
    int pending = 0;
  };

} // namespace

struct NetworkManagerService::PendingAccessPointActivation {
  std::string ssid;
  std::string connectionPath;
  std::unique_ptr<sdbus::IProxy> activeProxy;
  // NM emits the device's StateChanged(Failed, reason) before it deactivates the
  // active connection, so the reason is known by the time Deactivated arrives.
  // Unset means the activation ended without a failure (user cancel, replaced).
  std::unique_ptr<sdbus::IProxy> deviceProxy;
  std::optional<std::uint32_t> failureReason;
  JoinAttempt attempt;
};

NetworkManagerService::NetworkManagerService(SystemBus& bus)
    : m_bus(bus), m_vpnKeeper(
                      VpnKeeper::Hooks{
                          .connect =
                              [this](const std::string& path) {
                                if (m_vpnActivation == nullptr || !m_vpnActivation->activate(path)) {
                                  onVpnFailed(path, VpnFailureKind::Other);
                                }
                              },
                          .dropped = [this](const std::string& path) { onVpnDropped(path); },
                          .gaveUp = [this](const std::string& path, VpnFailureKind kind) { tellVpnFailed(path, kind); },
                      }
                  ) {
  m_lifetimeToken = std::make_shared<int>(0);
  // NetworkManager can start after the shell or restart mid-session. Follow its bus name instead of
  // fixing availability at construction, or a shell started while it is down never shows a network.
  m_nmOwner = NameOwnerWatch::name(
      m_bus.connection(), kNmBusName,
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& newOwner) {
        if (newOwner.empty()) {
          if (oldOwner.empty()) {
            kLog.info("NetworkManager not on the bus; waiting for it to appear");
          } else {
            kLog.info("NetworkManager left the bus");
          }
          detach();
          return;
        }
        kLog.info("NetworkManager appeared on the bus");
        detach();
        try {
          attach();
        } catch (const sdbus::Error& e) {
          kLog.warn("NetworkManager attach failed: {}", PrivateQuotes{e.what()});
          detach();
        }
      }
  );
}

void NetworkManagerService::attach() {
  m_nm = sdbus::createProxy(m_bus.connection(), kNmBusName, kNmObjectPath);
  m_nm->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](
                const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                const std::vector<std::string>& /*invalidatedProperties*/
            ) {
        if (interfaceName != kNmInterface) {
          return;
        }
        bool wirelessNowOn = false;
        bool wirelessNowOff = false;
        if (auto it = changedProperties.find("WirelessEnabled"); it != changedProperties.end()) {
          try {
            const bool enabled = it->second.get<bool>();
            wirelessNowOn = enabled;
            wirelessNowOff = !enabled;
            m_scan.cancel();
          } catch (const sdbus::Error&) {
          }
        }
        if (wirelessNowOff) {
          endScan();
        }
        if (changedProperties.contains("PrimaryConnection")
            || changedProperties.contains("ActiveConnections")
            || changedProperties.contains("WirelessEnabled")
            || changedProperties.contains("State")
            || changedProperties.contains("Connectivity")) {
          requestRebind();
        }
        if (wirelessNowOn) {
          // NM powered the radio on but the wifi device is still transitioning
          // out of Unavailable, so calling RequestScan now would be rejected.
          // NM starts its own scan as soon as the device reaches Disconnected;
          // just mark ourselves scanning and snapshot LastScan so the device
          // PropertiesChanged watcher clears the flag when the scan finishes.
          const LatestRequest::Ticket ticket = m_scan.begin();
          collectWifiDevices([this,
                              ticket](const std::vector<std::string>& devicePaths, std::int64_t lastScanBaseline) {
            if (devicePaths.empty() || !m_scan.current(ticket)) {
              return;
            }
            beginScan(lastScanBaseline);
            refresh();
          });
        }
      });

  m_vpnActivation = std::make_unique<NmVpnActivation>(
      m_bus, NmVpnActivation::Hooks{
                 .failed = [this](const std::string& path, VpnFailureKind kind) { onVpnFailed(path, kind); },
                 .answered =
                     [this] {
                       m_emitOnNextRefresh = true;
                       refresh();
                     },
                 .cameUp =
                     [this](const std::string& path) {
                       m_vpnFailures.erase(path);
                       // NetworkManager answers at once; only now is its answer to the wish to connect in.
                       if (auto asked = m_vpnTurnOns.extract(path); !asked.empty()) {
                         vpnWish(path).accepted(asked.mapped());
                       }
                       m_vpnKeeper.cameUp(path);
                     },
                 .unwanted = [this](const std::string& path) { deactivateConnectionsByProfilePaths({path}, "vpn"); },
                 .ended =
                     [this](const std::string& path, std::optional<VpnFailureKind> kind) {
                       if (kind.has_value()) {
                         m_vpnKeeper.ended(path);
                       } else {
                         m_vpnKeeper.userOff(path);
                       }
                       m_emitOnNextRefresh = true;
                       refresh();
                     },
                 .abandoned =
                     [this](const std::string& path) {
                       if (const auto wish = m_vpnWishes.find(path);
                           wish != m_vpnWishes.end() && wish->second.wanted() == true) {
                         wish->second.reset();
                       }
                     },
             }
  );
  m_vpnSetup = std::make_unique<NmVpnSetup>(
      m_bus, *m_vpnActivation,
      NmVpnSetup::Hooks{
          .online = [this] { return m_state.connected; },
          .changed =
              [this] {
                m_emitOnNextRefresh = true;
                refresh();
              },
          .connections = [this]() -> const std::vector<VpnConnectionInfo>& { return m_vpnConnections; },
      }
  );

  requestRebind();
  requestScan();
}

void NetworkManagerService::detach() {
  if (m_nm == nullptr) {
    return;
  }
  // A new NetworkManager instance numbers its objects afresh, and replies still in flight from the old
  // one must not land in the new state: expire them together with every proxy and cached path.
  m_lifetimeToken = std::make_shared<int>(0);
  m_nm.reset();
  m_vpnSetup.reset();
  m_vpnActivation.reset();
  m_vpnKeeper.forgetAll();
  m_activeConnection.reset();
  m_activeDevice.reset();
  m_activeAp.reset();
  m_wifiDevices.clear();
  m_vpnActiveWatchers.clear();
  for (const auto& [activePath, pending] : m_pendingApActivations) {
    (void)activePath;
    discardStoredCertificates(pending->attempt.storedFiles);
  }
  m_pendingApActivations.clear();
  m_retiredApActivations.clear();
  m_activeConnectionPath.clear();
  m_activeDevicePath.clear();
  m_activeApPath.clear();
  m_accessPoints.clear();
  m_vpnConnections.clear();
  m_vpnFailures.clear();
  m_savedSsids.clear();
  m_savedWiredConnectionPaths.clear();
  m_savedCellularConnectionPaths.clear();
  m_savedNetworks.clear();
  m_activatedProfiles.clear();
  m_refreshInFlight = false;
  m_refreshQueued = QueuedRefresh::None;
  m_rebindInFlight = false;
  m_rebindQueued = false;
  m_emitOnNextRefresh = false;
  m_anyVpnConnected = false;
  m_anyCellularActive = false;
  endScan();
  m_scanBaselineLastScan = 0;
  m_scan.cancel();
  m_pendingLocalWirelessEnabled.reset();
  m_vpnWishes.clear();
  m_vpnTurnOns.clear();

  const bool hadSnapshot = m_hasStateSnapshot;
  m_state = {};
  setJoinFailure(std::nullopt);
  m_hasStateSnapshot = false;
  const auto completions = std::exchange(m_pendingWirelessCompletions, {});
  for (const auto& completion : completions) {
    wirelessFailed();
    if (auto onComplete = std::move(*completion)) {
      onComplete(false);
    }
  }
  if (hadSnapshot && m_changeCallback) {
    m_changeCallback(m_state, NetworkChangeOrigin::External);
  }
}

NetworkManagerService::~NetworkManagerService() { m_lifetimeToken.reset(); }

void NetworkManagerService::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void NetworkManagerService::refresh() { runRefresh(true); }

void NetworkManagerService::runRefresh(bool full) {
  if (!available()) {
    return;
  }
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  if (m_refreshInFlight) {
    m_refreshQueued = std::max(m_refreshQueued, full ? QueuedRefresh::Full : QueuedRefresh::Partial);
    return;
  }
  m_refreshInFlight = true;

  auto pending = std::make_shared<PendingRefresh>();
  pending->capturedAps = m_accessPoints;
  pending->capturedVpns = m_vpnConnections;
  pending->capturedSaved = m_savedSsids;
  pending->capturedWired = m_savedWiredConnectionPaths;
  pending->capturedCellular = m_savedCellularConnectionPaths;
  pending->capturedNetworks = m_savedNetworks;
  pending->pendingOps = full ? 3 : 1;

  // Must stay local: `pending` must not own a callback that captures `pending`, or the refresh
  // state cannot be freed when the completion path is skipped (e.g. lifetime expiry).
  auto onAllComplete = [this, pending, lifetimeToken] {
    if (lifetimeToken.expired()) {
      return;
    }
    readStateAsync([this, pending, lifetimeToken](NetworkState next) {
      if (lifetimeToken.expired()) {
        return;
      }
      // Read at landing: a join started while the read was in flight has already cleared the old failure.
      next.joinFailure = m_joinFailure;
      if (next.vpn != VpnState::Up && std::ranges::any_of(m_vpnConnections, &VpnConnectionInfo::dropped)) {
        next.vpn = VpnState::Dropped;
      }
      const bool apsChanged = pending->capturedAps != m_accessPoints;
      const bool vpnsChanged = pending->capturedVpns != m_vpnConnections;
      const bool savedChanged = pending->capturedSaved != m_savedSsids;
      const bool wiredChanged = pending->capturedWired != m_savedWiredConnectionPaths;
      const bool cellularChanged = pending->capturedCellular != m_savedCellularConnectionPaths;
      for (SavedNetwork& network : m_savedNetworks) {
        const auto active = m_activatedProfiles.find(network.path);
        network.primary = active != m_activatedProfiles.end() && active->second == m_activeConnectionPath;
      }
      const bool networksChanged = pending->capturedNetworks != m_savedNetworks;
      const bool stateChanged = next != m_state;
      const bool firstSnapshot = !m_hasStateSnapshot;
      const bool wirelessEnabledChanged = next.wirelessEnabled != m_state.wirelessEnabled;
      const NetworkChangeOrigin origin = wirelessEnabledChanged
          ? consumeWirelessEnabledChangeOrigin(next.wirelessEnabled)
          : NetworkChangeOrigin::External;
      // User actions force an emit so the UI always observes their completion,
      // even when the resulting state is unchanged (e.g. a failed activation).
      const bool forceEmit = m_emitOnNextRefresh;
      m_emitOnNextRefresh = false;
      m_state = std::move(next);
      m_hasStateSnapshot = true;
      m_vpnKeeper.setLink(vpnLink());
      if ((firstSnapshot
           || stateChanged
           || apsChanged
           || vpnsChanged
           || savedChanged
           || wiredChanged
           || cellularChanged
           || networksChanged
           || forceEmit)
          && m_changeCallback) {
        m_changeCallback(m_state, origin);
      }
      // Async reply context: safe to drop retired activation proxies here.
      m_retiredApActivations.clear();

      m_refreshInFlight = false;
      if (const QueuedRefresh queued = std::exchange(m_refreshQueued, QueuedRefresh::None);
          queued != QueuedRefresh::None) {
        runRefresh(queued == QueuedRefresh::Full);
      }
    });
  };

  auto onOpComplete = [pending, lifetimeToken, onAllComplete] {
    if (lifetimeToken.expired()) {
      return;
    }
    if (--pending->pendingOps == 0) {
      onAllComplete();
    }
  };

  refreshAccessPoints(onOpComplete);
  if (full) {
    refreshVpnAndActiveConnections(onOpComplete);
    refreshSavedConnections(onOpComplete);
  }
}

void NetworkManagerService::requestScan() {
  if (!available()) {
    return;
  }
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  const LatestRequest::Ticket ticket = m_scan.begin();
  collectWifiDevices([this, lifetimeToken,
                      ticket](const std::vector<std::string>& devicePaths, std::int64_t lastScanBaseline) {
    if (!m_scan.current(ticket)) {
      return;
    }
    auto scanStarted = std::make_shared<bool>(false);
    for (const auto& devicePath : devicePaths) {
      try {
        const std::map<std::string, sdbus::Variant> options;
        system1Network()
            .callMethodAsync("RequestScan")
            .onInterface(kSystem1NetworkInterface)
            .withArguments(sdbus::ObjectPath{devicePath}, options)
            .uponReplyInvoke([this, lifetimeToken, devicePath, lastScanBaseline, ticket,
                              scanStarted](std::optional<sdbus::Error> err) {
              if (lifetimeToken.expired() || !m_scan.current(ticket)) {
                return;
              }
              if (err.has_value()) {
                kLog.debug("RequestScan failed on {}: {}", devicePath, PrivateQuotes{err->what()});
                return;
              }
              if (!*scanStarted) {
                *scanStarted = true;
                beginScan(lastScanBaseline);
                refresh();
              }
            });
      } catch (const sdbus::Error& e) {
        kLog.debug("RequestScan dispatch failed on {}: {}", devicePath, PrivateQuotes{e.what()});
      }
    }
  });
}

void NetworkManagerService::checkInternet() {
  if (!available() || !m_state.connected) {
    return;
  }
  try {
    m_nm->callMethodAsync("CheckConnectivity")
        .onInterface(kNmInterface)
        .uponReplyInvoke([](std::optional<sdbus::Error> err, std::uint32_t /*connectivity*/) {
          if (err.has_value()) {
            kLog.debug("CheckConnectivity failed: {}", PrivateQuotes{err->what()});
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("CheckConnectivity dispatch failed: {}", PrivateQuotes{e.what()});
  }
}

bool NetworkManagerService::activateAccessPoint(const AccessPointInfo& ap) {
  if (ap.devicePath.empty() || ap.path.empty()) {
    return false;
  }
  if (ap.active) {
    return true;
  }
  ++m_wifiChoice;

  // Only try ActivateConnection("/") when we actually have a saved profile for
  // this SSID — NM matches by best fit, and a stray saved connection (e.g. for
  // another device, or a profile we thought was forgotten) would otherwise be
  // silently reused with whatever PSK it carries. When there is no saved
  // profile we create a temporary profile below. Secured new networks must use
  // the psk overload so the current connection is not torn down just to ask for
  // credentials.
  if (hasSavedConnection(ap.ssid)) {
    clearJoinFailure(ap.ssid);
    const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
    try {
      m_nm->callMethodAsync("ActivateConnection")
          .onInterface(kNmInterface)
          .withArguments(sdbus::ObjectPath{"/"}, sdbus::ObjectPath{ap.devicePath}, sdbus::ObjectPath{ap.path})
          .uponReplyInvoke([this, lifetimeToken,
                            ap](std::optional<sdbus::Error> err, const sdbus::ObjectPath& activePath) {
            if (lifetimeToken.expired()) {
              return;
            }
            if (err.has_value()) {
              kLog.debug("ActivateConnection(/) failed for ssid={}: {}; trying AddAndActivate", Private{ap.ssid}, PrivateQuotes{err->what()});
              if (!ap.requiresCredentials()) {
                addAndActivateAccessPoint(ap, std::nullopt, nullptr, JoinAttempt{});
              } else {
                failJoinRequest(ap.ssid, JoinAttempt{}, *err);
              }
              return;
            }
            kLog.info("activating ap ssid={} active={}", Private{ap.ssid}, std::string(activePath));
            // The saved profile is not ours to persist or delete; watch only to report failure.
            watchPendingAccessPointActivation(ap.ssid, ap.devicePath, std::string(), activePath, JoinAttempt{});
            m_emitOnNextRefresh = true;
            refresh();
          });
      return true;
    } catch (const sdbus::Error& e) {
      kLog.debug("ActivateConnection(/) dispatch failed for ssid={}: {}", Private{ap.ssid}, PrivateQuotes{e.what()});
    }
  }

  if (ap.requiresCredentials()) {
    return false;
  }
  return addAndActivateAccessPoint(ap, std::nullopt, nullptr, JoinAttempt{});
}

bool NetworkManagerService::activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) {
  if (ap.devicePath.empty() || ap.path.empty()) {
    return false;
  }
  if (ap.active) {
    return true;
  }
  if (ap.requiresCredentials() && psk.empty()) {
    return false;
  }
  // An 802.1X AP has no pre-shared key to accept. Falling through would build a
  // wpa-eap profile carrying a "psk", which NM rejects and which reads to the
  // user as a wrong password.
  if (ap.isEnterprise()) {
    kLog.warn("ssid={} needs 802.1X credentials, not a pre-shared key", Private{ap.ssid});
    return false;
  }
  ++m_wifiChoice;
  return addAndActivateAccessPoint(ap, psk, nullptr, JoinAttempt{});
}

bool NetworkManagerService::activateEnterpriseAccessPoint(
    const AccessPointInfo& ap, const network_enterprise::EnterpriseCredentials& credentials
) {
  if (ap.devicePath.empty() || ap.path.empty()) {
    return false;
  }
  if (ap.active) {
    return true;
  }
  if (!ap.isEnterprise()) {
    kLog.warn("enterprise activation requested for non-802.1X ssid={}", Private{ap.ssid});
    return false;
  }
  const bool certificate = credentials.eap == network_enterprise::EapMethod::Tls;
  if (certificate ? !network_enterprise::certAuthUsable(ap.keyManagement)
                  : !network_enterprise::passwordAuthUsable(ap.keyManagement)) {
    kLog.warn("ssid={} cannot be joined with eap={}", Private{ap.ssid}, network_enterprise::eapName(credentials.eap));
    return false;
  }
  const auto problem = network_enterprise::validate(credentials);
  if (problem != network_enterprise::Validation::Ok) {
    kLog.warn("enterprise credentials rejected for ssid={} reason={}", Private{ap.ssid}, static_cast<std::uint32_t>(problem));
    return false;
  }
  ++m_wifiChoice;
  JoinAttempt attempt;
  attempt.method = credentials.eap;
  attempt.systemStore = credentials.trustedServerCert.empty() && credentials.caCertPath.empty();
  const bool anyFile = certificate || !credentials.trustedServerCert.empty() || !credentials.caCertPath.empty();
  if (anyFile) {
    joinWithCertificates(ap, credentials, std::move(attempt));
    return true;
  }
  return addAndActivateAccessPoint(ap, std::nullopt, &credentials, std::move(attempt));
}

bool NetworkManagerService::joinHiddenNetwork(const std::string& ssid, HiddenSecurity security, const std::string& psk) {
  if (!available() || ssid.empty() || m_wifiDevices.empty()) {
    return false;
  }
  const bool password = security == HiddenSecurity::Password;
  if (password && psk.empty()) {
    return false;
  }
  const std::string& devicePath =
      m_wifiDevices.contains(m_activeDevicePath) ? m_activeDevicePath : m_wifiDevices.begin()->first;
  ++m_wifiChoice;
  clearJoinFailure(ssid);
  ConnectionSettings settings;
  settings["802-11-wireless"]["ssid"] = sdbus::Variant{std::vector<std::uint8_t>(ssid.begin(), ssid.end())};
  settings["802-11-wireless"]["mode"] = sdbus::Variant{std::string("infrastructure")};
  settings["802-11-wireless"]["hidden"] = sdbus::Variant{true};
  if (password) {
    settings["802-11-wireless-security"]["key-mgmt"] = sdbus::Variant{std::string("wpa-psk")};
    settings["802-11-wireless-security"]["psk"] = sdbus::Variant{psk};
  }
  return dispatchAddAndActivate(settings, devicePath, "/", ssid, JoinAttempt{});
}

void NetworkManagerService::joinWithCertificates(
    const AccessPointInfo& ap, const network_enterprise::EnterpriseCredentials& credentials, JoinAttempt attempt
) {
  clearJoinFailure(ap.ssid);
  // The caller's choices are gone when this returns.
  const auto chosen = std::make_shared<const network_enterprise::EnterpriseCredentials>(copyOf(credentials));
  const auto stored = std::make_shared<std::optional<StoredCertificates>>();
  andromeda::runFileOpAsync(
      [chosen, stored] {
        *stored = storeCertificates(*chosen);
        return stored->has_value();
      },
      [this, lifetimeToken = std::weak_ptr<int>(m_lifetimeToken), choice = m_wifiChoice, ap, chosen, stored,
       attempt = std::move(attempt)](bool ok) mutable {
        if (lifetimeToken.expired() || choice != m_wifiChoice) {
          if (stored->has_value()) {
            discardStoredCertificates((*stored)->files);
          }
          return;
        }
        if (!ok) {
          setJoinFailure(JoinFailure{ap.ssid, chosen->eap, JoinFailureKind::BadCertificate});
        } else {
          attempt.storedPaths = std::move((*stored)->paths);
          attempt.storedFiles = std::move((*stored)->files);
          if (addAndActivateAccessPoint(ap, std::nullopt, chosen.get(), std::move(attempt))) {
            return;
          }
          if (!m_joinFailure.has_value() || m_joinFailure->ssid != ap.ssid) {
            setJoinFailure(JoinFailure{ap.ssid, chosen->eap, JoinFailureKind::Other});
          }
        }
        m_emitOnNextRefresh = true;
        refresh();
      }
  );
}

bool NetworkManagerService::addAndActivateAccessPoint(
    const AccessPointInfo& ap, std::optional<std::string_view> psk,
    const network_enterprise::EnterpriseCredentials* credentials, JoinAttempt attempt
) {
  if (!available()) {
    discardStoredCertificates(attempt.storedFiles);
    return false;
  }
  clearJoinFailure(ap.ssid);
  ConnectionSettings settings;
  if (ap.secured) {
    // Minimal secured-wifi settings — NM fills in ssid from the specific_object.
    // OWE uses key-mgmt owe with no psk (Enhanced Open is passwordless).
    settings["802-11-wireless-security"]["key-mgmt"] =
        sdbus::Variant{std::string(network_manager_security::keyManagementName(ap.keyManagement))};
    if (psk.has_value() && ap.keyManagement != network_manager_security::KeyManagement::Owe) {
      settings["802-11-wireless-security"]["psk"] = sdbus::Variant{std::string(*psk)};
    }
    if (credentials != nullptr) {
      // PMF is left to NM: it negotiates what the AP requires, and pinning a value
      // here would only be a guess about the other end.
      const auto eap = attempt.storedPaths.has_value()
          ? network_enterprise::buildEapSetting(*credentials, *attempt.storedPaths)
          : network_enterprise::buildEapSetting(*credentials);
      auto& eapSettings = settings["802-1x"];
      eapSettings["eap"] = sdbus::Variant{eap.eap};
      eapSettings["identity"] = sdbus::Variant{eap.identity};
      if (!eap.phase2Auth.empty()) {
        eapSettings["phase2-auth"] = sdbus::Variant{eap.phase2Auth};
      }
      if (credentials->eap == network_enterprise::EapMethod::Tls) {
        eapSettings["client-cert"] = sdbus::Variant{eap.clientCert};
        eapSettings["private-key"] = sdbus::Variant{eap.privateKey};
        if (!eap.privateKeyPassword.empty()) {
          eapSettings["private-key-password"] = sdbus::Variant{std::string(eap.privateKeyPassword)};
        }
      } else {
        eapSettings["password"] = sdbus::Variant{std::string(eap.password)};
      }
      if (!eap.anonymousIdentity.empty()) {
        eapSettings["anonymous-identity"] = sdbus::Variant{eap.anonymousIdentity};
      }
      // The two trust anchors are mutually exclusive: a pinned file replaces the
      // system store rather than adding to it.
      if (eap.systemCaCerts) {
        eapSettings["system-ca-certs"] = sdbus::Variant{true};
      } else {
        eapSettings["ca-cert"] = sdbus::Variant{eap.caCert};
      }
      if (!eap.domainSuffixMatch.empty()) {
        eapSettings["domain-suffix-match"] = sdbus::Variant{eap.domainSuffixMatch};
      }
    }
  }
  return dispatchAddAndActivate(settings, ap.devicePath, ap.path, ap.ssid, attempt);
}

bool NetworkManagerService::dispatchAddAndActivate(
    const ConnectionSettings& settings, const std::string& devicePathText, const std::string& specificObject,
    const std::string& ssid, const JoinAttempt& attempt
) {
  const sdbus::ObjectPath devicePath{devicePathText};
  const sdbus::ObjectPath apPath{specificObject};
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;

  auto onActivated = [this, ssid, devicePath, attempt](const std::string& connectionPath, const std::string& activePath) {
    kLog.info("add+activate ap ssid={} conn={} active={}", Private{ssid}, connectionPath, activePath);
    watchPendingAccessPointActivation(ssid, devicePath, connectionPath, activePath, attempt);
    m_emitOnNextRefresh = true;
    refresh();
  };

  auto fallback = [this, lifetimeToken, settings, devicePath, apPath, ssid, onActivated, attempt] {
    try {
      m_nm->callMethodAsync("AddAndActivateConnection")
          .onInterface(kNmInterface)
          .withArguments(settings, devicePath, apPath)
          .uponReplyInvoke([this, lifetimeToken, ssid, onActivated, attempt](
                               std::optional<sdbus::Error> err, const sdbus::ObjectPath& connectionPath,
                               const sdbus::ObjectPath& activePath
                           ) {
            if (lifetimeToken.expired()) {
              return;
            }
            if (err.has_value()) {
              kLog.warn("AddAndActivateConnection failed ssid={} err={}", Private{ssid}, PrivateQuotes{err->what()});
              failJoinRequest(ssid, attempt, *err);
              return;
            }
            onActivated(connectionPath, activePath);
          });
    } catch (const sdbus::Error& e) {
      kLog.warn("AddAndActivateConnection dispatch failed ssid={} err={}", Private{ssid}, PrivateQuotes{e.what()});
      failJoinRequest(ssid, attempt, e);
    }
  };

  try {
    const VariantMap options{{"persist", sdbus::Variant{std::string("memory")}}};
    m_nm->callMethodAsync("AddAndActivateConnection2")
        .onInterface(kNmInterface)
        .withArguments(settings, devicePath, apPath, options)
        .uponReplyInvoke([this, lifetimeToken, ssid, onActivated, fallback, attempt](
                             std::optional<sdbus::Error> err, const sdbus::ObjectPath& connectionPath,
                             const sdbus::ObjectPath& activePath, const VariantMap& /*result*/
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            if (err->getName() == sdbus::Error::Name{"org.freedesktop.DBus.Error.UnknownMethod"}) {
              kLog.debug(
                  "AddAndActivateConnection2 unavailable for ssid={}; falling back to AddAndActivateConnection", Private{ssid}
              );
              fallback();
            } else {
              kLog.warn("AddAndActivateConnection2 failed ssid={} err={}", Private{ssid}, PrivateQuotes{err->what()});
              failJoinRequest(ssid, attempt, *err);
            }
            return;
          }
          onActivated(connectionPath, activePath);
        });
    return true;
  } catch (const sdbus::Error& e) {
    kLog.warn("AddAndActivateConnection2 dispatch failed ssid={} err={}", Private{ssid}, PrivateQuotes{e.what()});
    failJoinRequest(ssid, attempt, e);
    return false;
  }
}

void NetworkManagerService::watchPendingAccessPointActivation(
    const std::string& ssid, const std::string& devicePath, const std::string& connectionPath,
    const std::string& activePath, JoinAttempt attempt
) {
  if (activePath.empty() || activePath == "/") {
    discardStoredCertificates(attempt.storedFiles);
    return;
  }
  try {
    auto pending = std::make_unique<PendingAccessPointActivation>();
    pending->ssid = ssid;
    pending->connectionPath = connectionPath;
    pending->attempt = attempt;
    pending->attempt.devicePath = devicePath;
    pending->activeProxy = sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{activePath});
    pending->deviceProxy = sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{devicePath});

    const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
    pending->deviceProxy->uponSignal("StateChanged")
        .onInterface(kNmDeviceInterface)
        .call([this, lifetimeToken,
               activePath](std::uint32_t newState, std::uint32_t /*oldState*/, std::uint32_t reason) {
          if (lifetimeToken.expired() || newState != kNmDeviceStateFailed) {
            return;
          }
          auto it = m_pendingApActivations.find(activePath);
          if (it != m_pendingApActivations.end()) {
            it->second->failureReason = reason;
          }
        });

    pending->activeProxy->uponSignal("PropertiesChanged")
        .onInterface(kPropertiesInterface)
        .call([this, lifetimeToken, activePath](
                  const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                  const std::vector<std::string>& /*invalidatedProperties*/
              ) {
          if (lifetimeToken.expired() || interfaceName != kNmActiveConnectionInterface) {
            return;
          }
          auto stateIt = changedProperties.find("State");
          if (stateIt == changedProperties.end()) {
            return;
          }
          try {
            handlePendingAccessPointActivationState(activePath, stateIt->second.get<std::uint32_t>());
          } catch (const sdbus::Error&) {
          }
        });

    auto* activeProxy = pending->activeProxy.get();
    m_pendingApActivations[activePath] = std::move(pending);
    activeProxy->callMethodAsync("Get")
        .onInterface(kPropertiesInterface)
        .withArguments(kNmActiveConnectionInterface, "State")
        .uponReplyInvoke([this, lifetimeToken,
                          activePath](
                             std::optional<sdbus::Error> err, // NOLINT(performance-unnecessary-value-param)
                             const sdbus::Variant& value
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            // It ended before the watch above was there, so neither its end nor the reason was heard.
            if (objectGone(*err)) {
              if (const auto it = m_pendingApActivations.find(activePath);
                  it != m_pendingApActivations.end() && !it->second->failureReason.has_value()) {
                it->second->failureReason = kNmDeviceReasonUnknown;
              }
              handlePendingAccessPointActivationState(activePath, kNmActiveConnectionStateDeactivated);
            }
            return;
          }
          try {
            handlePendingAccessPointActivationState(activePath, value.get<std::uint32_t>());
          } catch (const sdbus::Error&) {
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("pending ap activation watch failed ssid={} active={}: {}", Private{ssid}, activePath, PrivateQuotes{e.what()});
    if (!m_pendingApActivations.contains(activePath)) {
      discardStoredCertificates(attempt.storedFiles);
    }
  }
}

void NetworkManagerService::handlePendingAccessPointActivationState(
    const std::string& activePath, std::uint32_t state
) {
  auto it = m_pendingApActivations.find(activePath);
  if (it == m_pendingApActivations.end()) {
    return;
  }
  if (state != kNmActiveConnectionStateActivated && state != kNmActiveConnectionStateDeactivated) {
    return;
  }
  const std::string ssid = it->second->ssid;
  const std::string connectionPath = it->second->connectionPath;
  const std::optional<std::uint32_t> failureReason = it->second->failureReason;
  const JoinAttempt attempt = it->second->attempt;
  // We may be inside this activation proxy's own signal/reply handler, so its
  // destruction is deferred to the next refresh completion.
  m_retiredApActivations.push_back(std::move(it->second));
  m_pendingApActivations.erase(it);
  if (state == kNmActiveConnectionStateActivated) {
    kLog.info("ap activation succeeded ssid={} conn={}", Private{ssid}, connectionPath);
    clearJoinFailure(ssid);
    persistConnectionToDisk(connectionPath, ssid);
    if (!connectionPath.empty() && connectionPath != "/") {
      deleteSavedProfiles(ssid, connectionPath);
    }
  } else {
    kLog.info("ap activation did not complete ssid={} conn={}", Private{ssid}, connectionPath);
    if (failureReason.has_value()) {
      kLog.warn("ap activation failed ssid={} device-reason={}", Private{ssid}, *failureReason);
      const JoinFailureKind kind = joinFailureKind(*failureReason);
      if (kind == JoinFailureKind::Rejected && attempt.method.has_value() && !attempt.devicePath.empty()) {
        publishRejectedJoin(ssid, attempt);
      } else {
        publishJoinFailure(JoinFailure{ssid, attempt.method, kind, std::nullopt});
      }
    }
    discardStoredCertificates(attempt.storedFiles);
    deleteUnsavedConnection(connectionPath, ssid);
  }
  refresh();
}

void NetworkManagerService::setJoinFailure(std::optional<JoinFailure> failure) {
  m_joinFailure = std::move(failure);
  m_joinFailureEpoch.advance();
}

void NetworkManagerService::publishJoinFailure(JoinFailure failure) {
  const std::string body = connectFailureBody(failure.kind);
  const std::string ssid = failure.ssid;
  setJoinFailure(std::move(failure));
  m_emitOnNextRefresh = true;
  tellJoinFailed(ssid, body);
}

void NetworkManagerService::tellJoinFailed(const std::string& ssid, std::string body) const {
  // A network out of the list, such as a hidden one, has no row to show it in.
  if (m_heldByPage && std::ranges::contains(m_accessPoints, ssid, &AccessPointInfo::ssid)) {
    return;
  }
  notifyConnectFailed(ssid, std::move(body));
}

void NetworkManagerService::publishRejectedJoin(const std::string& ssid, const JoinAttempt& attempt) {
  const LatestRequest::Ticket ticket = m_joinFailureEpoch.ticket();
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  const auto rejected = [this, lifetimeToken, ssid, attempt, ticket] {
    if (lifetimeToken.expired() || !m_joinFailureEpoch.current(ticket)) {
      return;
    }
    publishJoinFailure(JoinFailure{ssid, attempt.method, JoinFailureKind::Rejected, std::nullopt});
    refresh();
  };
  using ChainEntry = sdbus::Struct<std::uint32_t, std::string, std::vector<std::uint8_t>>;
  try {
    system1Network()
        .callMethodAsync("ServerCertificates")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(sdbus::ObjectPath{attempt.devicePath})
        .uponReplyInvoke([this, lifetimeToken, ssid, attempt, ticket, rejected](
                             std::optional<sdbus::Error> err, const std::string& seenSsid, const std::string& verdict,
                             const std::vector<ChainEntry>& chain
                         ) {
          if (lifetimeToken.expired() || !m_joinFailureEpoch.current(ticket)) {
            return;
          }
          if (err.has_value()) {
            kLog.debug("ServerCertificates failed for ssid={}: {}", Private{ssid}, PrivateQuotes{err->what()});
            rejected();
            return;
          }
          if (seenSsid != ssid || verdict.empty() || verdict == "success") {
            rejected();
            return;
          }
          kLog.info("ssid={} server certificate not accepted: {}", Private{ssid}, verdict);
          JoinFailure failure{ssid, attempt.method, JoinFailureKind::UntrustedServer, std::nullopt};
          if (attempt.systemStore && !chain.empty() && network_enterprise::unknownIssuerVerdict(verdict)) {
            const auto byDepth = [](const ChainEntry& a, const ChainEntry& b) {
              return std::get<0>(a) < std::get<0>(b);
            };
            const auto leaf = std::ranges::min_element(chain, byDepth);
            const auto anchor = std::ranges::max_element(chain, byDepth);
            failure.server = ServerChain{std::get<2>(*leaf), std::get<2>(*anchor), std::get<1>(*anchor)};
          }
          publishJoinFailure(std::move(failure));
          refresh();
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("ServerCertificates dispatch failed for ssid={}: {}", Private{ssid}, PrivateQuotes{e.what()});
    publishJoinFailure(JoinFailure{ssid, attempt.method, JoinFailureKind::Rejected, std::nullopt});
  }
}

void NetworkManagerService::clearJoinFailure(const std::string& ssid) {
  m_joinFailureEpoch.advance();
  if (m_joinFailure.has_value() && m_joinFailure->ssid == ssid) {
    setJoinFailure(std::nullopt);
  }
  if (m_state.joinFailure.has_value() && m_state.joinFailure->ssid == ssid) {
    m_state.joinFailure.reset();
  }
}

void NetworkManagerService::failJoinRequest(
    const std::string& ssid, const JoinAttempt& attempt, const sdbus::Error& err
) {
  discardStoredCertificates(attempt.storedFiles);
  const std::string& name = err.getName();
  setJoinFailure(JoinFailure{
      ssid, attempt.method,
      joinFailureKindForRequestError(name, attempt.method == network_enterprise::EapMethod::Tls)
  });
  tellJoinFailed(ssid, connectRequestErrorBody(err));
  m_emitOnNextRefresh = true;
  refresh();
}

void NetworkManagerService::persistConnectionToDisk(const std::string& connectionPath, const std::string& ssid) {
  if (connectionPath.empty() || connectionPath == "/") {
    return;
  }
  try {
    const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
    const ConnectionSettings settings;
    const VariantMap args;
    system1Network()
        .callMethodAsync("UpdateConnection")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(sdbus::ObjectPath{connectionPath}, settings, k_nmSettingsUpdate2FlagToDisk, args)
        .uponReplyInvoke([this, lifetimeToken, connectionPath,
                          ssid](std::optional<sdbus::Error> err, const VariantMap& /*result*/) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.warn("persist connection failed ssid={} conn={}: {}", Private{ssid}, connectionPath, PrivateQuotes{err->what()});
          } else {
            kLog.info("persisted connection ssid={} conn={}", Private{ssid}, connectionPath);
          }
          refresh();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("persist connection dispatch failed ssid={} conn={}: {}", Private{ssid}, connectionPath, PrivateQuotes{e.what()});
  }
}

void NetworkManagerService::deleteUnsavedConnection(const std::string& connectionPath, const std::string& ssid) {
  if (connectionPath.empty() || connectionPath == "/") {
    return;
  }
  try {
    const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
    system1Network()
        .callMethodAsync("DeleteConnection")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(sdbus::ObjectPath{connectionPath})
        .uponReplyInvoke([this, lifetimeToken, connectionPath, ssid](std::optional<sdbus::Error> err) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.warn("delete unsaved connection failed ssid={} conn={}: {}", Private{ssid}, connectionPath, PrivateQuotes{err->what()});
          } else {
            kLog.info("deleted unsaved connection ssid={} conn={}", Private{ssid}, connectionPath);
          }
          refresh();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("delete unsaved connection dispatch failed ssid={} conn={}: {}", Private{ssid}, connectionPath, PrivateQuotes{e.what()});
  }
}

bool NetworkManagerService::activateVpnConnection(const VpnConnectionInfo& vpn) {
  if (!available() || vpn.path.empty()) {
    return false;
  }
  m_vpnFailures.erase(vpn.path);
  m_vpnKeeper.userOn(vpn.path);
  Requested<bool>& wish = vpnWish(vpn.path);
  const auto ticket = wish.request(true);
  const bool sent = m_vpnActivation->activate(vpn.path);
  if (sent) {
    m_vpnTurnOns.insert_or_assign(vpn.path, ticket); // a password prompt may stand before it connects
  } else {
    wish.end(ticket);
  }
  publishVpnWish();
  return sent;
}

Requested<bool>& NetworkManagerService::vpnWish(const std::string& profilePath) {
  return m_vpnWishes.try_emplace(profilePath, [this] { publishVpnWish(); }).first->second;
}

void NetworkManagerService::publishVpnWish() {
  if (m_changeCallback) {
    m_changeCallback(m_state, NetworkChangeOrigin::External);
  }
}

void NetworkManagerService::onVpnFailed(const std::string& profilePath, VpnFailureKind kind) {
  if (const auto wish = m_vpnWishes.find(profilePath); wish != m_vpnWishes.end()) {
    wish->second.reset();
  }
  if (!m_vpnKeeper.failed(profilePath, kind)) {
    tellVpnFailed(profilePath, kind);
  } else if (!m_vpnKeeper.dropped(profilePath) && kind != VpnFailureKind::NoSecret) {
    m_vpnFailures[profilePath] = kind; // Only shown beside the VPN while the keeper goes on.
  }
  m_emitOnNextRefresh = true;
  refresh();
}

VpnKeeper::Link NetworkManagerService::vpnLink() const {
  VpnKeeper::Link link{.online = m_state.connected, .id = m_state.interfaceName + "\n" + m_state.ssid};
  if (m_state.connected && m_state.kind == NetworkConnectivity::Wireless) {
    const auto joined = std::ranges::find(m_accessPoints, m_state.ssid, &AccessPointInfo::ssid);
    link.openWifi = joined != m_accessPoints.end() && !joined->secured;
  }
  return link;
}

void NetworkManagerService::onVpnDropped(const std::string& profilePath) {
  if (const auto vpn = std::ranges::find(m_vpnConnections, profilePath, &VpnConnectionInfo::path);
      vpn != m_vpnConnections.end()) {
    service_notice::error(
        i18n::tr("notifications.internal.network"),
        i18n::tr("notifications.internal.vpn-dropped-title", "name", vpn->name),
        i18n::tr("notifications.internal.vpn-dropped"), NoticeTarget::SettingsPage{"network"}
    );
  }
}

void NetworkManagerService::tellVpnFailed(const std::string& profilePath, VpnFailureKind kind) {
  const auto vpn = std::ranges::find(m_vpnConnections, profilePath, &VpnConnectionInfo::path);
  // NoSecret: the user closed the password prompt, so there is nothing to tell.
  if (vpn != m_vpnConnections.end() && kind != VpnFailureKind::NoSecret) {
    m_vpnFailures[profilePath] = kind;
    service_notice::error(
        i18n::tr("notifications.internal.network"),
        i18n::tr("notifications.internal.vpn-connect-failed-title", "name", vpn->name), vpnFailureBody(kind),
        NoticeTarget::SettingsPage{"network"}
    );
  }
}

bool NetworkManagerService::deactivateVpnConnection(const VpnConnectionInfo& vpn) {
  if (vpn.path.empty()) {
    return false;
  }
  m_vpnKeeper.userOff(vpn.path);
  if (m_vpnActivation != nullptr) {
    m_vpnActivation->turnOff(vpn.path);
  }
  if (!available()) {
    return false;
  }
  Requested<bool>& wish = vpnWish(vpn.path);
  const auto ticket = wish.request(false);
  const bool sent = deactivateConnectionsByProfilePaths({vpn.path}, "vpn");
  if (sent) {
    wish.accepted(ticket);
  } else {
    wish.end(ticket);
  }
  publishVpnWish();
  return sent;
}

bool NetworkManagerService::deactivateCellularConnection() {
  if (m_savedCellularConnectionPaths.empty()) {
    return false;
  }
  const std::set<std::string> profilePaths(
      m_savedCellularConnectionPaths.begin(), m_savedCellularConnectionPaths.end()
  );
  return deactivateConnectionsByProfilePaths(profilePaths, "cellular");
}

bool NetworkManagerService::deactivateConnectionsByProfilePaths(
    const std::set<std::string>& profilePaths, std::string_view kindTag
) {
  if (!available()) {
    return false;
  }
  const std::string tag{kindTag};
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    m_nm->callMethodAsync("Get")
        .onInterface(kPropertiesInterface)
        .withArguments(kNmInterface, "ActiveConnections")
        .uponReplyInvoke([this, lifetimeToken, profilePaths,
                          tag](
                             std::optional<sdbus::Error> err, // NOLINT(performance-unnecessary-value-param)
                             const sdbus::Variant& activeListValue
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          std::vector<sdbus::ObjectPath> activePaths;
          if (!err.has_value()) {
            try {
              activePaths = activeListValue.get<std::vector<sdbus::ObjectPath>>();
            } catch (const sdbus::Error&) {
            }
          }
          if (activePaths.empty()) {
            kLog.debug("DeactivateConnection({}): no active connections", tag);
            m_emitOnNextRefresh = true;
            refresh();
            return;
          }

          auto lookup = std::make_shared<DeactivateLookup>();
          lookup->pending = static_cast<int>(activePaths.size());

          auto onLookupComplete = [this, lifetimeToken, lookup, tag] {
            if (lifetimeToken.expired()) {
              return;
            }
            if (--lookup->pending == 0 && !lookup->dispatched) {
              kLog.debug("DeactivateConnection({}): no matching active connection", tag);
              m_emitOnNextRefresh = true;
              refresh();
            }
          };

          for (const auto& activePath : activePaths) {
            try {
              auto active =
                  std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, activePath));
              const std::string activePathStr{activePath};
              active->callMethodAsync("GetAll")
                  .onInterface(kPropertiesInterface)
                  .withArguments(kNmActiveConnectionInterface)
                  .uponReplyInvoke(
                      [this, lifetimeToken, active, lookup, activePathStr, profilePaths, tag, onLookupComplete](
                          std::optional<sdbus::Error> getAllErr, // NOLINT(performance-unnecessary-value-param)
                          std::map<std::string, sdbus::Variant> properties
                      ) {
                        if (lifetimeToken.expired()) {
                          return;
                        }
                        if (!getAllErr.has_value() && !lookup->dispatched) {
                          std::string profilePath;
                          if (auto connIt = properties.find("Connection"); connIt != properties.end()) {
                            try {
                              profilePath = connIt->second.get<sdbus::ObjectPath>();
                            } catch (const sdbus::Error&) {
                            }
                          }
                          std::uint32_t state = 0U;
                          if (auto stateIt = properties.find("State"); stateIt != properties.end()) {
                            try {
                              state = stateIt->second.get<std::uint32_t>();
                            } catch (const sdbus::Error&) {
                            }
                          }
                          // Also abort a connection stuck activating, otherwise a
                          // connection that lost its link can never be turned off
                          // from the UI.
                          const bool deactivatable =
                              state == kNmActiveConnectionStateActivated || state == kNmActiveConnectionStateActivating;
                          if (profilePaths.contains(profilePath) && deactivatable) {
                            lookup->dispatched = true;
                            try {
                              system1Network()
                                  .callMethodAsync("DeactivateConnection")
                                  .onInterface(kSystem1NetworkInterface)
                                  .withArguments(sdbus::ObjectPath{activePathStr})
                                  .uponReplyInvoke([this, lifetimeToken, activePathStr,
                                                    tag](std::optional<sdbus::Error> deactivateErr) {
                                    if (lifetimeToken.expired()) {
                                      return;
                                    }
                                    if (deactivateErr.has_value()) {
                                      kLog.warn(
                                          "DeactivateConnection({}) failed active={}: {}", tag, activePathStr,
                                          PrivateQuotes{deactivateErr->what()}
                                      );
                                    } else {
                                      kLog.info("deactivated {} connection active={}", tag, activePathStr);
                                    }
                                    m_emitOnNextRefresh = true;
                                    refresh();
                                  });
                            } catch (const sdbus::Error& e) {
                              kLog.warn(
                                  "DeactivateConnection({}) dispatch failed active={}: {}", tag, activePathStr, PrivateQuotes{e.what()}
                              );
                            }
                          }
                        }
                        onLookupComplete();
                      }
                  );
            } catch (const sdbus::Error&) {
              onLookupComplete();
            }
          }
        });
    return true;
  } catch (const sdbus::Error& e) {
    kLog.warn("DeactivateConnection({}) lookup dispatch failed: {}", tag, PrivateQuotes{e.what()});
    return false;
  }
}

bool NetworkManagerService::canActivateWiredConnection() const noexcept { return !m_savedWiredConnectionPaths.empty(); }

bool NetworkManagerService::activateWiredConnection() {
  if (m_state.kind == NetworkConnectivity::Wired && m_state.connected) {
    return true;
  }
  if (m_savedWiredConnectionPaths.empty()) {
    return false;
  }
  // The saved list is sorted by object path, which says nothing about which
  // profile can actually activate — try each in turn until one succeeds.
  auto candidates = std::make_shared<std::vector<std::string>>(m_savedWiredConnectionPaths);
  tryActivateWiredConnection(candidates, 0);
  return true;
}

void NetworkManagerService::tryActivateWiredConnection(
    const std::shared_ptr<std::vector<std::string>>& candidates, std::size_t index
) {
  if (index >= candidates->size()) {
    kLog.warn("ActivateConnection(wired) failed for all {} saved profiles", candidates->size());
    m_emitOnNextRefresh = true;
    refresh();
    return;
  }
  const std::string connectionPath = (*candidates)[index];
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    m_nm->callMethodAsync("ActivateConnection")
        .onInterface(kNmInterface)
        .withArguments(sdbus::ObjectPath{connectionPath}, sdbus::ObjectPath{"/"}, sdbus::ObjectPath{"/"})
        .uponReplyInvoke([this, lifetimeToken, candidates, index,
                          connectionPath](std::optional<sdbus::Error> err, sdbus::ObjectPath activePath) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            // Typical error: "no suitable device" for a profile whose NIC is absent.
            kLog.warn("ActivateConnection(wired) failed path={}: {}", connectionPath, PrivateQuotes{err->what()});
            tryActivateWiredConnection(candidates, index + 1);
            return;
          }
          kLog.info(
              "activating wired connection path={} active={}", connectionPath, std::string(std::move(activePath))
          );
          m_emitOnNextRefresh = true;
          requestRebind();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("ActivateConnection(wired) dispatch failed path={}: {}", connectionPath, PrivateQuotes{e.what()});
    tryActivateWiredConnection(candidates, index + 1);
  }
}

bool NetworkManagerService::canActivateCellularConnection() const noexcept {
  return !m_savedCellularConnectionPaths.empty();
}

bool NetworkManagerService::activateCellularConnection() {
  if (m_state.cellularActive) {
    return true;
  }
  if (m_savedCellularConnectionPaths.empty()) {
    return false;
  }
  // NM enables the modem as part of gsm activation, so this alone is enough to
  // go from modem-off to connected. Same candidate-walk as wired: object-path
  // order says nothing about which profile can actually activate.
  auto candidates = std::make_shared<std::vector<std::string>>(m_savedCellularConnectionPaths);
  tryActivateCellularConnection(candidates, 0);
  return true;
}

void NetworkManagerService::tryActivateCellularConnection(
    const std::shared_ptr<std::vector<std::string>>& candidates, std::size_t index
) {
  if (index >= candidates->size()) {
    kLog.warn("ActivateConnection(cellular) failed for all {} saved profiles", candidates->size());
    m_emitOnNextRefresh = true;
    refresh();
    return;
  }
  const std::string connectionPath = (*candidates)[index];
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    m_nm->callMethodAsync("ActivateConnection")
        .onInterface(kNmInterface)
        .withArguments(sdbus::ObjectPath{connectionPath}, sdbus::ObjectPath{"/"}, sdbus::ObjectPath{"/"})
        .uponReplyInvoke([this, lifetimeToken, candidates, index,
                          connectionPath](std::optional<sdbus::Error> err, sdbus::ObjectPath activePath) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.warn("ActivateConnection(cellular) failed path={}: {}", connectionPath, PrivateQuotes{err->what()});
            tryActivateCellularConnection(candidates, index + 1);
            return;
          }
          kLog.info(
              "activating cellular connection path={} active={}", connectionPath, std::string(std::move(activePath))
          );
          m_emitOnNextRefresh = true;
          requestRebind();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("ActivateConnection(cellular) dispatch failed path={}: {}", connectionPath, PrivateQuotes{e.what()});
    tryActivateCellularConnection(candidates, index + 1);
  }
}

void NetworkManagerService::setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete) {
  if (!available()) {
    wirelessFailed();
    if (onComplete) {
      onComplete(false);
    }
    return;
  }
  if (enabled) {
    const RfkillSwitchResult rfkillResult = setRfkillSoftBlocked(RfkillDeviceType::Wlan, false);
    if (rfkillResult.hardBlocked) {
      kLog.warn("setWirelessEnabled: wlan rfkill reports a hard block");
    }
    if (!rfkillResult.success) {
      kLog.warn("setWirelessEnabled: rfkill unblock failed ({}), trying NetworkManager anyway", rfkillResult.detail);
    }
  }
  if (enabled != m_state.wirelessEnabled) {
    m_pendingLocalWirelessEnabled = enabled;
  }
  if (!enabled) {
    ++m_wifiChoice;
  }
  auto completion = std::make_shared<WirelessEnabledCompletion>(std::move(onComplete));
  m_pendingWirelessCompletions.push_back(completion);
  auto complete = [this, completion](bool success) {
    auto callback = std::move(*completion);
    std::erase(m_pendingWirelessCompletions, completion);
    if (callback) {
      callback(success);
    }
  };
  // Async: the write is polkit-gated; a sync call can block the main loop
  // while authorization is pending.
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    system1Network()
        .callMethodAsync("SetWirelessEnabled")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(enabled)
        .uponReplyInvoke([this, lifetimeToken, enabled, complete](std::optional<sdbus::Error> err) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            if (m_pendingLocalWirelessEnabled == enabled) {
              m_pendingLocalWirelessEnabled.reset();
            }
            kLog.warn("WirelessEnabled write failed: {}", PrivateQuotes{err->what()});
            wirelessFailed(err->getName());
            complete(false);
            return;
          }
          m_emitOnNextRefresh = true;
          refresh();
          complete(true);
        });
  } catch (const sdbus::Error& e) {
    if (m_pendingLocalWirelessEnabled == enabled) {
      m_pendingLocalWirelessEnabled.reset();
    }
    kLog.warn("WirelessEnabled write dispatch failed: {}", PrivateQuotes{e.what()});
    wirelessFailed(e.getName());
    complete(false);
  }
}

void NetworkManagerService::disconnect() {
  ++m_wifiChoice;
  if (deactivateWiredConnection()) {
    return;
  }
  if (m_activeConnectionPath.empty() || m_activeConnectionPath == "/") {
    return;
  }
  // Async: DeactivateConnection on a system-owned profile is gated by polkit,
  // and a sync call would freeze the main loop while the polkit agent prompts
  // (or while polkit waits for an agent to register).
  const std::string activePath = m_activeConnectionPath;
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    system1Network()
        .callMethodAsync("DeactivateConnection")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(sdbus::ObjectPath{activePath})
        .uponReplyInvoke([this, lifetimeToken, activePath](std::optional<sdbus::Error> err) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.warn("DeactivateConnection failed path={}: {}", activePath, PrivateQuotes{err->what()});
            disconnectFailed(*err);
          } else {
            kLog.info("deactivated connection path={}", activePath);
          }
          m_emitOnNextRefresh = true;
          requestRebind();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("DeactivateConnection dispatch failed: {}", PrivateQuotes{e.what()});
    disconnectFailed(e);
  }
}

bool NetworkManagerService::deactivateWiredConnection() {
  if (m_state.kind != NetworkConnectivity::Wired || m_activeDevicePath.empty() || m_activeDevicePath == "/") {
    return false;
  }
  // DeactivateConnection can be immediately undone by a wired profile's
  // autoconnect policy. Device.Disconnect keeps the device down until the
  // user manually activates it again.
  const std::string devicePath = m_activeDevicePath;
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    system1Network()
        .callMethodAsync("DisconnectDevice")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(sdbus::ObjectPath{devicePath})
        .uponReplyInvoke([this, lifetimeToken, devicePath](std::optional<sdbus::Error> err) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.warn("Device.Disconnect failed path={}: {}", devicePath, PrivateQuotes{err->what()});
            disconnectFailed(*err);
          } else {
            kLog.info("disconnected wired device path={}", devicePath);
          }
          m_emitOnNextRefresh = true;
          requestRebind();
        });
    return true;
  } catch (const sdbus::Error& e) {
    kLog.warn("Device.Disconnect dispatch failed path={}: {}", devicePath, PrivateQuotes{e.what()});
    return false;
  }
}

namespace {
  // State machine for an in-flight forgetSsid operation. Owned by lambdas
  // captured via shared_ptr; lives until the last D-Bus reply lands.
  struct ForgetOp {
    std::string ssid;
    std::string keepPath;
    std::unique_ptr<sdbus::IProxy> settings;
    std::unique_ptr<sdbus::IProxy> system1;
    std::vector<std::unique_ptr<sdbus::IProxy>> targets;
    int matched = 0;
    int removed = 0;
    int failed = 0;
    int pendingGetSettings = 0;
    int pendingDeletes = 0;
    bool listingDone = false;
    std::function<void()> onComplete;
  };

  // The certificate and key files a profile points at; the store ignores any that are not its own copies.
  std::vector<std::string> certificateFilesOf(const std::map<std::string, std::map<std::string, sdbus::Variant>>& cfg) {
    std::vector<std::string> files;
    const auto eapIt = cfg.find("802-1x");
    if (eapIt == cfg.end()) {
      return files;
    }
    constexpr std::string_view kScheme = "file://";
    for (const char* key : {"client-cert", "private-key", "ca-cert"}) {
      const auto it = eapIt->second.find(key);
      if (it == eapIt->second.end()) {
        continue;
      }
      try {
        const auto bytes = it->second.get<std::vector<std::uint8_t>>();
        std::string uri(bytes.begin(), bytes.end());
        while (!uri.empty() && uri.back() == '\0') {
          uri.pop_back();
        }
        if (uri.starts_with(kScheme)) {
          files.push_back(uri.substr(kScheme.size()));
        }
      } catch (const sdbus::Error&) {
      }
    }
    return files;
  }

  void maybeFinishForget(const std::shared_ptr<ForgetOp>& op) {
    if (op->listingDone && op->pendingGetSettings == 0 && op->pendingDeletes == 0) {
      kLog.info(
          "forgetSsid ssid=\"{}\" matched={} removed={} failed={}", Private{op->ssid}, op->matched, op->removed, op->failed
      );
      if (op->onComplete)
        op->onComplete();
    }
  }
} // namespace

void NetworkManagerService::forgetSsid(const std::string& ssid) {
  if (!available()) {
    return;
  }
  if (ssid.empty()) {
    return;
  }
  // Tear down the live connection before deleting the saved profile, so a
  // subsequent reconnect attempt cannot silently reuse the still-active
  // connection (which would skip the password prompt). Async — see disconnect().
  if (m_state.kind == NetworkConnectivity::Wireless && m_state.connected && m_state.ssid == ssid) {
    disconnect();
  }
  deleteSavedProfiles(ssid, std::string());
}

void NetworkManagerService::deleteSavedProfiles(const std::string& ssid, const std::string& keepPath) {
  auto op = std::make_shared<ForgetOp>();
  op->ssid = ssid;
  op->keepPath = keepPath;
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  op->onComplete = [this, lifetimeToken] {
    if (lifetimeToken.expired()) {
      return;
    }
    // Final refresh rebuilds the UI (no Forget button, no active tint) without
    // waiting for an NM PropertiesChanged signal to land.
    refresh();
  };

  try {
    op->settings = sdbus::createProxy(m_bus.connection(), kNmBusName, kNmSettingsObjectPath);
    op->system1 = sdbus::createProxy(m_bus.connection(), kSystem1BusName, kSystem1NetworkPath);
  } catch (const sdbus::Error& e) {
    kLog.warn("forgetSsid: settings proxy failed ssid=\"{}\": {}", Private{ssid}, PrivateQuotes{e.what()});
    refresh();
    return;
  }

  auto& bus = m_bus;
  op->settings->callMethodAsync("ListConnections")
      .onInterface(kNmSettingsInterface)
      .uponReplyInvoke([op, &bus](std::optional<sdbus::Error> err, const std::vector<sdbus::ObjectPath>& paths) {
        if (err.has_value()) {
          kLog.warn("forgetSsid: ListConnections failed ssid=\"{}\": {}", Private{op->ssid}, PrivateQuotes{err->what()});
          op->listingDone = true;
          maybeFinishForget(op);
          return;
        }
        for (const auto& connectionPath : paths) {
          std::unique_ptr<sdbus::IProxy> conn;
          try {
            conn = sdbus::createProxy(bus.connection(), kNmBusName, connectionPath);
          } catch (const sdbus::Error& e) {
            kLog.debug("forgetSsid: proxy failed for {}: {}", std::string(connectionPath), PrivateQuotes{e.what()});
            continue;
          }
          auto* connRaw = conn.get();
          op->targets.push_back(std::move(conn));
          ++op->pendingGetSettings;
          const std::string& pathStr{connectionPath};
          connRaw->callMethodAsync("GetSettings")
              .onInterface(kNmSettingsConnectionInterface)
              .uponReplyInvoke([op, pathStr](
                                   std::optional<sdbus::Error> getErr,
                                   const std::map<std::string, std::map<std::string, sdbus::Variant>>& cfg
                               ) {
                --op->pendingGetSettings;
                if (getErr.has_value()) {
                  kLog.debug("forgetSsid: GetSettings failed for {}: {}", pathStr, PrivateQuotes{getErr->what()});
                  maybeFinishForget(op);
                  return;
                }
                const bool replacing = !op->keepPath.empty();
                if (nm_profile::ssidOf(cfg) != op->ssid || pathStr == op->keepPath
                    || (replacing && nm_profile::isAccessPoint(cfg))) {
                  maybeFinishForget(op);
                  return;
                }
                ++op->matched;
                ++op->pendingDeletes;
                op->system1->callMethodAsync("DeleteConnection")
                    .onInterface(kSystem1NetworkInterface)
                    .withArguments(sdbus::ObjectPath{pathStr})
                    .uponReplyInvoke([op, pathStr, certificateFiles = certificateFilesOf(cfg)](
                                         std::optional<sdbus::Error> delErr
                                     ) {
                      --op->pendingDeletes;
                      if (delErr.has_value()) {
                        // Common cause: system-owned profile + no polkit agent
                        // running, so Delete is denied. Surface the real error
                        // name — otherwise indistinguishable from "nothing happened".
                        ++op->failed;
                        kLog.warn(
                            "forgetSsid: Delete refused for {} ssid=\"{}\": {}", pathStr, Private{op->ssid}, PrivateQuotes{delErr->what()}
                        );
                      } else {
                        ++op->removed;
                        discardStoredCertificates(certificateFiles);
                      }
                      maybeFinishForget(op);
                    });
                maybeFinishForget(op);
              });
        }
        op->listingDone = true;
        maybeFinishForget(op);
      });
}

bool NetworkManagerService::hasSavedConnection(const std::string& ssid) const {
  if (ssid.empty()) {
    return false;
  }
  for (const auto& [activePath, pending] : m_pendingApActivations) {
    (void)activePath;
    if (pending != nullptr && pending->ssid == ssid) {
      return false;
    }
  }
  return std::ranges::contains(m_savedSsids, ssid);
}

namespace {

  using network_dbus::PropertyMap;
  using network_dbus::propertyAs;

  constexpr auto kNmIp6ConfigInterface = "org.freedesktop.NetworkManager.IP6Config";

  void readIpConfig(
      const PropertyMap& props, std::vector<IpAddressInfo>& addresses, std::string& gateway,
      std::vector<std::string>& dns
  ) {
    if (const auto data = propertyAs<std::vector<PropertyMap>>(props, "AddressData")) {
      for (const auto& entry : *data) {
        const auto address = propertyAs<std::string>(entry, "address");
        if (!address.has_value() || address->empty()) {
          continue;
        }
        addresses.push_back({*address, propertyAs<std::uint32_t>(entry, "prefix").value_or(0U)});
      }
    }
    if (const auto gw = propertyAs<std::string>(props, "Gateway"); gw.has_value() && !gw->empty()) {
      gateway = *gw;
    }
    if (const auto data = propertyAs<std::vector<PropertyMap>>(props, "NameserverData")) {
      for (const auto& entry : *data) {
        const auto address = propertyAs<std::string>(entry, "address");
        if (address.has_value() && !address->empty() && !std::ranges::contains(dns, *address)) {
          dns.push_back(*address);
        }
      }
    }
  }

  // The profile's key-mgmt: no security section is an open network. Empty when the profile does not say.
  std::string securityFromSettings(const ConnectionSettings& cfg) {
    const auto security = cfg.find("802-11-wireless-security");
    if (security == cfg.end()) {
      return "open";
    }
    return propertyAs<std::string>(security->second, "key-mgmt").value_or("");
  }

  struct AutoconnectOp {
    std::string ssid;
    bool enabled = true;
    std::unique_ptr<sdbus::IProxy> settings;
    std::unique_ptr<sdbus::IProxy> system1;
    std::vector<std::unique_ptr<sdbus::IProxy>> targets;
    int matched = 0;
    int failed = 0;
    int pending = 0;
    bool listingDone = false;
    bool finished = false;
    INetworkService::AutoconnectCompletion onComplete;
  };

  void maybeFinishAutoconnect(const std::shared_ptr<AutoconnectOp>& op) {
    if (op->finished || !op->listingDone || op->pending != 0) {
      return;
    }
    op->finished = true;
    kLog.info(
        "setAutoconnect ssid=\"{}\" enabled={} matched={} failed={}", Private{op->ssid}, op->enabled, op->matched, op->failed
    );
    if (op->onComplete) {
      op->onComplete(op->matched > 0 && op->failed == 0);
    }
  }

  constexpr auto kNmWirelessSecuritySetting = "802-11-wireless-security";

  // How a saved profile authenticates, from its key management; no security setting is an open network.
  network_qr::Security shareSecurityOf(const nm_profile::Settings& settings) {
    if (!settings.contains(kNmWirelessSecuritySetting)) {
      return network_qr::Security::Open;
    }
    const auto keyManagement = nm_profile::stringOf(settings, kNmWirelessSecuritySetting, "key-mgmt");
    if (keyManagement == "wpa-psk") {
      return network_qr::Security::Wpa;
    }
    if (keyManagement == "sae") {
      return network_qr::Security::Sae;
    }
    if (keyManagement == "owe") {
      return network_qr::Security::Open;
    }
    return network_qr::Security::Unsupported;
  }

} // namespace

void NetworkManagerService::requestConnectionDetails(ConnectionDetailsCallback callback) {
  if (!callback) {
    return;
  }
  if (!available() || m_state.kind != NetworkConnectivity::Wireless || !m_state.connected
      || m_activeConnectionPath.empty() || m_activeConnectionPath == "/") {
    callback(std::nullopt);
    return;
  }

  auto gather = std::make_shared<network_dbus::DetailsGather>();
  gather->callback = std::move(callback);
  // Nothing is known without the active connection; the IPv6 reads finish in any order against IPv4, so they are
  // kept apart and merged once every read is in.
  gather->valid = false;
  auto ipv6 = std::make_shared<std::pair<std::string, std::vector<std::string>>>();
  gather->finalize = [ipv6](ConnectionDetails& details) {
    if (details.gateway.empty()) {
      details.gateway = ipv6->first;
    }
    for (auto& server : ipv6->second) {
      if (!std::ranges::contains(details.dns, server)) {
        details.dns.push_back(std::move(server));
      }
    }
  };

  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  SystemBus* const bus = &m_bus;
  const auto read = [bus, lifetimeToken, gather](
                        const std::string& path, const char* interface, std::function<void(const PropertyMap&)> apply
                    ) {
    network_dbus::gatherProperties(*bus, kNmBusName, lifetimeToken, gather, path, interface, std::move(apply));
  };

  read(m_activeConnectionPath, kNmActiveConnectionInterface, [bus, lifetimeToken, gather, ipv6, read](const PropertyMap& props) {
    gather->valid = true;
    if (const auto ip4 = propertyAs<sdbus::ObjectPath>(props, "Ip4Config")) {
      read(std::string{*ip4}, k_nmIp4ConfigInterface, [gather](const PropertyMap& cfg) {
        readIpConfig(cfg, gather->details.ipv4, gather->details.gateway, gather->details.dns);
      });
    }
    if (const auto ip6 = propertyAs<sdbus::ObjectPath>(props, "Ip6Config")) {
      read(std::string{*ip6}, kNmIp6ConfigInterface, [gather, ipv6](const PropertyMap& cfg) {
        readIpConfig(cfg, gather->details.ipv6, ipv6->first, ipv6->second);
      });
    }
    const auto profile = propertyAs<sdbus::ObjectPath>(props, "Connection");
    if (!profile.has_value()) {
      return;
    }
    const std::string profilePath{*profile};
    if (profilePath.empty() || profilePath == "/") {
      return;
    }
    ++gather->pending;
    try {
      auto proxy = std::shared_ptr<sdbus::IProxy>(
          sdbus::createProxy(bus->connection(), kNmBusName, sdbus::ObjectPath{profilePath})
      );
      proxy->callMethodAsync("GetSettings")
          .onInterface(kNmSettingsConnectionInterface)
          .uponReplyInvoke([lifetimeToken, gather, proxy](std::optional<sdbus::Error> err, ConnectionSettings cfg) {
            if (lifetimeToken.expired()) {
              return;
            }
            if (!err.has_value()) {
              gather->details.security = securityFromSettings(cfg);
              bool autoconnect = true;
              if (const auto section = cfg.find("connection"); section != cfg.end()) {
                autoconnect = propertyAs<bool>(section->second, "autoconnect").value_or(true);
              }
              gather->details.autoconnect = autoconnect;
            }
            gather->release();
          });
    } catch (const sdbus::Error& e) {
      kLog.debug("requestConnectionDetails: profile proxy failed: {}", PrivateQuotes{e.what()});
      gather->release();
    }
  });

  read(m_activeDevicePath, kNmDeviceWirelessInterface, [gather](const PropertyMap& props) {
    if (const auto mac = propertyAs<std::string>(props, "HwAddress")) {
      gather->details.macAddress = *mac;
    }
    if (const auto kbps = propertyAs<std::uint32_t>(props, "Bitrate"); kbps.has_value() && *kbps >= 1000U) {
      gather->details.linkSpeedMbps = *kbps / 1000U;
    }
  });
  read(m_activeApPath, kNmAccessPointInterface, [gather](const PropertyMap& props) {
    if (const auto mhz = propertyAs<std::uint32_t>(props, "Frequency"); mhz.has_value() && *mhz != 0U) {
      gather->details.frequencyMhz = *mhz;
    }
  });
  gather->release();
}

bool NetworkManagerService::setAutoconnect(const std::string& ssid, bool enabled, AutoconnectCompletion onComplete) {
  if (!available() || ssid.empty()) {
    return false;
  }
  auto op = std::make_shared<AutoconnectOp>();
  op->ssid = ssid;
  op->enabled = enabled;
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  op->onComplete = [lifetimeToken, onComplete = std::move(onComplete)](bool success) {
    if (lifetimeToken.expired() || !onComplete) {
      return;
    }
    onComplete(success);
  };
  try {
    op->settings = sdbus::createProxy(m_bus.connection(), kNmBusName, kNmSettingsObjectPath);
    op->system1 = sdbus::createProxy(m_bus.connection(), kSystem1BusName, kSystem1NetworkPath);
  } catch (const sdbus::Error& e) {
    kLog.warn("setAutoconnect: proxy failed ssid=\"{}\": {}", Private{ssid}, PrivateQuotes{e.what()});
    return false;
  }

  auto& bus = m_bus;
  op->settings->callMethodAsync("ListConnections")
      .onInterface(kNmSettingsInterface)
      .uponReplyInvoke([op, &bus](std::optional<sdbus::Error> err, const std::vector<sdbus::ObjectPath>& paths) {
        if (err.has_value()) {
          kLog.warn("setAutoconnect: ListConnections failed ssid=\"{}\": {}", Private{op->ssid}, PrivateQuotes{err->what()});
          ++op->failed;
          op->listingDone = true;
          maybeFinishAutoconnect(op);
          return;
        }
        for (const auto& connectionPath : paths) {
          std::unique_ptr<sdbus::IProxy> conn;
          try {
            conn = sdbus::createProxy(bus.connection(), kNmBusName, connectionPath);
          } catch (const sdbus::Error& e) {
            kLog.debug("setAutoconnect: proxy failed for {}: {}", std::string(connectionPath), PrivateQuotes{e.what()});
            continue;
          }
          auto* connRaw = conn.get();
          op->targets.push_back(std::move(conn));
          ++op->pending;
          const std::string pathStr{connectionPath};
          connRaw->callMethodAsync("GetSettings")
              .onInterface(kNmSettingsConnectionInterface)
              .uponReplyInvoke([op, pathStr](std::optional<sdbus::Error> getErr, ConnectionSettings cfg) {
                if (getErr.has_value() || nm_profile::ssidOf(cfg) != op->ssid || nm_profile::isAccessPoint(cfg)) {
                  if (getErr.has_value()) {
                    kLog.debug("setAutoconnect: GetSettings failed for {}: {}", pathStr, PrivateQuotes{getErr->what()});
                  }
                  --op->pending;
                  maybeFinishAutoconnect(op);
                  return;
                }
                ++op->matched;
                ++op->pending;
                cfg["connection"]["autoconnect"] = sdbus::Variant{op->enabled};
                const VariantMap args;
                op->system1->callMethodAsync("UpdateConnection")
                    .onInterface(kSystem1NetworkInterface)
                    .withArguments(sdbus::ObjectPath{pathStr}, cfg, k_nmSettingsUpdate2FlagToDisk, args)
                    .uponReplyInvoke([op, pathStr](std::optional<sdbus::Error> updateErr, const VariantMap&) {
                      if (updateErr.has_value()) {
                        ++op->failed;
                        kLog.warn(
                            "setAutoconnect: Update refused for {} ssid=\"{}\": {}", pathStr, Private{op->ssid},
                            PrivateQuotes{updateErr->what()}
                        );
                      }
                      --op->pending;
                      maybeFinishAutoconnect(op);
                    });
                --op->pending;
                maybeFinishAutoconnect(op);
              });
        }
        op->listingDone = true;
        maybeFinishAutoconnect(op);
      });
  return true;
}

void NetworkManagerService::requestWifiSecret(const std::string& ssid, WifiSecretCallback callback) {
  if (!callback) {
    return;
  }
  if (!available() || ssid.empty()) {
    callback(std::nullopt, network_qr::Security::Wpa, false);
    return;
  }
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  const auto isProfileOfSsid = [ssid](const nm_profile::Settings& settings) {
    return nm_profile::stringOf(settings, "connection", "type") == "802-11-wireless"
           && nm_profile::ssidOf(settings) == ssid && !nm_profile::isAccessPoint(settings);
  };
  nm_profile::findProfile(
      m_bus, isProfileOfSsid,
      [this, lifetimeToken, callback](std::optional<std::string> error, std::string path) {
        if (lifetimeToken.expired()) {
          return;
        }
        if (error.has_value() || path.empty()) {
          kLog.debug("requestWifiSecret: no saved profile: {}", PrivateQuotes{error.value_or("none matched")});
          callback(std::nullopt, network_qr::Security::Wpa, false);
          return;
        }
        nm_profile::readWithSecrets(
            m_bus, path, kNmWirelessSecuritySetting,
            [lifetimeToken, callback](std::optional<std::string> readError, nm_profile::Settings settings) {
              if (lifetimeToken.expired()) {
                return;
              }
              if (readError.has_value()) {
                kLog.debug("requestWifiSecret: profile unreadable: {}", PrivateQuotes{*readError});
                callback(std::nullopt, network_qr::Security::Wpa, false);
                return;
              }
              const network_qr::Security security = shareSecurityOf(settings);
              std::optional<std::string> psk;
              if (security == network_qr::Security::Wpa || security == network_qr::Security::Sae) {
                psk = nm_profile::stringOf(settings, kNmWirelessSecuritySetting, "psk");
                if (psk.has_value() && psk->empty()) {
                  psk.reset();
                }
              }
              callback(std::move(psk), security, nm_profile::isHidden(settings));
            }
        );
      }
  );
}

void NetworkManagerService::refreshSavedConnections(const std::function<void()>& onComplete) {
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    auto settings =
        std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, kNmSettingsObjectPath));
    settings->callMethodAsync("ListConnections")
        .onInterface(kNmSettingsInterface)
        .uponReplyInvoke([this, lifetimeToken, settings, onComplete](
                             std::optional<sdbus::Error> err, const std::vector<sdbus::ObjectPath>& connectionPaths
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.debug("refreshSavedConnections ListConnections failed: {}", PrivateQuotes{err->what()});
            onComplete();
            return;
          }

          if (connectionPaths.empty()) {
            m_savedSsids.clear();
            m_savedWiredConnectionPaths.clear();
            m_savedCellularConnectionPaths.clear();
            m_savedNetworks.clear();
            onComplete();
            return;
          }

          auto savedState = std::make_shared<SavedConnectionsState>();
          savedState->pending = static_cast<int>(connectionPaths.size());

          auto finishOne = [this, savedState, onComplete] {
            if (--savedState->pending == 0) {
              finishSavedConnections(
                  savedState->ssids, savedState->wiredConnectionPaths, savedState->cellularConnectionPaths,
                  savedState->networks, onComplete
              );
            }
          };

          for (const auto& connectionPath : connectionPaths) {
            try {
              auto connection =
                  std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, connectionPath));
              connection->callMethodAsync("GetAll")
                  .onInterface(kPropertiesInterface)
                  .withArguments(kNmSettingsConnectionInterface)
                  .uponReplyInvoke(
                      [this, lifetimeToken, connection, savedState, connectionPath, onComplete,
                       finishOne](
                          std::optional<sdbus::Error> metaErr, // NOLINT(performance-unnecessary-value-param)
                          VariantMap metaProps
                      ) {
                        if (lifetimeToken.expired()) {
                          return;
                        }
                        std::uint32_t flags = 0;
                        std::string filename;
                        if (!metaErr.has_value()) {
                          if (auto it = metaProps.find("Flags"); it != metaProps.end()) {
                            try {
                              flags = it->second.get<std::uint32_t>();
                            } catch (const sdbus::Error&) {
                            }
                          }
                          if (auto it = metaProps.find("Filename"); it != metaProps.end()) {
                            try {
                              filename = it->second.get<std::string>();
                            } catch (const sdbus::Error&) {
                            }
                          }
                        }
                        if (metaErr.has_value()
                            || ((flags & kNmSettingsConnectionFlagUnsaved) != 0U && filename.empty())) {
                          finishOne();
                          return;
                        }
                        try {
                          connection->callMethodAsync("GetSettings")
                              .onInterface(kNmSettingsConnectionInterface)
                              .uponReplyInvoke([this, lifetimeToken, connection, savedState, connectionPath,
                                                onComplete](
                                                   std::optional<sdbus::Error>
                                                       settingsErr, // NOLINT(performance-unnecessary-value-param)

                                                   std::map<std::string, std::map<std::string, sdbus::Variant>> cfg
                                               ) {
                                if (lifetimeToken.expired()) {
                                  return;
                                }
                                if (!settingsErr.has_value()) {
                                  auto connIt = cfg.find("connection");
                                  if (connIt != cfg.end()) {
                                    auto typeIt = connIt->second.find("type");
                                    if (typeIt != connIt->second.end()) {
                                      try {
                                        const auto type = typeIt->second.get<std::string>();
                                        if (type == kNmWiredConnectionType) {
                                          savedState->wiredConnectionPaths.emplace_back(connectionPath);
                                        } else if (type == kNmCellularConnectionType) {
                                          savedState->cellularConnectionPaths.emplace_back(connectionPath);
                                        }
                                      } catch (const sdbus::Error&) {
                                      }
                                    }
                                  }

                                  const auto type = nm_profile::stringOf(cfg, "connection", "type");
                                  const auto uuid = nm_profile::stringOf(cfg, "connection", "uuid");
                                  const bool wired = type == std::string(kNmWiredConnectionType);
                                  // A hotspot's profile is not a network this computer joins.
                                  if (uuid.has_value()
                                      && (wired || (type == "802-11-wireless" && !nm_profile::isAccessPoint(cfg)))) {
                                    savedState->networks.push_back({
                                        .path = connectionPath,
                                        .uuid = *uuid,
                                        .name = nm_profile::stringOf(cfg, "connection", "id").value_or(*uuid),
                                        .wired = wired,
                                    });
                                  }

                                  auto wifiIt = cfg.find("802-11-wireless");
                                  if (wifiIt != cfg.end()) {
                                    auto ssidIt = wifiIt->second.find("ssid");
                                    if (ssidIt != wifiIt->second.end()) {
                                      try {
                                        const auto bytes = ssidIt->second.get<std::vector<std::uint8_t>>();
                                        std::string ssid(bytes.begin(), bytes.end());
                                        if (!ssid.empty()) {
                                          savedState->ssids.push_back(std::move(ssid));
                                        }
                                      } catch (const sdbus::Error&) {
                                      }
                                    }
                                  }
                                }
                                if (--savedState->pending == 0) {
                                  finishSavedConnections(
                                      savedState->ssids, savedState->wiredConnectionPaths,
                                      savedState->cellularConnectionPaths, savedState->networks, onComplete
                                  );
                                }
                              });
                        } catch (const sdbus::Error&) {
                          finishOne();
                        }
                      }
                  );
            } catch (const sdbus::Error&) {
              finishOne();
            }
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("refreshSavedConnections: {}", PrivateQuotes{e.what()});
    onComplete();
  }
}

void NetworkManagerService::refreshVpnAndActiveConnections(const std::function<void()>& onComplete) {
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    auto settings =
        std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, kNmSettingsObjectPath));
    settings->callMethodAsync("ListConnections")
        .onInterface(kNmSettingsInterface)
        .uponReplyInvoke([this, lifetimeToken, settings, onComplete](
                             std::optional<sdbus::Error> err, const std::vector<sdbus::ObjectPath>& connectionPaths
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.debug("refreshVpnAndActiveConnections ListConnections failed: {}", PrivateQuotes{err->what()});
            onComplete();
            return;
          }

          if (connectionPaths.empty()) {
            m_vpnConnections.clear();
            m_anyVpnConnected = false;
            m_anyCellularActive = false;
            m_activatedProfiles.clear();
            reconcileVpnActiveWatchers({});
            onComplete();
            return;
          }

          auto vpnState = std::make_shared<VpnRefreshState>();
          vpnState->pending = static_cast<int>(connectionPaths.size());

          auto finalize = [this, lifetimeToken, vpnState, onComplete] {
            if (lifetimeToken.expired()) {
              return;
            }
            std::ranges::sort(vpnState->vpns, [](const VpnConnectionInfo& a, const VpnConnectionInfo& b) {
              if (a.active != b.active) {
                return a.active;
              }
              return a.name < b.name;
            });
            // A VPN that is still being checked is not saved: it shows once it is.
            std::erase_if(vpnState->vpns, [path = m_vpnSetup->uncheckedProfile()](const VpnConnectionInfo& vpn) {
              return vpn.path == path;
            });
            std::map<std::string, VpnTurnOn> rules;
            for (VpnConnectionInfo& vpn : vpnState->vpns) {
              rules.emplace(vpn.path, vpn.turnOn);
              vpn.dropped = !vpn.connected && m_vpnKeeper.dropped(vpn.path);
              if (const auto wish = m_vpnWishes.find(vpn.path); wish != m_vpnWishes.end()) {
                wish->second.observe(vpn.active);
              }
              if (vpn.active) {
                m_vpnFailures.erase(vpn.path);
              } else if (const auto failure = m_vpnFailures.find(vpn.path); failure != m_vpnFailures.end()) {
                vpn.failure = failure->second;
              }
            }
            m_vpnConnections = std::move(vpnState->vpns);
            m_vpnKeeper.setRules(std::move(rules));
            onComplete();
          };

          auto markActiveAndFinalize = [this, lifetimeToken, vpnState, finalize] {
            if (lifetimeToken.expired()) {
              return;
            }
            m_nm->callMethodAsync("Get")
                .onInterface(kPropertiesInterface)
                .withArguments(kNmInterface, "ActiveConnections")
                .uponReplyInvoke([this, lifetimeToken, vpnState, finalize](
                                     std::optional<sdbus::Error> activeListErr, const sdbus::Variant& activeListValue
                                 ) {
                  if (lifetimeToken.expired()) {
                    return;
                  }
                  if (activeListErr.has_value()) {
                    kLog.debug("refreshVpnAndActiveConnections active list failed: {}", PrivateQuotes{activeListErr->what()});
                    m_anyVpnConnected = false;
                    m_anyCellularActive = false;
                    m_activatedProfiles.clear();
                    reconcileVpnActiveWatchers({});
                    finalize();
                    return;
                  }

                  std::vector<sdbus::ObjectPath> activePaths;
                  try {
                    activePaths = activeListValue.get<std::vector<sdbus::ObjectPath>>();
                  } catch (const sdbus::Error&) {
                    m_anyVpnConnected = false;
                    m_anyCellularActive = false;
                    m_activatedProfiles.clear();
                    reconcileVpnActiveWatchers({});
                    finalize();
                    return;
                  }

                  if (activePaths.empty()) {
                    m_anyVpnConnected = false;
                    m_anyCellularActive = false;
                    m_activatedProfiles.clear();
                    reconcileVpnActiveWatchers({});
                    finalize();
                    return;
                  }

                  auto activeState = std::make_shared<ActiveConnectionScan>();
                  activeState->pending = static_cast<int>(activePaths.size());

                  auto onActiveComplete = [this, lifetimeToken, vpnState, activeState, finalize] {
                    if (lifetimeToken.expired()) {
                      return;
                    }
                    if (--activeState->pending == 0) {
                      bool anyConnected = false;
                      for (auto& vpn : vpnState->vpns) {
                        if (activeState->activeProfilePaths.contains(vpn.path)) {
                          vpn.active = true;
                        }
                        if (const auto up = activeState->activatedProfilePaths.find(vpn.path);
                            up != activeState->activatedProfilePaths.end()) {
                          vpn.connected = true;
                          anyConnected = true;
                          if (vpn.path != m_vpnSetup->uncheckedProfile()) {
                            m_vpnActivation->follow(up->second, vpn.path);
                          }
                        }
                      }
                      m_anyVpnConnected = anyConnected;
                      m_anyCellularActive = activeState->anyCellularActive;
                      m_activatedProfiles = activeState->activatedProfilePaths;
                      reconcileVpnActiveWatchers(activeState->vpnActivePaths);
                      finalize();
                    }
                  };

                  for (const auto& activePath : activePaths) {
                    try {
                      auto active = std::shared_ptr<sdbus::IProxy>(
                          sdbus::createProxy(m_bus.connection(), kNmBusName, activePath)
                      );
                      const std::string activePathStr{activePath};
                      active->callMethodAsync("GetAll")
                          .onInterface(kPropertiesInterface)
                          .withArguments(kNmActiveConnectionInterface)
                          .uponReplyInvoke(
                              [lifetimeToken, active, vpnState, activeState, activePathStr,
                               onActiveComplete](
                                  std::optional<sdbus::Error> getAllErr, // NOLINT(performance-unnecessary-value-param)

                                  std::map<std::string, sdbus::Variant> properties
                              ) {
                                if (lifetimeToken.expired()) {
                                  return;
                                }
                                if (!getAllErr.has_value()) {
                                  std::uint32_t state = 0U;
                                  if (auto stateIt = properties.find("State"); stateIt != properties.end()) {
                                    try {
                                      state = stateIt->second.get<std::uint32_t>();
                                    } catch (const sdbus::Error&) {
                                      state = 0U;
                                    }
                                  }

                                  std::string type;
                                  if (auto typeIt = properties.find("Type"); typeIt != properties.end()) {
                                    try {
                                      type = typeIt->second.get<std::string>();
                                    } catch (const sdbus::Error&) {
                                    }
                                  }

                                  std::string profilePath;
                                  if (auto connIt = properties.find("Connection"); connIt != properties.end()) {
                                    try {
                                      profilePath = connIt->second.get<sdbus::ObjectPath>();
                                    } catch (const sdbus::Error&) {
                                    }
                                  }

                                  const bool activatingOrActivated = state == kNmActiveConnectionStateActivating
                                      || state == kNmActiveConnectionStateActivated;
                                  if (type == kNmCellularConnectionType && activatingOrActivated) {
                                    activeState->anyCellularActive = true;
                                  }

                                  if (!profilePath.empty()) {
                                    if (vpnState->vpnPaths.contains(profilePath)) {
                                      activeState->vpnActivePaths.insert(activePathStr);
                                    }
                                    if (activatingOrActivated) {
                                      activeState->activeProfilePaths.insert(profilePath);
                                      if (state == kNmActiveConnectionStateActivated) {
                                        activeState->activatedProfilePaths.emplace(profilePath, activePathStr);
                                      }
                                    }
                                  }
                                }
                                onActiveComplete();
                              }
                          );
                    } catch (const sdbus::Error&) {
                      onActiveComplete();
                    }
                  }
                });
          };

          for (const auto& connectionPath : connectionPaths) {
            try {
              auto connection =
                  std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, connectionPath));
              connection->callMethodAsync("GetSettings")
                  .onInterface(kNmSettingsConnectionInterface)
                  .uponReplyInvoke(
                      [lifetimeToken, connection, vpnState, connectionPath, markActiveAndFinalize,
                       onComplete](
                          std::optional<sdbus::Error> getErr, // NOLINT(performance-unnecessary-value-param)

                          std::map<std::string, std::map<std::string, sdbus::Variant>> cfg
                      ) {
                        if (lifetimeToken.expired()) {
                          return;
                        }
                        if (!getErr.has_value()) {
                          if (const auto kind = nm_vpn_settings::kindOf(cfg)) {
                            VpnConnectionInfo info;
                            info.path = std::string(connectionPath);
                            info.name = nm_profile::stringOf(cfg, "connection", "id").value_or(info.path);
                            info.kind = *kind;
                            const auto uuid = nm_profile::stringOf(cfg, "connection", "uuid");
                            info.turnOn = vpn_notes::read(uuid.value_or("")).turnOn;
                            info.interfaceName = nm_profile::stringOf(cfg, "connection", "interface-name").value_or("");
                            vpnState->vpnPaths.insert(info.path);
                            vpnState->vpns.push_back(std::move(info));
                          }
                        }
                        if (--vpnState->pending == 0) {
                          markActiveAndFinalize();
                        }
                      }
                  );
            } catch (const sdbus::Error&) {
              if (--vpnState->pending == 0) {
                markActiveAndFinalize();
              }
            }
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("refreshVpnAndActiveConnections: {}", PrivateQuotes{e.what()});
    onComplete();
  }
}

void NetworkManagerService::reconcileVpnActiveWatchers(const std::set<std::string>& activePaths) {
  // VPN state transitions (Activating -> Activated, teardown) don't always move
  // PrimaryConnection, so watch each VPN active connection directly and refresh
  // when its state changes. Called from async reply context only — never from a
  // watcher's own signal handler — so erasing watchers here is safe.
  std::erase_if(m_vpnActiveWatchers, [&activePaths](const auto& entry) { return !activePaths.contains(entry.first); });
  for (const auto& activePath : activePaths) {
    if (m_vpnActiveWatchers.contains(activePath)) {
      continue;
    }
    try {
      auto proxy = sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{activePath});
      proxy->uponSignal("PropertiesChanged")
          .onInterface(kPropertiesInterface)
          .call([this](
                    const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                    const std::vector<std::string>& /*invalidatedProperties*/
                ) {
            const bool activeStateChanged =
                interfaceName == kNmActiveConnectionInterface && changedProperties.contains("State");
            const bool vpnStateChanged =
                interfaceName == kNmVpnConnectionInterface && changedProperties.contains("VpnState");
            if (activeStateChanged || vpnStateChanged) {
              refresh();
            }
          });
      m_vpnActiveWatchers.emplace(activePath, std::move(proxy));
    } catch (const sdbus::Error& e) {
      kLog.debug("vpn active watcher failed {}: {}", activePath, PrivateQuotes{e.what()});
    }
  }
}

void NetworkManagerService::ensureWifiDeviceSubscribed(const std::string& devicePath) {
  if (m_wifiDevices.contains(devicePath)) {
    return;
  }
  try {
    auto proxy = sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{devicePath});
    proxy->uponSignal("PropertiesChanged")
        .onInterface(kPropertiesInterface)
        .call([this](
                  const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                  const std::vector<std::string>& /*invalidatedProperties*/
              ) {
          if (interfaceName == kNmDeviceWirelessInterface) {
            if (auto it = changedProperties.find("LastScan"); it != changedProperties.end()) {
              try {
                const auto lastScan = it->second.get<std::int64_t>();
                // NM resets LastScan to -1 when the device goes unavailable.
                if (m_scanning && (lastScan < 0 || lastScan > m_scanBaselineLastScan)) {
                  endScan();
                }
              } catch (const sdbus::Error&) {
              }
            }
            // Scan results change only the access point list; saved and VPN connections stay as they are.
            if (changedProperties.contains("AccessPoints") || changedProperties.contains("LastScan")) {
              runRefresh(false);
            }
          } else if (interfaceName == kNmDeviceInterface && changedProperties.contains("State")) {
            refresh();
          }
        });
    m_wifiDevices.emplace(devicePath, std::move(proxy));
  } catch (const sdbus::Error& e) {
    kLog.debug("wifi device subscribe failed {}: {}", devicePath, PrivateQuotes{e.what()});
  }
}

void NetworkManagerService::collectWifiDevices(
    const std::function<void(std::vector<std::string> devicePaths, std::int64_t lastScanBaseline)>& done
) {
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    m_nm->callMethodAsync("GetDevices")
        .onInterface(kNmInterface)
        .uponReplyInvoke([this, lifetimeToken,
                          done](
                             std::optional<sdbus::Error> err, // NOLINT(performance-unnecessary-value-param)
                             const std::vector<sdbus::ObjectPath>& devices
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value() || devices.empty()) {
            done({}, 0);
            return;
          }

          auto scan = std::make_shared<WifiDeviceScan>();
          scan->pending = static_cast<int>(devices.size());
          scan->done = done;

          for (const auto& devicePath : devices) {
            try {
              auto device =
                  std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, devicePath));
              const std::string& devicePathStr{devicePath};
              // GetAll on the wireless interface succeeds only for wifi devices.
              device->callMethodAsync("GetAll")
                  .onInterface(kPropertiesInterface)
                  .withArguments(kNmDeviceWirelessInterface)
                  .uponReplyInvoke(
                      [lifetimeToken, device, scan, devicePathStr](
                          std::optional<sdbus::Error> wifiErr, // NOLINT(performance-unnecessary-value-param)

                          std::map<std::string, sdbus::Variant> properties
                      ) {
                        if (lifetimeToken.expired()) {
                          return;
                        }
                        if (!wifiErr.has_value()) {
                          scan->devicePaths.push_back(devicePathStr);
                          if (auto it = properties.find("LastScan"); it != properties.end()) {
                            try {
                              scan->lastScanBaseline = std::max(scan->lastScanBaseline, it->second.get<std::int64_t>());
                            } catch (const sdbus::Error&) {
                            }
                          }
                        }
                        if (--scan->pending == 0 && scan->done) {
                          scan->done(std::move(scan->devicePaths), scan->lastScanBaseline);
                        }
                      }
                  );
            } catch (const sdbus::Error&) {
              if (--scan->pending == 0 && scan->done) {
                scan->done(std::move(scan->devicePaths), scan->lastScanBaseline);
              }
            }
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("collectWifiDevices dispatch failed: {}", PrivateQuotes{e.what()});
    done({}, 0);
  }
}

void NetworkManagerService::refreshAccessPoints(const std::function<void()>& onComplete) {
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    m_nm->callMethodAsync("GetDevices")
        .onInterface(kNmInterface)
        .uponReplyInvoke([this, lifetimeToken,
                          onComplete](std::optional<sdbus::Error> err, const std::vector<sdbus::ObjectPath>& devices) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.debug("refreshAccessPoints GetDevices failed: {}", PrivateQuotes{err->what()});
            onComplete();
            return;
          }

          if (devices.empty()) {
            m_accessPoints.clear();
            onComplete();
            return;
          }

          // One slot per device; non-WiFi devices decrement immediately without contributing APs.
          const int totalDevices = static_cast<int>(devices.size());
          auto deviceState = std::make_shared<DeviceAccessPointsState>();
          deviceState->pendingDevices = totalDevices;

          for (const auto& devicePath : devices) {
            try {
              auto device =
                  std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, devicePath));
              // GetAll on DBus.Properties with the wireless interface arg: succeeds only for
              // WiFi devices and also gives us ActiveAccessPoint — no sync reads needed.
              device->callMethodAsync("GetAll")
                  .onInterface(kPropertiesInterface)
                  .withArguments(kNmDeviceWirelessInterface)
                  .uponReplyInvoke([this, lifetimeToken, device, deviceState, devicePath, onComplete](
                                       std::optional<sdbus::Error>
                                           wifiErr, // NOLINT(performance-unnecessary-value-param)

                                       std::map<std::string, sdbus::Variant> wifiProps
                                   ) {
                    if (lifetimeToken.expired()) {
                      return;
                    }
                    if (wifiErr.has_value()) {
                      // Not a WiFi device — just decrement and possibly finish.
                      if (--deviceState->pendingDevices == 0) {
                        finishRefreshAccessPoints(deviceState->aps, onComplete);
                      }
                      return;
                    }

                    // WiFi device confirmed. Subscribe for scan/state signals.
                    ensureWifiDeviceSubscribed(devicePath);

                    std::string activeApPath;
                    if (auto it = wifiProps.find("ActiveAccessPoint"); it != wifiProps.end()) {
                      try {
                        activeApPath = it->second.get<sdbus::ObjectPath>();
                      } catch (const sdbus::Error&) {
                      }
                    }

                    device->callMethodAsync("GetAccessPoints")
                        .onInterface(kNmDeviceWirelessInterface)
                        .uponReplyInvoke(
                            [this, lifetimeToken, device, deviceState, devicePath, activeApPath, onComplete](
                                std::optional<sdbus::Error> apErr, // NOLINT(performance-unnecessary-value-param)
                                const std::vector<sdbus::ObjectPath>& apPaths
                            ) {
                              if (lifetimeToken.expired()) {
                                return;
                              }
                              if (apErr.has_value() || apPaths.empty()) {
                                if (--deviceState->pendingDevices == 0) {
                                  finishRefreshAccessPoints(deviceState->aps, onComplete);
                                }
                                return;
                              }

                              const int pendingAps = static_cast<int>(apPaths.size());
                              auto apState = std::make_shared<AccessPointBatchState>();
                              apState->pendingAps = pendingAps;

                              for (const auto& apPath : apPaths) {
                                try {
                                  auto ap = std::shared_ptr<sdbus::IProxy>(
                                      sdbus::createProxy(m_bus.connection(), kNmBusName, apPath)
                                  );
                                  ap->callMethodAsync("GetAll")
                                      .onInterface(kPropertiesInterface)
                                      .withArguments(kNmAccessPointInterface)
                                      .uponReplyInvoke([this, lifetimeToken, ap, deviceState, apState, devicePath,
                                                        activeApPath, apPath, onComplete](
                                                           std::optional<sdbus::Error>
                                                               propErr, // NOLINT(performance-unnecessary-value-param)

                                                           std::map<std::string, sdbus::Variant> properties
                                                       ) {
                                        if (lifetimeToken.expired()) {
                                          return;
                                        }
                                        if (!propErr.has_value()) {
                                          AccessPointInfo info;
                                          info.path = apPath;
                                          info.devicePath = devicePath;
                                          info.active = !activeApPath.empty() && apPath == activeApPath;
                                          if (auto ssidIt = properties.find("Ssid"); ssidIt != properties.end()) {
                                            try {
                                              const auto ssidBytes = ssidIt->second.get<std::vector<std::uint8_t>>();
                                              info.ssid.assign(ssidBytes.begin(), ssidBytes.end());
                                            } catch (const sdbus::Error&) {
                                            }
                                          }
                                          if (auto strengthIt = properties.find("Strength");
                                              strengthIt != properties.end()) {
                                            try {
                                              info.strength = strengthIt->second.get<std::uint8_t>();
                                            } catch (const sdbus::Error&) {
                                            }
                                          }
                                          const auto wpaFlags = [&properties] {
                                            if (auto wpaFlagsIt = properties.find("WpaFlags");
                                                wpaFlagsIt != properties.end()) {
                                              try {
                                                return wpaFlagsIt->second.get<std::uint32_t>();
                                              } catch (const sdbus::Error&) {
                                                return 0U;
                                              }
                                            }
                                            return 0U;
                                          }();
                                          const auto rsnFlags = [&properties] {
                                            if (auto rsnFlagsIt = properties.find("RsnFlags");
                                                rsnFlagsIt != properties.end()) {
                                              try {
                                                return rsnFlagsIt->second.get<std::uint32_t>();
                                              } catch (const sdbus::Error&) {
                                                return 0U;
                                              }
                                            }
                                            return 0U;
                                          }();
                                          info.secured =
                                              (wpaFlags != k_nm80211ApSecNone) || (rsnFlags != k_nm80211ApSecNone);
                                          info.keyManagement = network_manager_security::keyManagementFor(rsnFlags);
                                          if (!info.ssid.empty()) {
                                            apState->aps.push_back(std::move(info));
                                          }
                                        }
                                        if (--apState->pendingAps == 0) {
                                          for (auto& apInfo : apState->aps) {
                                            deviceState->aps.push_back(std::move(apInfo));
                                          }
                                          if (--deviceState->pendingDevices == 0) {
                                            finishRefreshAccessPoints(deviceState->aps, onComplete);
                                          }
                                        }
                                      });
                                } catch (const sdbus::Error&) {
                                  if (--apState->pendingAps == 0) {
                                    for (auto& apInfo : apState->aps) {
                                      deviceState->aps.push_back(std::move(apInfo));
                                    }
                                    if (--deviceState->pendingDevices == 0) {
                                      finishRefreshAccessPoints(deviceState->aps, onComplete);
                                    }
                                  }
                                }
                              }
                            }
                        );
                  });
            } catch (const sdbus::Error&) {
              if (--deviceState->pendingDevices == 0) {
                finishRefreshAccessPoints(deviceState->aps, onComplete);
              }
            }
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("refreshAccessPoints: {}", PrivateQuotes{e.what()});
    onComplete();
  }
}

void NetworkManagerService::finishSavedConnections(
    std::vector<std::string>& ssids, std::vector<std::string>& wiredConnectionPaths,
    std::vector<std::string>& cellularConnectionPaths, std::vector<SavedNetwork>& networks,
    const std::function<void()>& onComplete
) {
  std::ranges::sort(networks, {}, [](const SavedNetwork& network) { return std::tie(network.name, network.uuid); });
  // The primary connection is marked once the whole refresh has landed; until then the last mark stands.
  for (SavedNetwork& network : networks) {
    const auto before = std::ranges::find(m_savedNetworks, network.uuid, &SavedNetwork::uuid);
    network.primary = before != m_savedNetworks.end() && before->primary;
  }
  m_savedNetworks = std::move(networks);

  std::ranges::sort(ssids);
  ssids.erase(std::ranges::unique(ssids).begin(), ssids.end());
  m_savedSsids = std::move(ssids);

  std::ranges::sort(wiredConnectionPaths);
  wiredConnectionPaths.erase(std::ranges::unique(wiredConnectionPaths).begin(), wiredConnectionPaths.end());
  m_savedWiredConnectionPaths = std::move(wiredConnectionPaths);

  std::ranges::sort(cellularConnectionPaths);
  cellularConnectionPaths.erase(std::ranges::unique(cellularConnectionPaths).begin(), cellularConnectionPaths.end());
  m_savedCellularConnectionPaths = std::move(cellularConnectionPaths);
  onComplete();
}

void NetworkManagerService::finishRefreshAccessPoints(
    std::vector<AccessPointInfo>& aps, const std::function<void()>& onComplete
) {
  // Deduplicate by SSID, keeping the strongest (and marking active if any entry is active).
  std::vector<AccessPointInfo> deduped;
  deduped.reserve(aps.size());
  for (auto& ap : aps) {
    auto it = std::ranges::find(deduped, ap.ssid, &AccessPointInfo::ssid);
    if (it == deduped.end()) {
      deduped.push_back(std::move(ap));
      continue;
    }
    if (ap.active) {
      if (!it->active || ap.strength > it->strength) {
        *it = std::move(ap);
      } else {
        it->active = true;
      }
      continue;
    }
    if (it->active) {
      continue;
    }
    if (ap.strength > it->strength) {
      it->strength = ap.strength;
      it->path = ap.path;
      it->devicePath = ap.devicePath;
      it->secured = ap.secured;
      it->keyManagement = ap.keyManagement;
    }
  }
  std::ranges::sort(deduped, [](const AccessPointInfo& a, const AccessPointInfo& b) {
    if (a.active != b.active) {
      return a.active;
    }
    return a.strength > b.strength;
  });

  m_accessPoints = std::move(deduped);
  onComplete();
}

void NetworkManagerService::requestRebind() {
  if (!available()) {
    return;
  }
  if (m_rebindInFlight) {
    m_rebindQueued = true;
    return;
  }
  m_rebindInFlight = true;
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    m_nm->callMethodAsync("Get")
        .onInterface(kPropertiesInterface)
        .withArguments(kNmInterface, "PrimaryConnection")
        .uponReplyInvoke([this, lifetimeToken](
                             std::optional<sdbus::Error> err, // NOLINT(performance-unnecessary-value-param)
                             const sdbus::Variant& value
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          std::string primaryPath;
          if (!err.has_value()) {
            try {
              primaryPath = value.get<sdbus::ObjectPath>();
            } catch (const sdbus::Error&) {
            }
          }
          // PrimaryConnection stays "/" until a connection finishes activating,
          // and it points at the VPN when one holds the default route. In both
          // cases resolve the physical ethernet/wifi link instead, so the state
          // (and disconnect target) always describe the physical connection.
          if (primaryPath.empty() || primaryPath == "/") {
            resolvePhysicalPrimary(false, [this](const std::string& connectionPath, const std::string& devicePath) {
              adoptActiveConnection(connectionPath, devicePath);
            });
            return;
          }
          try {
            auto primary = std::shared_ptr<sdbus::IProxy>(
                sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{primaryPath})
            );
            primary->callMethodAsync("GetAll")
                .onInterface(kPropertiesInterface)
                .withArguments(kNmActiveConnectionInterface)
                .uponReplyInvoke(
                    [this, lifetimeToken, primary, primaryPath](
                        std::optional<sdbus::Error> getAllErr, // NOLINT(performance-unnecessary-value-param)

                        std::map<std::string, sdbus::Variant> properties
                    ) {
                      if (lifetimeToken.expired()) {
                        return;
                      }
                      std::string type;
                      std::string devicePath;
                      if (!getAllErr.has_value()) {
                        if (auto typeIt = properties.find("Type"); typeIt != properties.end()) {
                          try {
                            type = typeIt->second.get<std::string>();
                          } catch (const sdbus::Error&) {
                          }
                        }
                        if (auto devIt = properties.find("Devices"); devIt != properties.end()) {
                          try {
                            const auto devices = devIt->second.get<std::vector<sdbus::ObjectPath>>();
                            if (!devices.empty()) {
                              devicePath = devices.front();
                            }
                          } catch (const sdbus::Error&) {
                          }
                        }
                      }
                      if (type == kNmVpnConnectionType || type == kNmWireguardConnectionType) {
                        // A VPN holding the default route must not masquerade as the
                        // physical link; describe the ethernet/wifi device beneath it.
                        resolvePhysicalPrimary(
                            true, [this](const std::string& connectionPath, const std::string& physicalDevicePath) {
                              adoptActiveConnection(connectionPath, physicalDevicePath);
                            }
                        );
                      } else {
                        // Any real default-route link (wired, wireless, bridge, bond, …)
                        // is itself the connection to describe.
                        adoptActiveConnection(primaryPath, devicePath);
                      }
                    }
                );
          } catch (const sdbus::Error&) {
            resolvePhysicalPrimary(true, [this](const std::string& connectionPath, const std::string& devicePath) {
              adoptActiveConnection(connectionPath, devicePath);
            });
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("requestRebind dispatch failed: {}", PrivateQuotes{e.what()});
    m_rebindInFlight = false;
    refresh();
  }
}

void NetworkManagerService::resolvePhysicalPrimary(
    bool allowActivatedAsPrimary, const std::function<void(std::string connectionPath, std::string devicePath)>& done
) {
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    m_nm->callMethodAsync("GetDevices")
        .onInterface(kNmInterface)
        .uponReplyInvoke([this, lifetimeToken, allowActivatedAsPrimary,
                          done](
                             std::optional<sdbus::Error> err, // NOLINT(performance-unnecessary-value-param)
                             const std::vector<sdbus::ObjectPath>& devices
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (err.has_value() || devices.empty()) {
            done({}, {});
            return;
          }

          auto scan = std::make_shared<PhysicalPrimaryScan>();
          scan->pending = static_cast<int>(devices.size());
          scan->done = done;

          for (const auto& devicePath : devices) {
            try {
              auto device =
                  std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, devicePath));
              const std::string& devicePathStr{devicePath};
              device->callMethodAsync("GetAll")
                  .onInterface(kPropertiesInterface)
                  .withArguments(kNmDeviceInterface)
                  .uponReplyInvoke(
                      [lifetimeToken, device, scan, devicePathStr, allowActivatedAsPrimary](
                          std::optional<sdbus::Error> devErr, // NOLINT(performance-unnecessary-value-param)

                          std::map<std::string, sdbus::Variant> properties
                      ) {
                        if (lifetimeToken.expired()) {
                          return;
                        }
                        if (!devErr.has_value()) {
                          std::uint32_t deviceType = 0U;
                          std::uint32_t state = 0U;
                          std::string activePath;
                          if (auto it = properties.find("DeviceType"); it != properties.end()) {
                            try {
                              deviceType = it->second.get<std::uint32_t>();
                            } catch (const sdbus::Error&) {
                            }
                          }
                          if (auto it = properties.find("State"); it != properties.end()) {
                            try {
                              state = it->second.get<std::uint32_t>();
                            } catch (const sdbus::Error&) {
                            }
                          }
                          if (auto it = properties.find("ActiveConnection"); it != properties.end()) {
                            try {
                              activePath = it->second.get<sdbus::ObjectPath>();
                            } catch (const sdbus::Error&) {
                            }
                          }
                          const bool physical = deviceType == kNmDeviceTypeEthernet
                              || deviceType == kNmDeviceTypeWifi
                              || deviceType == kNmDeviceTypeModem;
                          if (physical && !activePath.empty() && activePath != "/") {
                            // Activation tier dominates the device rank, so an activated
                            // link always outranks an activating one no matter the medium.
                            // An activated device only counts as the connected primary
                            // once NM has an established default route; otherwise it may
                            // be a bridge/bond slave that activates long before the link
                            // it feeds is usable.
                            int tier = 0;
                            if (allowActivatedAsPrimary && state == kNmDeviceStateActivated) {
                              tier = 2;
                            } else if (state >= kNmDeviceStatePrepare && state < kNmDeviceStateActivated) {
                              tier = 1;
                            }
                            // Ethernet over wifi over cellular.
                            int deviceRank = 0;
                            if (deviceType == kNmDeviceTypeEthernet) {
                              deviceRank = 2;
                            } else if (deviceType == kNmDeviceTypeWifi) {
                              deviceRank = 1;
                            }
                            const int score = tier > 0 ? (tier * 10) + deviceRank : 0;
                            if (score > scan->score) {
                              scan->score = score;
                              scan->connectionPath = activePath;
                              scan->devicePath = devicePathStr;
                            }
                          }
                        }
                        if (--scan->pending == 0 && scan->done) {
                          scan->done(scan->connectionPath, scan->devicePath);
                        }
                      }
                  );
            } catch (const sdbus::Error&) {
              if (--scan->pending == 0 && scan->done) {
                scan->done(scan->connectionPath, scan->devicePath);
              }
            }
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("resolvePhysicalPrimary dispatch failed: {}", PrivateQuotes{e.what()});
    done({}, {});
  }
}

void NetworkManagerService::adoptActiveConnection(const std::string& connectionPath, const std::string& devicePath) {
  const bool valid = !connectionPath.empty() && connectionPath != "/";
  const std::string normalized = valid ? connectionPath : std::string{};
  if (normalized != m_activeConnectionPath) {
    m_activeConnectionPath = normalized;
    // Safe: adoptActiveConnection only runs in async reply context, never
    // inside this proxy's own signal handler.
    m_activeConnection.reset();
    if (valid) {
      try {
        m_activeConnection = sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{normalized});
        m_activeConnection->uponSignal("PropertiesChanged")
            .onInterface(kPropertiesInterface)
            .call([this](
                      const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                      const std::vector<std::string>& /*invalidatedProperties*/
                  ) {
              if (interfaceName != kNmActiveConnectionInterface) {
                return;
              }
              if (changedProperties.contains("Devices")
                  || changedProperties.contains("State")
                  || changedProperties.contains("Ip4Config")) {
                requestRebind();
              }
            });
      } catch (const sdbus::Error& e) {
        kLog.debug("active connection proxy failed: {}", PrivateQuotes{e.what()});
        m_activeConnection.reset();
      }
    }
  }
  rebindActiveDevice(devicePath);

  m_rebindInFlight = false;
  refresh();
  if (m_rebindQueued) {
    m_rebindQueued = false;
    requestRebind();
  }
}

void NetworkManagerService::rebindActiveDevice(const std::string& devicePath) {
  const std::string normalized = (devicePath.empty() || devicePath == "/") ? std::string{} : devicePath;
  if (normalized == m_activeDevicePath && (normalized.empty() || m_activeDevice != nullptr)) {
    return;
  }
  m_activeDevicePath = normalized;
  m_activeDevice.reset();
  rebindActiveAccessPoint({});

  if (normalized.empty()) {
    return;
  }

  try {
    m_activeDevice = sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{normalized});
    m_activeDevice->uponSignal("PropertiesChanged")
        .onInterface(kPropertiesInterface)
        .call([this](
                  const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                  const std::vector<std::string>& /*invalidatedProperties*/
              ) {
          if (interfaceName == kNmDeviceInterface) {
            if (changedProperties.contains("Ip4Config")
                || changedProperties.contains("State")
                || changedProperties.contains("Interface")) {
              refresh();
            }
          } else if (interfaceName == kNmDeviceWirelessInterface && changedProperties.contains("ActiveAccessPoint")) {
            std::string apPath;
            try {
              apPath = changedProperties.at("ActiveAccessPoint").get<sdbus::ObjectPath>();
            } catch (const sdbus::Error&) {
            }
            rebindActiveAccessPoint(apPath);
            refresh();
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("device proxy failed: {}", PrivateQuotes{e.what()});
    m_activeDevice.reset();
    return;
  }

  // Wireless probe: GetAll on the wireless interface succeeds only for wifi
  // devices and carries ActiveAccessPoint, so no DeviceType read is needed.
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    auto probe = std::shared_ptr<sdbus::IProxy>(
        sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{normalized})
    );
    probe->callMethodAsync("GetAll")
        .onInterface(kPropertiesInterface)
        .withArguments(kNmDeviceWirelessInterface)
        .uponReplyInvoke([this, lifetimeToken, probe, normalized](
                             std::optional<sdbus::Error> err, // NOLINT(performance-unnecessary-value-param)
                             std::map<std::string, sdbus::Variant> properties
                         ) {
          if (lifetimeToken.expired() || err.has_value() || m_activeDevicePath != normalized) {
            return;
          }
          std::string apPath;
          if (auto it = properties.find("ActiveAccessPoint"); it != properties.end()) {
            try {
              apPath = it->second.get<sdbus::ObjectPath>();
            } catch (const sdbus::Error&) {
            }
          }
          rebindActiveAccessPoint(apPath);
          refresh();
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("device wireless probe failed {}: {}", normalized, PrivateQuotes{e.what()});
  }
}

void NetworkManagerService::rebindActiveAccessPoint(const std::string& apPath) {
  if (apPath == m_activeApPath && m_activeAp != nullptr) {
    return;
  }
  m_activeApPath = apPath;
  m_activeAp.reset();
  if (apPath.empty() || apPath == "/") {
    return;
  }
  try {
    m_activeAp = sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{apPath});
    m_activeAp->uponSignal("PropertiesChanged")
        .onInterface(kPropertiesInterface)
        .call([this](
                  const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                  const std::vector<std::string>& /*invalidatedProperties*/
              ) {
          if (interfaceName != kNmAccessPointInterface) {
            return;
          }
          if (changedProperties.contains("Ssid")) {
            refresh();
          } else if (auto it = changedProperties.find("Strength"); it != changedProperties.end() && m_hasStateSnapshot) {
            // The signal carries the value: a full refresh here re-read every access point on each strength step.
            std::uint8_t strength = 0;
            try {
              strength = it->second.get<std::uint8_t>();
            } catch (const sdbus::Error&) {
              return;
            }
            for (auto& ap : m_accessPoints) {
              if (ap.path == m_activeApPath) {
                ap.strength = strength;
              }
            }
            m_state.signalStrength = strength;
            if (m_changeCallback) {
              m_changeCallback(m_state, NetworkChangeOrigin::External);
            }
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("AP proxy failed: {}", PrivateQuotes{e.what()});
    m_activeAp.reset();
  }
}

void NetworkManagerService::readStateAsync(const std::function<void(NetworkState)>& onComplete) {
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  auto next = std::make_shared<NetworkState>();
  next->scanning = m_scanning;
  next->vpn = m_anyVpnConnected ? VpnState::Up : VpnState::Off;
  next->cellularActive = m_anyCellularActive;

  bool vpnFromList = false;
  for (const auto& vpn : m_vpnConnections) {
    if (vpn.active) {
      vpnFromList = true;
      break;
    }
  }

  const std::string activeConnectionPath = m_activeConnectionPath;
  const std::string activeDevicePath = m_activeDevicePath;
  const std::string activeApPath = m_activeApPath;

  auto finish = [lifetimeToken, next, vpnFromList, onComplete] {
    if (lifetimeToken.expired()) {
      return;
    }
    // The VPN state is informational only — an active VPN must not masquerade as
    // physical connectivity (connected/kind describe the physical link).
    if (next->vpn == VpnState::Off && vpnFromList) {
      next->vpn = VpnState::Activating;
    }
    onComplete(std::move(*next));
  };

  auto readActiveAccessPoint = [this, lifetimeToken, next, finish, activeApPath] {
    if (activeApPath.empty() || activeApPath == "/") {
      finish();
      return;
    }

    try {
      auto apProxy = std::shared_ptr<sdbus::IProxy>(
          sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{activeApPath})
      );
      apProxy->callMethodAsync("GetAll")
          .onInterface(kPropertiesInterface)
          .withArguments(kNmAccessPointInterface)
          .uponReplyInvoke([lifetimeToken, next, finish,
                            apProxy](
                               std::optional<sdbus::Error> apErr, // NOLINT(performance-unnecessary-value-param)
                               std::map<std::string, sdbus::Variant> apProperties
                           ) {
            if (lifetimeToken.expired()) {
              return;
            }
            if (!apErr.has_value()) {
              if (auto ssidIt = apProperties.find("Ssid"); ssidIt != apProperties.end()) {
                try {
                  const auto ssidBytes = ssidIt->second.get<std::vector<std::uint8_t>>();
                  next->ssid.assign(ssidBytes.begin(), ssidBytes.end());
                } catch (const sdbus::Error&) {
                }
              }
              if (auto strengthIt = apProperties.find("Strength"); strengthIt != apProperties.end()) {
                try {
                  next->signalStrength = strengthIt->second.get<std::uint8_t>();
                } catch (const sdbus::Error&) {
                }
              }
              if (auto freqIt = apProperties.find("Frequency"); freqIt != apProperties.end()) {
                try {
                  next->frequencyMhz = freqIt->second.get<std::uint32_t>();
                } catch (const sdbus::Error&) {
                }
              }
            }
            finish();
          });
    } catch (const sdbus::Error&) {
      finish();
    }
  };

  auto readDeviceState = [this, lifetimeToken, next, finish, readActiveAccessPoint, activeDevicePath] {
    if (activeDevicePath.empty() || activeDevicePath == "/") {
      finish();
      return;
    }

    try {
      auto deviceProxy = std::shared_ptr<sdbus::IProxy>(
          sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{activeDevicePath})
      );
      deviceProxy->callMethodAsync("GetAll")
          .onInterface(kPropertiesInterface)
          .withArguments(kNmDeviceInterface)
          .uponReplyInvoke([this, lifetimeToken, next, finish, readActiveAccessPoint, deviceProxy](
                               std::optional<sdbus::Error> deviceErr, // NOLINT(performance-unnecessary-value-param)

                               std::map<std::string, sdbus::Variant> deviceProperties
                           ) {
            if (lifetimeToken.expired()) {
              return;
            }
            if (!deviceErr.has_value()) {
              std::uint32_t deviceType = 0U;
              if (auto typeIt = deviceProperties.find("DeviceType"); typeIt != deviceProperties.end()) {
                try {
                  deviceType = typeIt->second.get<std::uint32_t>();
                } catch (const sdbus::Error&) {
                }
              }

              if (auto ifaceIt = deviceProperties.find("Interface"); ifaceIt != deviceProperties.end()) {
                try {
                  next->interfaceName = ifaceIt->second.get<std::string>();
                } catch (const sdbus::Error&) {
                }
              }

              std::string ip4ConfigPath;
              if (auto ip4It = deviceProperties.find("Ip4Config"); ip4It != deviceProperties.end()) {
                try {
                  ip4ConfigPath = ip4It->second.get<sdbus::ObjectPath>();
                } catch (const sdbus::Error&) {
                }
              }

              if (deviceType == kNmDeviceTypeWifi) {
                next->kind = NetworkConnectivity::Wireless;
              } else if (deviceType == kNmDeviceTypeModem) {
                next->kind = NetworkConnectivity::Cellular;
              } else if (
                  deviceType == kNmDeviceTypeEthernet
                  || deviceType == kNmDeviceTypeBridge
                  || deviceType == kNmDeviceTypeBond
                  || deviceType == kNmDeviceTypeTeam
                  || deviceType == kNmDeviceTypeVlan
              ) {
                next->kind = NetworkConnectivity::Wired;
              }
              // Remaining device types (wireguard, tun, …) are VPN/overlay virtual
              // links and must not be reported as wired; kind stays Unknown.

              auto finishAfterIp4 = [lifetimeToken, finish, readActiveAccessPoint, deviceType] {
                if (lifetimeToken.expired()) {
                  return;
                }
                if (deviceType == kNmDeviceTypeWifi) {
                  readActiveAccessPoint();
                } else {
                  finish();
                }
              };

              if (ip4ConfigPath.empty() || ip4ConfigPath == "/") {
                finishAfterIp4();
                return;
              }

              try {
                auto ip4Proxy = std::shared_ptr<sdbus::IProxy>(
                    sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{ip4ConfigPath})
                );
                ip4Proxy->callMethodAsync("GetAll")
                    .onInterface(kPropertiesInterface)
                    .withArguments(k_nmIp4ConfigInterface)
                    .uponReplyInvoke(
                        [lifetimeToken, next, finishAfterIp4, ip4Proxy](
                            std::optional<sdbus::Error> ip4Err, // NOLINT(performance-unnecessary-value-param)

                            std::map<std::string, sdbus::Variant> ip4Properties
                        ) {
                          if (lifetimeToken.expired()) {
                            return;
                          }
                          if (!ip4Err.has_value()) {
                            if (auto addressDataIt = ip4Properties.find("AddressData");
                                addressDataIt != ip4Properties.end()) {
                              try {
                                const auto addressData =
                                    addressDataIt->second.get<std::vector<std::map<std::string, sdbus::Variant>>>();
                                for (const auto& entry : addressData) {
                                  auto addressIt = entry.find("address");
                                  if (addressIt == entry.end()) {
                                    continue;
                                  }
                                  try {
                                    next->ipv4 = addressIt->second.get<std::string>();
                                  } catch (const sdbus::Error&) {
                                  }
                                  if (!next->ipv4.empty()) {
                                    break;
                                  }
                                }
                              } catch (const sdbus::Error&) {
                              }
                            }

                            if (next->ipv4.empty()) {
                              if (auto addressesIt = ip4Properties.find("Addresses");
                                  addressesIt != ip4Properties.end()) {
                                try {
                                  const auto addresses =
                                      addressesIt->second.get<std::vector<std::vector<std::uint32_t>>>();
                                  if (!addresses.empty() && !addresses.front().empty()) {
                                    next->ipv4 = ipv4FromUint(addresses.front().front());
                                  }
                                } catch (const sdbus::Error&) {
                                }
                              }
                            }
                          }
                          finishAfterIp4();
                        }
                    );
                return;
              } catch (const sdbus::Error&) {
              }

              finishAfterIp4();
              return;
            }

            finish();
          });
    } catch (const sdbus::Error&) {
      finish();
    }
  };

  auto readActiveConnectionState = [this, lifetimeToken, next, finish, readDeviceState, activeConnectionPath] {
    if (activeConnectionPath.empty() || activeConnectionPath == "/") {
      readDeviceState();
      return;
    }

    try {
      auto connectionProxy = std::shared_ptr<sdbus::IProxy>(
          sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{activeConnectionPath})
      );
      connectionProxy->callMethodAsync("GetAll")
          .onInterface(kPropertiesInterface)
          .withArguments(kNmActiveConnectionInterface)
          .uponReplyInvoke([lifetimeToken, next, readDeviceState, connectionProxy](
                               std::optional<sdbus::Error> connErr, // NOLINT(performance-unnecessary-value-param)

                               std::map<std::string, sdbus::Variant> connectionProperties
                           ) {
            if (lifetimeToken.expired()) {
              return;
            }
            if (!connErr.has_value()) {
              std::string type;
              if (auto typeIt = connectionProperties.find("Type"); typeIt != connectionProperties.end()) {
                try {
                  type = typeIt->second.get<std::string>();
                } catch (const sdbus::Error&) {
                }
              }

              std::uint32_t state = 0U;
              if (auto stateIt = connectionProperties.find("State"); stateIt != connectionProperties.end()) {
                try {
                  state = stateIt->second.get<std::uint32_t>();
                } catch (const sdbus::Error&) {
                }
              }

              if ((type == "vpn" || type == "wireguard") && next->vpn == VpnState::Off) {
                next->vpn = VpnState::Activating;
              }
              next->connected = state == kNmActiveConnectionStateActivated;
              next->resolving = state == kNmActiveConnectionStateActivating;
            }

            readDeviceState();
          });
    } catch (const sdbus::Error&) {
      readDeviceState();
    }
  };

  try {
    m_nm->callMethodAsync("GetAll")
        .onInterface(kPropertiesInterface)
        .withArguments(kNmInterface)
        .uponReplyInvoke([lifetimeToken, next, readActiveConnectionState](
                             std::optional<sdbus::Error> nmErr, // NOLINT(performance-unnecessary-value-param)

                             std::map<std::string, sdbus::Variant> nmProperties
                         ) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (!nmErr.has_value()) {
            if (auto wirelessEnabledIt = nmProperties.find("WirelessEnabled");
                wirelessEnabledIt != nmProperties.end()) {
              try {
                next->wirelessEnabled = wirelessEnabledIt->second.get<bool>();
              } catch (const sdbus::Error&) {
              }
            }
            if (auto connectivityIt = nmProperties.find("Connectivity"); connectivityIt != nmProperties.end()) {
              try {
                next->internet = internetReachFromNm(connectivityIt->second.get<std::uint32_t>());
              } catch (const sdbus::Error&) {
              }
            }
          }
          next->airplane = !next->wirelessEnabled && areAllRadiosSoftBlocked();
          readActiveConnectionState();
        });
  } catch (const sdbus::Error&) {
    readActiveConnectionState();
  }
}

void NetworkManagerService::beginScan(std::int64_t lastScanBaseline) {
  m_scanning = true;
  m_scanBaselineLastScan = lastScanBaseline;
  m_scanTimeoutTimer.start(kScanTimeout, [this] {
    if (!m_scanning) {
      return;
    }
    kLog.debug("scan timed out after {}s without a LastScan update", kScanTimeout.count());
    endScan();
    m_emitOnNextRefresh = true;
    refresh();
  });
}

void NetworkManagerService::endScan() {
  if (!m_scanning) {
    return;
  }
  m_scanning = false;
  m_scanTimeoutTimer.stop();
}

sdbus::IProxy& NetworkManagerService::system1Network() {
  if (m_system1Network == nullptr) {
    m_system1Network = sdbus::createProxy(m_bus.connection(), kSystem1BusName, kSystem1NetworkPath);
  }
  return *m_system1Network;
}

NetworkChangeOrigin NetworkManagerService::consumeWirelessEnabledChangeOrigin(bool enabled) {
  if (!m_pendingLocalWirelessEnabled.has_value()) {
    return NetworkChangeOrigin::External;
  }
  const bool matchesLocalRequest = *m_pendingLocalWirelessEnabled == enabled;
  m_pendingLocalWirelessEnabled.reset();
  return matchesLocalRequest ? NetworkChangeOrigin::Noctalia : NetworkChangeOrigin::External;
}
