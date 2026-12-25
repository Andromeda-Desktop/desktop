#pragma once

#include "dbus/network/nm_vpn_secrets.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class SystemBus;

// NetworkManager secret agent. Registers with org.freedesktop.NetworkManager.AgentManager
// on the system bus and asks the user for what a VPN needs to connect: the settings "vpn" and
// "wireguard". A Wi-Fi key is typed before the join, so the Wi-Fi settings are answered without a prompt.
//
// The agent is single-slot: one in-flight prompt at a time. Additional GetSecrets
// calls while a prompt is open are rejected with NoSecrets, letting NM fall back
// to its own credential store.
//
// Lifecycle:
//   1. NM calls GetSecrets -> onRequest(SecretRequest) fires on the main thread
//   2. UI prompts user, calls submit() or cancel()
//   3. Deferred sdbus::Result replies to NM
class NetworkSecretAgent {
public:
  struct SecretRequest {
    std::uint64_t id = 0; // Counts up from 1.
    std::string name;     // The VPN's name.
    nm_vpn_secrets::Ask ask;
  };

  // Runs when a request arrives and when it ends (nullptr): answered, cancelled, or withdrawn by NetworkManager.
  using RequestCallback = std::function<void(const SecretRequest* request)>;

  explicit NetworkSecretAgent(SystemBus& bus);
  ~NetworkSecretAgent();

  NetworkSecretAgent(const NetworkSecretAgent&) = delete;
  NetworkSecretAgent& operator=(const NetworkSecretAgent&) = delete;

  void setRequestCallback(RequestCallback callback);

  // Reply paths for the pending request. Safe no-ops if nothing is pending.
  // `values` in the order of the request's fields; wiped here once NetworkManager has them.
  void submit(std::vector<std::string> values);
  void cancel();

  // Null when nothing is pending.
  [[nodiscard]] const SecretRequest* pendingRequest() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
