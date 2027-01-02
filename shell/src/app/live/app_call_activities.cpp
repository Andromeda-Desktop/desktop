#include "app/live/live_sources.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "shell/live_activity.h"
#include "shell/panel/panel_manager.h"

#include <chrono>
#include <format>
#include <map>
#include <string>
#include <utility>

namespace live_sources {

  void addAppCalls(LiveActivities& live, NotificationManager& notifications, const PanelManager& panels) {
    // When each running call was first seen to run: an app replaces its notification while the call goes on.
    using Starts = std::map<std::uint32_t, std::chrono::steady_clock::time_point>;
    live.add(LiveRank::AppCall, [&notifications, &panels, starts = Starts{}](std::vector<LiveActivity>& items, bool watched) mutable {
      Starts running;
      for (const AppCall& call : notifications.calls()) {
        // The app brings its window forward with the press's token.
        const auto press = [&notifications, &panels, id = call.notification](const std::string& key) {
          return [&notifications, &panels, id, key] {
            panels.requestUserActivationToken([&notifications, id, key](const std::string& token) {
              (void)notifications.invokeAction(id, key, token, false);
            });
          };
        };
        LiveActivity activity{
            .key = std::format("app-call-{}", call.notification),
            .glyph = "phone",
            .title = watched ? i18n::tr("live-activity.call") : call.caller,
            .subtitle = !call.ringing ? call.app
                : watched              ? i18n::tr("live-activity.call-incoming")
                                       : std::format("{} · {}", i18n::tr("live-activity.call-incoming"), call.app),
            .nameless = watched,
            .placeSubtitle = call.ringing ? i18n::tr("live-activity.call-incoming") : std::string(),
            .overFullscreen = call.ringing,
            .appId = call.desktopEntry,
        };
        if (call.opens) {
          activity.open = [open = press("default")](wl_output*) { open(); };
        }
        if (call.ringing) {
          activity.actionGlyph = "phone";
          activity.action = press(call.answer);
          activity.actionGood = true;
          if (!call.end.empty()) {
            activity.secondaryGlyph = "phone-off";
            activity.secondaryAction = press(call.end);
            activity.secondaryDestructive = true;
          }
        } else {
          const auto known = starts.find(call.notification);
          activity.since = known != starts.end() ? known->second : std::chrono::steady_clock::now();
          running.emplace(call.notification, *activity.since);
          if (!call.end.empty()) {
            activity.actionGlyph = "phone-off";
            activity.action = press(call.end);
            activity.actionDestructive = true;
          }
        }
        items.push_back(std::move(activity));
      }
      starts = std::move(running);
    });
  }

} // namespace live_sources
