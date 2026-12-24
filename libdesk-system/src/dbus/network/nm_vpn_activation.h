#pragma once

#include "dbus/network/network_types.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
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
  };

  NmVpnActivation(SystemBus& bus, Hooks hooks);
  ~NmVpnActivation();

  NmVpnActivation(const NmVpnActivation&) = delete;
  NmVpnActivation& operator=(const NmVpnActivation&) = delete;

  // False when the request could not be sent.
  bool activate(const std::string& profilePath);

private:
  struct Attempt {
    std::string profilePath;
    std::uint32_t reason = 0;
  };

  void onStateChanged(const std::string& activePath, std::uint32_t state, std::uint32_t reason);
  void begin(const std::string& activePath, const std::string& profilePath);
  void fail(const std::string& profilePath, std::uint32_t reason);

  SystemBus& m_bus;
  Hooks m_hooks;
  sdbus::Slot m_stateChanged;
  std::map<std::string, Attempt> m_attempts; // by active connection path
  // Connections that ended while a request was still unanswered: the signal can come before the reply names them.
  std::map<std::string, std::uint32_t> m_endedEarly;
  int m_unanswered = 0;
  std::shared_ptr<int> m_alive;
};
