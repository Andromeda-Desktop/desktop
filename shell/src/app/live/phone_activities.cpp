#include "app/live/live_sources.h"
#include "dbus/link/link_service.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "shell/live_activity.h"
#include "shell/panel/panel_manager.h"

#include <algorithm>
#include <string>
#include <utility>

namespace live_sources {

  void addPhone(
      LiveActivities& live, std::function<LinkService*()> link, PanelManager& panels, const NotificationManager& notifications
  ) {
    live.add(LiveRank::Call, [link, &panels, &notifications](std::vector<LiveActivity>& items, bool watched) {
      LinkService* const service = link();
      if (service == nullptr) {
        return;
      }
      const auto call = service->activeCall();
      if (!call.has_value() || (call->ringing && service->callHeld())) {
        return;
      }
      if (std::ranges::any_of(notifications.calls(), [&call](const AppCall& here) {
            // Without a caller's name only two that ring can be told to be one.
            const bool named = !call->caller.empty() && call->caller == here.caller;
            return (named || (call->ringing && here.ringing)) && sameCall(call->app, call->caller, here.app, here.caller);
          })) {
        return;
      }
      LiveActivity activity{
          .key = "call",
          .glyph = "phone",
          .title = watched ? i18n::tr("live-activity.call") : call->caller,
          .subtitle = !call->ringing ? watched ? std::string() : call->device
              : watched              ? i18n::tr("live-activity.call-incoming")
                                     : i18n::tr("live-activity.call-ringing", "device", call->device),
          .nameless = watched,
          .open = [&panels](wl_output* output) {
            panels.openPanel("control-center", PanelOpenRequest{.output = output, .context = "detail-phone"});
          },
      };
      const auto onCall = [&link, &call](void (LinkService::*act)(const std::string&)) {
        return [link, act, id = call->deviceId] {
          if (LinkService* const now = link(); now != nullptr) {
            (now->*act)(id);
          }
        };
      };
      const LinkDeviceInfo* phone = service->info(call->deviceId);
      activity.overFullscreen = call->ringing;
      if (call->ringing && phone != nullptr && phone->callAnswer) {
        activity.subtitle = i18n::tr("live-activity.call-incoming");
        activity.actionGlyph = "phone";
        activity.action = onCall(&LinkService::answerCall);
        activity.actionGood = true;
        activity.secondaryGlyph = "phone-off";
        activity.secondaryAction = onCall(&LinkService::declineCall);
        activity.secondaryDestructive = true;
        activity.thirdGlyph = "bell-off";
        activity.thirdAction = onCall(&LinkService::muteCall);
      } else {
        activity.actionGlyph = "phone-off";
        activity.action = onCall(&LinkService::declineCall);
        activity.actionDestructive = true;
        if (call->ringing) {
          activity.secondaryGlyph = "bell-off";
          activity.secondaryAction = onCall(&LinkService::muteCall);
        } else {
          activity.since = call->since;
        }
      }
      items.push_back(std::move(activity));
    });

    live.add(LiveRank::Transfer, [link = std::move(link)](std::vector<LiveActivity>& items, bool watched) {
      LinkService* const service = link();
      const auto transfer = service != nullptr ? service->activeTransfer() : std::nullopt;
      if (!transfer.has_value()) {
        return;
      }
      items.push_back(LiveActivity{
          .key = "transfer-" + transfer->transferId,
          .glyph = "device-mobile",
          .title = watched ? i18n::tr("live-activity.transfer") : transfer->title,
          .subtitle = transfer->subtitle,
          .progress = transfer->progress,
          .actionGlyph = "close",
          .action =
              [link, id = transfer->transferId] {
                if (LinkService* const now = link(); now != nullptr) {
                  now->cancelTransfer(id);
                }
              },
      });
    });
  }

} // namespace live_sources
