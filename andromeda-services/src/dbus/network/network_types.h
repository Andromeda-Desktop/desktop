#pragma once

#include "dbus/network/enterprise_credentials.h"
#include "dbus/network/network_manager_security.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct AccessPointInfo {
  std::string path;       // Backend access point object path.
  std::string devicePath; // Backend device object path this AP belongs to.
  std::string ssid;
  std::uint8_t strength = 0; // 0..100
  bool secured = false;
  // How the AP wants to be authenticated, derived from its RSN flags. Drives both
  // the credential form the UI shows and the NM key-mgmt value we write. A single
  // enum rather than parallel bools so contradictory states cannot be built.
  network_manager_security::KeyManagement keyManagement = network_manager_security::KeyManagement::Psk;
  bool active = false;

  [[nodiscard]] bool isEnterprise() const noexcept { return network_manager_security::isEnterprise(keyManagement); }

  // True when the UI should collect credentials before connecting. OWE stays
  // secured (lock icon) but has no password to ask for.
  [[nodiscard]] bool requiresCredentials() const noexcept {
    return network_manager_security::requiresCredentials(secured, keyManagement);
  }

  bool operator==(const AccessPointInfo&) const = default;
};

enum class VpnKind : std::uint8_t { WireGuard, OpenVpn, Other };

// Why a VPN did not connect.
enum class VpnFailureKind : std::uint8_t {
  Rejected,       // The server refused the user name, password or code.
  NoSecret,       // The password was not typed.
  NoAnswer,       // The server did not answer in time.
  ServerNotFound, // The server's name does not exist.
  BadAddress,     // The server's or the profile's IP settings cannot be used.
  ProgramMissing, // The NetworkManager plugin for this kind of VPN is not installed.
  ProgramStopped, // The VPN's program did not start, or gave up.
  NoNetwork,      // This computer is not connected to a network.
  NotAllowed,     // NetworkManager does not let this user connect it.
  Other,
};

// When a VPN connects without being asked.
enum class VpnTurnOn : std::uint8_t { Never, OpenWifi, Always };

struct VpnConnectionInfo {
  std::string path; // Backend settings connection object path.
  std::string name;
  VpnKind kind = VpnKind::Other;
  std::string interfaceName; // WireGuard's; empty when the profile sets none.
  bool active = false; // Connected, or connecting
  bool connected = false;
  VpnTurnOn turnOn = VpnTurnOn::Never;
  bool dropped = false; // It went away by itself.
  std::optional<VpnFailureKind> failure; // Why its last connect failed; unset once it is tried again.

  bool operator==(const VpnConnectionInfo&) const = default;
};

// A saved Wi-Fi or wired profile.
struct SavedNetwork {
  std::string path; // Backend settings connection object path.
  std::string uuid;
  std::string name;
  bool wired = false;
  bool primary = false; // The connection in use, under a VPN too, is this one's.

  bool operator==(const SavedNetwork&) const = default;
};

enum class NetworkConnectivity {
  Unknown = 0,
  None = 1,
  Wired = 2,
  Wireless = 3,
  Cellular = 4,
};

// Activating: NetworkManager has a VPN connection that is not up yet (no routes, or waiting for a secret).
// Dropped: one went away by itself and is not back; no other is up.
enum class VpnState : std::uint8_t { Off, Activating, Up, Dropped };

// nm-dbus-interface.h NMActiveConnectionStateReason; nullopt when the user or a removed profile ended it.
[[nodiscard]] constexpr std::optional<VpnFailureKind> vpnFailureKind(std::uint32_t activeReason) noexcept {
  switch (activeReason) {
  case 2:  // USER_DISCONNECTED
  case 11: // CONNECTION_REMOVED
    return std::nullopt;
  case 3:  // DEVICE_DISCONNECTED
  case 12: // DEPENDENCY_FAILED
    return VpnFailureKind::NoNetwork;
  case 4: // SERVICE_STOPPED
  case 7: // SERVICE_START_TIMEOUT
  case 8: // SERVICE_START_FAILED
    return VpnFailureKind::ProgramStopped;
  case 5: // IP_CONFIG_INVALID
    return VpnFailureKind::BadAddress;
  case 6: // CONNECT_TIMEOUT
    return VpnFailureKind::NoAnswer;
  case 9: // NO_SECRETS
    return VpnFailureKind::NoSecret;
  case 10: // LOGIN_FAILED
    return VpnFailureKind::Rejected;
  default:
    return VpnFailureKind::Other;
  }
}

// What the primary connection reaches: NetworkManager's Connectivity property (NMConnectivityState 0..4).
enum class InternetReach : std::uint8_t { Unknown, None, Portal, Limited, Full };

[[nodiscard]] constexpr InternetReach internetReachFromNm(std::uint32_t connectivity) noexcept {
  return connectivity <= 4 ? static_cast<InternetReach>(connectivity) : InternetReach::Unknown;
}

// Why the last Wi-Fi join failed, from the NMDeviceStateReason the device reported.
enum class JoinFailureKind : std::uint8_t {
  Rejected,        // The network or its RADIUS server refused the sign-in.
  BadCertificate,  // A certificate or private key could not be used.
  UntrustedServer, // The RADIUS server's certificate failed verification.
  NoAnswer,        // The network did not answer in time.
  NotFound,
  NoAddress, // Joined, but no IP configuration arrived.
  Other,
};

