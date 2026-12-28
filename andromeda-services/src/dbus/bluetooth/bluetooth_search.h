#pragma once

#include "dbus/bluetooth/bluetooth_service.h"

#include <chrono>

// The search for devices that a page runs while it shows them. It stops only a search it started itself.
class BluetoothSearch {
public:
  void keep(BluetoothService* bluetooth) {
    constexpr auto kRetry = std::chrono::seconds(5);
    const auto now = std::chrono::steady_clock::now();
    if (bluetooth == nullptr || bluetooth->state().discovering || now - m_attempt < kRetry) {
      return;
    }
    m_attempt = now;
    m_bluetooth = bluetooth;
    m_bluetooth->startDiscovery();
  }

  // Not gated on state().discovering: that turns true only when BlueZ's property change arrives, so a page left right
  // after StartDiscovery would otherwise leave its search running with nothing to stop it.
  void stop() {
    if (m_bluetooth != nullptr) {
      m_bluetooth->stopDiscovery();
    }
    m_bluetooth = nullptr;
  }

  // The adapter went off, and its search with it.
  void forget() { m_bluetooth = nullptr; }

private:
  BluetoothService* m_bluetooth = nullptr;
  std::chrono::steady_clock::time_point m_attempt;
};
