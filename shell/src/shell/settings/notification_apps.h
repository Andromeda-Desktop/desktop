#pragma once

#include "config/config_types.h"

#include <span>
#include <string>
#include <vector>

struct DesktopEntry;

// The notification rules as the Apps card shows them: one row per rule, named after its app where it has one.
namespace settings::notification_apps {

  // The installed app a rule is about; null when the rule matches by something else.
  [[nodiscard]] const DesktopEntry*
  appOf(std::span<const DesktopEntry> entries, const NotificationFilterConfig& rule);

  // The app's name, or the rule's own name when it has no app.
  [[nodiscard]] std::string title(std::span<const DesktopEntry> entries, const NotificationFilterConfig& rule);

  // The rule added for a picked app: it changes nothing until one of its choices does.
  [[nodiscard]] NotificationFilterConfig ruleFor(const DesktopEntry& entry);

} // namespace settings::notification_apps
