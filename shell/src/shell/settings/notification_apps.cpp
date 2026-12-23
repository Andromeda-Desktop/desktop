#include "shell/settings/notification_apps.h"

#include "i18n/i18n.h"
#include "notification/notification_filter.h"
#include "system/desktop_entry.h"

#include <algorithm>

namespace settings::notification_apps {

  const DesktopEntry* appOf(std::span<const DesktopEntry> entries, const NotificationFilterConfig& rule) {
    const std::string match = normalizeNotificationMatchToken(rule.match);
    if (match.empty()) {
      return nullptr;
    }
    for (const auto field : {&DesktopEntry::idLower, &DesktopEntry::nameLower}) {
      const auto found = std::ranges::find_if(entries, [&](const DesktopEntry& entry) {
        return !entry.hidden && entry.*field == match;
      });
      if (found != entries.end()) {
        return &*found;
      }
    }
    return nullptr;
  }

  std::string title(std::span<const DesktopEntry> entries, const NotificationFilterConfig& rule) {
    if (const DesktopEntry* app = appOf(entries, rule); app != nullptr) {
      return app->name;
    }
    return rule.name.empty() ? i18n::tr("settings.notifications.filter.unnamed") : rule.name;
  }

  NotificationFilterConfig ruleFor(const DesktopEntry& entry) {
    NotificationFilterConfig rule;
    rule.match = normalizeNotificationMatchToken(entry.id);
    return rule;
  }

} // namespace settings::notification_apps
