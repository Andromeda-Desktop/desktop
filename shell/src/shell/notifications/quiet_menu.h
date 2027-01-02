#pragma once

#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "ui/controls/context_menu.h"

#include <cstdint>
#include <ctime>
#include <format>
#include <optional>
#include <string>
#include <vector>

// The menu that quiets the app of one notification, from its card in the notification center or its banner.
namespace quiet_menu {

  enum Choice : std::int32_t { Hour = 1, Tomorrow, Always, Unmute, PopUps, Settings };

  // "until 15:00", or "until turned back on" without an end.
  [[nodiscard]] inline std::string untilText(const AppMute& mute) {
    if (!mute.untilEpochSec.has_value()) {
      return i18n::tr("notifications.quiet.on");
    }
    const auto at = static_cast<std::time_t>(*mute.untilEpochSec);
    std::tm local{};
    localtime_r(&at, &local);
    return i18n::tr("notifications.quiet.until", "time", std::format("{}:{:02}", local.tm_hour, local.tm_min));
  }

  [[nodiscard]] inline std::vector<ContextMenuControlEntry> entries(const NotificationManager& notifications, const AppMute& app) {
    std::vector<ContextMenuControlEntry> rows;
    rows.push_back({.id = -1, .label = i18n::tr("notifications.quiet.title", "app", app.name), .header = true});
    const AppMute* mute = notifications.appMute(app.app);
    rows.push_back({.id = Hour, .label = i18n::tr("notifications.quiet.hour")});
    rows.push_back({.id = Tomorrow, .label = i18n::tr("notifications.quiet.tomorrow")});
    rows.push_back({.id = Always, .label = i18n::tr("notifications.quiet.always")});
    if (mute != nullptr) {
      rows.push_back({.id = -1, .separator = true});
      rows.push_back({.id = Unmute, .label = i18n::tr("notifications.quiet.unmute")});
    }
    rows.push_back({.id = -1, .separator = true});
    rows.push_back({.id = PopUps, .label = i18n::tr("notifications.quiet.pop-ups"), .checkmark = true,
                    .toggleState = notifications.popupsAllowed(app.app) ? 1 : 0});
    rows.push_back({.id = Settings, .label = i18n::tr("control-center.detail.focus.settings")});
    return rows;
  }

  // Applies a mute choice; false for a choice that changes no mute (Settings).
  inline bool apply(NotificationManager& notifications, AppMute app, std::int32_t choice) {
    const std::time_t now = std::time(nullptr);
    switch (choice) {
    case Hour:
      app.untilEpochSec = now + 3600;
      break;
    case Tomorrow:
      app.untilEpochSec = nextMorning(now);
      break;
    case Always:
      app.untilEpochSec.reset();
      break;
    case Unmute:
      notifications.unmuteApp(app.app);
      return true;
    case PopUps: {
      const bool allow = !notifications.popupsAllowed(app.app);
      notifications.setPopupsAllowed(app, allow);
      if (allow) {
        notifications.unmuteApp(app.app);
      }
      return true;
    }
    default:
      return false;
    }
    notifications.muteApp(std::move(app));
    return true;
  }

} // namespace quiet_menu
