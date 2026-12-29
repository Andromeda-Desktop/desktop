#include "app/live/live_sources.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/logind/power_config_service.h"
#include "i18n/i18n.h"
#include "session/session_action_meta.h"
#include "shell/live_activity.h"
#include "shell/panel/panel_manager.h"
#include "shell/session/power_overlay.h"
#include "session/session_guard.h"
#include "time/time_format.h"

#include <cstdint>
#include <string>
#include <utility>

namespace live_sources {

  void addSessionEnd(LiveActivities& live, PowerOverlay& overlay) {
    live.add(LiveRank::SessionEnd, [&overlay](std::vector<LiveActivity>& items, bool /*watched*/) {
      const auto& waiting = overlay.waiting();
      if (!waiting.has_value()) {
        return;
      }
      // A click brings its sheet back.
      items.push_back(LiveActivity{
          .key = "session-end",
          .glyph = session_action::defaultGlyph(waiting->action),
          .title = i18n::trp(
              "control-center.power-menu.end." + waiting->action + ".waiting", static_cast<long>(waiting->apps)
          ),
          .actionGlyph = "close",
          .action = [&overlay] { overlay.hide(); },
          .open = [&overlay](wl_output* /*output*/) { overlay.resumeEnd(); },
      });
    });
  }

  void addShutdown(LiveActivities& live, std::function<PowerConfigService*()> power, const ConfigService& config) {
    live.add(
        LiveRank::Shutdown,
        [power = std::move(power), &config](std::vector<LiveActivity>& items, bool /*watched*/) {
          const PowerConfigService* const service = power();
          if (service == nullptr || service->state().scheduledUsec == 0) {
            return;
          }
          const auto at = static_cast<std::int64_t>(service->state().scheduledUsec / 1000000U);
          const std::string time = formatLocalUnixTime(at, localeSettings(config.config()).timeFormat);
          const bool reboot = service->state().scheduledAction == "reboot";
          items.push_back(LiveActivity{
              .key = "shutdown",
              .glyph = "clock",
              .title = i18n::tr(
                  reboot ? "control-center.power-menu.scheduled-reboot" : "control-center.power-menu.scheduled-shutdown",
                  "time", time
              ),
              .placeTitle = i18n::tr(reboot ? "live-activity.place-reboot" : "live-activity.place-shutdown"),
              .placeSubtitle = i18n::tr("live-activity.place-at", "time", time),
              .actionGlyph = "close",
              .action =
                  [power] {
                    if (PowerConfigService* const now = power(); now != nullptr) {
                      now->cancelScheduledShutdown();
                    }
                  },
          });
        }
    );
  }

  void addWaitingSession(
      LiveActivities& live, SessionGuard& guard, std::function<SoftwareUpdateService*()> updates, PanelManager& panels
  ) {
    live.add(
        LiveRank::WaitingSession,
        [&guard, updates = std::move(updates), &panels](std::vector<LiveActivity>& items, bool watched) {
          const std::string& queued = guard.queued();
          if (queued.empty()) {
            return;
          }
          const bool updating = guard.updating();
          std::string subtitle;
          if (const SoftwareUpdateService* const update = updates(); updating && update != nullptr) {
            subtitle = update->stagePackage().empty() ? update->stage() : update->stagePackage();
          } else if (!guard.blockers().empty() && !watched) {
            const SessionGuard::Blocker& first = guard.blockers().front();
            subtitle = first.who + " · " + first.why;
          }
          items.push_back(LiveActivity{
              .key = "session",
              .glyph = updating ? "refresh" : "hourglass",
              .title = i18n::tr(
                  updating ? "control-center.power-menu.waiting-update" : "control-center.power-menu.waiting-" + queued
              ),
              .subtitle = std::move(subtitle),
              .placeTitle =
                  i18n::tr(queued == "shutdown" ? "live-activity.place-shutdown" : "live-activity.place-reboot"),
              .placeSubtitle = i18n::tr(updating ? "live-activity.place-after-update" : "live-activity.place-when-done"),
              .actionGlyph = "close",
              .action = [&guard] { guard.cancel(); },
              .open =
                  [&panels](wl_output* output) {
                    panels.openPanel("control-center", PanelOpenRequest{.output = output, .context = "session"});
                  },
          });
        }
    );
  }

} // namespace live_sources
