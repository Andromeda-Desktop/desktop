#pragma once

#include "notification/notification.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

// What a notification is to the user: its section in the notification center, and whether it may interrupt.
// Message: a person wrote it. Alert: it is about now (a call, an alarm, an event, a sign-in code, a warning, an answer of
// the desktop). Quiet: everything else; it gets no banner and no sound unless the user lets its app.
enum class NotificationKind : std::uint8_t { Message, Alert, Quiet };

struct NotificationKindFields {
  NotificationOrigin origin = NotificationOrigin::External;
  Urgency urgency = Urgency::Normal;
  std::string_view appName;
  std::string_view desktopEntry;
  std::string_view category; // freedesktop, portal or Android
  std::string_view summary;
  std::string_view body;
  std::span<const std::string> actions; // pairs: [key, label, ...]
};

[[nodiscard]] NotificationKind notificationKind(const NotificationKindFields& fields);
[[nodiscard]] NotificationKind notificationKind(const Notification& notification);
