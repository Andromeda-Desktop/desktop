#pragma once

#include "dbus/bluetooth/bluetooth_agent.h"

#include <cstdint>
#include <functional>
#include <string>

class NotificationManager;

// Brings a Bluetooth pairing question on screen when it comes while the Bluetooth page, the one place that answers it,
// is not open. A pairing the user started opens the page. One that comes from outside must not take the keyboard, so it
// is a notification whose button opens the page.
class BluetoothPairingNotice {
public:
  struct Hooks {
    std::function<bool()> pageShown;
    // Nothing else is open that the page would replace.
    std::function<bool()> pageMayOpen;
    std::function<void()> openPage;
  };

  BluetoothPairingNotice(NotificationManager& notifications, Hooks hooks);

  // The question as the agent has it now; an empty one when it has ended. Asks once per question.
  void show(const BluetoothPairingRequest& request, const std::string& device, bool startedHere);

private:
  NotificationManager& m_notifications;
  Hooks m_hooks;
  std::uint64_t m_request = 0;
  std::uint32_t m_notification = 0;
};
