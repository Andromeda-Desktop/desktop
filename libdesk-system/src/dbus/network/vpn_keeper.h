#pragma once

#include "core/timer_manager.h"
#include "dbus/network/network_types.h"

#include <chrono>
#include <functional>
#include <map>
#include <string>

// Turns VPNs on by their rule and brings back one that dropped. It decides only; the hooks do the work.
class VpnKeeper {
public:
  struct Hooks {
    std::function<void(const std::string& path)> connect;
    // The VPN went away while the network is up: what went through it now goes past it.
    std::function<void(const std::string& path)> dropped;
    // It does not come back; the reason is why the last try failed.
    std::function<void(const std::string& path, VpnFailureKind kind)> gaveUp;
  };

  // The network this computer is on, without any VPN.
  struct Link {
    bool online = false;
    std::string id; // Changes when another network is joined.
    bool openWifi = false;

    bool operator==(const Link&) const = default;
  };

  static constexpr int kTries = 3;

  explicit VpnKeeper(Hooks hooks) : m_hooks(std::move(hooks)) {}

  // Saved VPNs with their rules; one that is no longer there is forgotten.
  void setRules(std::map<std::string, VpnTurnOn> rules);
  void setLink(const Link& link);
  // NetworkManager went away: its next instance can give the same paths to other profiles.
  void forgetAll();

  void cameUp(const std::string& path);
  void ended(const std::string& path);
  // The user turned it on or off. Off holds until another network is joined.
  void userOn(const std::string& path);
  void userOff(const std::string& path);
  // True when the keeper goes on trying, so nothing needs to be said about this failure.
  bool failed(const std::string& path, VpnFailureKind kind);

  // It went away by itself on this network, and is not back.
  [[nodiscard]] bool dropped(const std::string& path) const;

private:
  struct Vpn {
    VpnTurnOn rule = VpnTurnOn::Never;
    bool up = false;
    bool wanted = false;  // It dropped and is tried again.
    bool lost = false;    // It dropped and does not come back.
    bool trying = false;  // A connect by the keeper is on its way.
    bool refused = false; // The user turned it off on this network.
    bool tell = false;    // It dropped while online, and `dropped` is still to be said.
    int tries = 0;
    Timer retry;
  };

  void tryLater(const std::string& path, Vpn& vpn, std::chrono::milliseconds delay);
  void applyRules();

  Hooks m_hooks;
  Link m_link;
  std::map<std::string, Vpn> m_vpns;
};
