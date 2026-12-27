#pragma once

#include "core/timer_manager.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_types.h"

#include <chrono>

// Keeps the list of networks fresh while a page shows it. NetworkManager itself looks around once a day while connected,
// and refuses a scan now and then, so one request when a page opens can leave the list empty.
class WifiSearch {
public:
  static constexpr int kRestTicks = 12;  // from the end of a scan to the next
  static constexpr int kRetryTicks = 3;  // after a request that started nothing

  void start(INetworkService* network) {
    if (network == m_network) {
      return;
    }
    stop();
    m_network = network;
    if (m_network == nullptr) {
      return;
    }
    m_wait = 0;
    tick();
    m_timer.startRepeating(std::chrono::seconds(1), [this] { tick(); });
  }

  void stop() {
    m_timer.stop();
    m_network = nullptr;
  }

  // One second of the search.
  void tick() {
    if (m_network == nullptr || !m_network->available()) {
      return;
    }
    const NetworkState& state = m_network->state();
    if (!state.wirelessEnabled) {
      m_wait = 0;
      return;
    }
    if (state.scanning) {
      m_wait = kRestTicks;
      return;
    }
    // A scan while the computer joins a network can break the join.
    if (state.resolving || m_wait-- > 0) {
      return;
    }
    m_wait = kRetryTicks;
    m_network->requestScan();
    m_network->checkInternet();
  }

private:
  INetworkService* m_network = nullptr;
  Timer m_timer;
  int m_wait = 0;
};
