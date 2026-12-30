#pragma once

#include "dbus/network/network_types.h"
#include "dbus/network/openvpn_config.h"
#include "dbus/network/openvpn_import.h"
#include "dbus/network/wireguard_config.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

struct OpenVpnDraft {
  openvpn_import::Profile profile;
  std::vector<std::string> servers; // host:port
  std::vector<std::string> dns;
  std::vector<std::string> dnsSearch;
  bool asksSignIn = false; // The server wants a user name and a password.
  std::string userName;
  std::string password; // Empty: asked at each connect.
  std::optional<std::string> codeQuestion;
  bool codeVisible = false;
};

// A VPN that is read and reviewed, not yet saved.
struct VpnDraft {
  std::string uuid; // Also names its certificate directory (openvpn_import).
  std::string name;
  std::variant<wireguard_config::Config, OpenVpnDraft> config;
  // False: only the VPN's own networks go through it.
  bool everything = true;
  // The file wants to run commands. They are not in the draft.
  bool commandsLeftOut = false;
  VpnTurnOn turnOn = VpnTurnOn::Never;
};

struct VpnDetails {
  std::string path;
  std::string uuid;
  std::string name;
  VpnKind kind = VpnKind::Other;
  std::vector<std::string> servers;
  std::vector<std::string> networks; // CIDR; empty when everything goes through it.
  bool everything = true;
  // Everything goes through it, but nothing stops IPv6 from going around it when the VPN has none. Never of a VPN that
  // was added here; VpnChange::everything ends it.
  bool ipv6Around = false;
  bool canChooseTraffic = false; // WireGuard's file decides; OpenVPN's user can.
  std::string userName;
  bool asksSignIn = false;
  bool asksCode = false; // A code goes with the password, so the password is asked each time too.
  bool savesPassword = false;
  bool ownedByUser = false; // Saved for this user alone.
  VpnTurnOn turnOn = VpnTurnOn::Never;
};

// What changes about a saved VPN; unset fields stay.
struct VpnChange {
  std::optional<std::string> name;
  std::optional<bool> everything; // True also blocks IPv6 outside the VPN. WireGuard knows only true.
  std::optional<std::string> userName;
  std::optional<std::string> password; // Saved; empty: asked at each connect.
  std::optional<VpnTurnOn> turnOn;

  bool operator==(const VpnChange&) const = default;
};

enum class VpnCheckStep : std::uint8_t { FindingServer, Connecting, WaitingForAnswer, Connected };

struct VpnCheckFailure {
  VpnCheckStep at = VpnCheckStep::FindingServer;
  VpnFailureKind kind = VpnFailureKind::Other;
};

// Adds, tries, changes and removes saved VPNs. Every callback runs on the main loop, once unless it says otherwise,
// and never after the service is gone.
class VpnSetup {
public:
  virtual ~VpnSetup() = default;

  struct CheckCallbacks {
    std::function<void(VpnCheckStep)> step; // Each step as it begins; Connected ends the check.
    std::function<void(VpnCheckFailure)> failed;
    std::function<void()> ruleNotSaved; // The VPN is saved, but its rule to turn on by itself is not.
  };
  // Connects the draft without saving it. When it connects it is saved and stays on; when it fails nothing is left.
  // A new check ends the one before it.
  virtual void checkAndAdd(const VpnDraft& draft, CheckCallbacks callbacks) = 0;
  virtual void cancelCheck() = 0;

  using Done = std::function<void(bool success)>;
  // `ruleNotSaved` as in CheckCallbacks; the VPN is added all the same.
  virtual void addUnchecked(const VpnDraft& draft, Done done, std::function<void()> ruleNotSaved) = 0;
  virtual void remove(const std::string& path, Done done) = 0;
  virtual void change(const std::string& path, const VpnChange& change, Done done) = 0;
  virtual void requestDetails(const std::string& path, std::function<void(std::optional<VpnDetails>)> done) = 0;
};
