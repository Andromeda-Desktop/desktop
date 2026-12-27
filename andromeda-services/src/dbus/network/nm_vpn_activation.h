#pragma once

#include "dbus/network/network_types.h"
#include "dbus/network/nm_profile.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/Types.h>
#include <string>

class SystemBus;

// Connects VPN profiles of the running NetworkManager and says why one did not connect. NetworkManager accepts a VPN
// at once and fails it later, only in the state of its active connection, so each attempt is followed to its end.
class NmVpnActivation {
public:
  struct Hooks {
    // The attempt for this profile failed; runs once per attempt.
    std::function<void(const std::string& profilePath, VpnFailureKind kind)> failed;
    // NetworkManager took or refused the request.
    std::function<void()> answered;
    // A saved VPN is connected, whoever connected it.
    std::function<void(const std::string& profilePath)> cameUp;
    // One that was turned off before NetworkManager answered is on its way after all.
    std::function<void(const std::string& profilePath)> unwanted;
    // It is no longer, or an attempt ended without a failure; nullopt when the user turned it off, here or in another
    // program, or removed the profile.
    std::function<void(const std::string& profilePath, std::optional<VpnFailureKind> kind)> ended;
    // An attempt ended before it connected and without a failure; runs before `ended`.
    std::function<void(const std::string& profilePath)> abandoned;
  };

  NmVpnActivation(SystemBus& bus, Hooks hooks);
  ~NmVpnActivation();

  NmVpnActivation(const NmVpnActivation&) = delete;
  NmVpnActivation& operator=(const NmVpnActivation&) = delete;

  // An active connection found connected, which this did not start.
  void follow(const std::string& activePath, const std::string& profilePath);

  // False when the request could not be sent.
  bool activate(const std::string& profilePath);
  // The requests for this profile that NetworkManager has not answered yet are no longer wanted.
  void turnOff(const std::string& profilePath);

  struct TrialHooks {
    // NetworkManager holds the unsaved profile at this path.
    std::function<void(const std::string& profilePath)> added;
    // Connected (nullopt), or why not; runs once.
    std::function<void(std::optional<VpnFailureKind>)> ended;
  };
  // Connects a profile that NetworkManager keeps in memory only. `hooks` is told instead of Hooks::failed.
  void tryUnsaved(const nm_profile::Settings& settings, TrialHooks hooks);

private:
  struct Attempt {
    std::string profilePath;
    std::uint32_t reason = 0;
    std::function<void(std::optional<VpnFailureKind>)> ended = nullptr; // A trial's; empty for a saved profile.
  };
  struct Early {
    std::uint32_t state = 0;
    std::uint32_t reason = 0;
  };

  void onStateChanged(const std::string& activePath, std::uint32_t state, std::uint32_t reason);
  void begin(const std::string& activePath, Attempt attempt);
  void answered();
  void fail(const Attempt& attempt);

  SystemBus& m_bus;
  Hooks m_hooks;
  sdbus::Slot m_stateChanged;
  std::map<std::string, Attempt> m_attempts; // by active connection path
  struct Up {
    std::string profilePath;
    std::uint32_t reason = 0;
  };
  std::map<std::string, Up> m_up; // by active connection path
  // Connections that came up or ended while a request was still unanswered: the signal can come before the reply names
  // them.
  std::map<std::string, Early> m_early;
  int m_unanswered = 0;
  // By profile, the requests sent while one was unanswered; true once the profile was turned off after the request.
  std::multimap<std::string, std::shared_ptr<bool>> m_waiting;
  std::shared_ptr<int> m_alive;
};
