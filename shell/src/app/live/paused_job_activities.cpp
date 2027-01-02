#include "app/live/live_sources.h"
#include "i18n/i18n.h"
#include "notification/app_call.h"
#include "notification/notification_manager.h"
#include "shell/live_activity.h"
#include "shell/panel/panel_manager.h"

#include <format>
#include <ranges>
#include <string>
#include <utility>

namespace live_sources {

  // Each resident notice (x-andromeda-resident, a paused job), newest first.
  void addPausedJobs(LiveActivities& live, NotificationManager& notifications, PanelManager& panels) {
    live.add(LiveRank::PausedJobs, [&notifications, &panels](std::vector<LiveActivity>& items, bool watched) {
      const auto glyphFor = [](const std::string& key) {
        return key == "resume" ? "player-play" : key == "stop" ? "player-stop" : "check";
      };
      for (const Notification& notice : notifications.all() | std::views::reverse) {
        if (!notice.resident || appCall(notice).has_value()) {
          continue;
        }
        LiveActivity activity{
            .key = std::format("notice-{}", notice.id),
            .glyph = "player-pause",
            .title = watched ? i18n::tr("live-activity.paused-job") : notice.summary,
            .subtitle = watched ? std::string() : notice.body,
            .open =
                [&panels](wl_output* output) {
                  panels.openPanel("notification-center", PanelOpenRequest{.output = output});
                },
            .compact = LiveActivity::Compact::Status,
        };
        const auto invoke = [&notifications, id = notice.id](std::string key) {
          return [&notifications, id, key = std::move(key)] { (void)notifications.invokeAction(id, key, false); };
        };
        // Pairs of key and label.
        const std::vector<std::string>& actions = notice.actions;
        if (actions.size() >= 2) {
          activity.actionGlyph = glyphFor(actions[0]);
          activity.action = invoke(actions[0]);
        }
        if (actions.size() >= 4) {
          activity.secondaryGlyph = activity.actionGlyph;
          activity.secondaryAction = activity.action;
          activity.actionGlyph = glyphFor(actions[2]);
          activity.action = invoke(actions[2]);
          activity.actionDestructive = actions[2] == "stop";
        }
        items.push_back(std::move(activity));
      }
    });
  }

} // namespace live_sources