// One rule for both the notification text and the failure the UI reads (nm-dbus-interface.h NMDeviceStateReason).
[[nodiscard]] constexpr JoinFailureKind joinFailureKind(std::uint32_t nmDeviceReason) noexcept {
  switch (nmDeviceReason) {
  case 7:  // NO_SECRETS
  case 8:  // SUPPLICANT_DISCONNECT
  case 10: // SUPPLICANT_FAILED
    return JoinFailureKind::Rejected;
  case 9: // SUPPLICANT_CONFIG_FAILED
    return JoinFailureKind::BadCertificate;
  case 11: // SUPPLICANT_TIMEOUT
    return JoinFailureKind::NoAnswer;
  case 53: // SSID_NOT_FOUND
    return JoinFailureKind::NotFound;
  case 5:  // IP_CONFIG_UNAVAILABLE
  case 15: // DHCP_START_FAILED
  case 16: // DHCP_ERROR
  case 17: // DHCP_FAILED
    return JoinFailureKind::NoAddress;
  default:
    return JoinFailureKind::Other;
  }
}

// Kind for a join NetworkManager refused before any device activation began, from the D-Bus error name.
// `certificateJoin`: the attempt carried a client certificate and key, so a rejected setting means one of them.
[[nodiscard]] constexpr JoinFailureKind
joinFailureKindForRequestError(std::string_view dbusErrorName, bool certificateJoin) noexcept {
  if (dbusErrorName == "org.freedesktop.DBus.Error.NoReply" || dbusErrorName == "org.freedesktop.DBus.Error.Timeout") {
    return JoinFailureKind::NoAnswer;
  }
  if (certificateJoin
      && (dbusErrorName == "org.freedesktop.NetworkManager.Settings.Connection.InvalidProperty"
          || dbusErrorName == "org.freedesktop.NetworkManager.Settings.Connection.MissingProperty"
          || dbusErrorName == "org.freedesktop.NetworkManager.Settings.Connection.InvalidSetting"
          || dbusErrorName == "org.freedesktop.NetworkManager.Settings.Connection.MissingSetting")) {
    return JoinFailureKind::BadCertificate;
  }
  return JoinFailureKind::Other;
}

// The certificate chain a RADIUS server showed: its own certificate and the top one, as DER.
struct ServerChain {
  std::vector<std::uint8_t> leafDer;
  std::vector<std::uint8_t> anchorDer;
  std::string anchorSha256; // Lowercase hex of anchorDer.

  bool operator==(const ServerChain&) const = default;
};

struct JoinFailure {
  std::string ssid;
  // The EAP method the failed attempt used; empty when it was not an enterprise sign-in made here (a saved profile
  // or a password network), because the profile's own method is not read.
  std::optional<network_enterprise::EapMethod> method;
  JoinFailureKind kind = JoinFailureKind::Other;
  // Set only for UntrustedServer, when the attempt used the system store so trusting the chain can be offered.
  std::optional<ServerChain> server;

  bool operator==(const JoinFailure&) const = default;
};

struct NetworkState {
  NetworkConnectivity kind = NetworkConnectivity::Unknown;
  InternetReach internet = InternetReach::Unknown;
  bool airplane = false; // every radio is soft-blocked (rfkill)
  bool connected = false;
  bool resolving = false; // active connection is activating, not yet connected
  bool wirelessEnabled = false;
  bool scanning = false;
  VpnState vpn = VpnState::Off;
  bool cellularActive = false;     // a cellular (gsm) connection is active or activating, primary or not
  std::string ssid;                // Wi-Fi only
  std::string ipv4;                // dotted-quad of first address; empty if none
  std::string interfaceName;       // e.g. "wlan0", "eth0"
  std::uint8_t signalStrength = 0; // 0..100, Wi-Fi only
  // Operating frequency of the associated BSS. Wi-Fi only; 0 when the backend
  // does not report one.
  std::uint32_t frequencyMhz = 0;
  // The last failed join; cleared when a new attempt for that network starts or it connects.
  std::optional<JoinFailure> joinFailure;

  bool operator==(const NetworkState&) const = default;
};

struct IpAddressInfo {
  std::string address;
  std::uint32_t prefix = 0;

  bool operator==(const IpAddressInfo&) const = default;
};

// What the connected network looks like on the wire. A backend that cannot know a field leaves it empty or nullopt.
struct ConnectionDetails {
  std::vector<IpAddressInfo> ipv4;
  std::vector<IpAddressInfo> ipv6;
  std::string gateway;
  std::vector<std::string> dns;
  std::string macAddress;
  std::optional<std::uint32_t> linkSpeedMbps;
  std::optional<std::uint32_t> frequencyMhz;
  std::string security; // "wpa-psk", "sae", "owe", "wpa-eap", "wpa-eap-suite-b-192", "open"; empty when unknown
  std::optional<bool> autoconnect;

  bool operator==(const ConnectionDetails&) const = default;
};

enum class NetworkChangeOrigin : std::uint8_t {
  External,
  Noctalia,
};
