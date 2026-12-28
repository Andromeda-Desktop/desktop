#pragma once

#include <functional>

class IpcService;
class NotificationManager;

struct NotificationIpcHooks {
  // Do Not Disturb or the focus changed: the bar and an open Control Center show it.
  std::function<void()> modeChanged;
  // The active notifications changed: an open Control Center lists them.
  std::function<void()> activeChanged;
  std::function<void()> historyCleared;
  std::function<void(bool enabled)> dndFeedback;
};

// `andromeda-shell msg notification-*` and `focus-start`, `focus-end`, `focus-status`.
void registerNotificationIpc(IpcService& ipc, NotificationManager& notifications, NotificationIpcHooks hooks);
