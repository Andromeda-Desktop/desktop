#include "app/live/live_sources.h"
#include "core/timer_manager.h"
#include "countdown/countdown_service.h"
#include "i18n/i18n.h"
#include "shell/live_activity.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace live_sources {

  // All timers of the user share one place, which says the next to end; the timer card has the others.
  void addTimers(LiveActivities& live, CountdownService& countdowns, std::function<void()> changed) {
    // The timer just paused from the bar stays there a moment, so a second press goes on with it and not with the next.
    struct Held {
      std::uint32_t id = 0;
      Timer end;
    };
    live.add(
        LiveRank::Timers,
        [&countdowns, changed = std::move(changed),
         held = std::make_shared<Held>()](std::vector<LiveActivity>& items, bool watched) {
          std::vector<countdown::Item> timers = countdowns.timers().sorted();
          if (timers.empty()) {
            return;
          }
          if (const auto stays = std::ranges::find(timers, held->id, &countdown::Item::id); stays != timers.end()
              && stays->state == countdown::State::Paused && timers.front().state != countdown::State::Done) {
            std::swap(timers.front(), *stays);
          }
          const countdown::Item& first = timers.front();
          const bool done = first.state == countdown::State::Done;
          const bool paused = first.state == countdown::State::Paused;
          const std::string time = countdowns.endText(first);
          const std::string when =
              paused ? i18n::tr("timer.is-paused") : i18n::tr(done ? "timer.ended-at" : "timer.ends-at", "time", time);
          LiveActivity activity{
              .key = "timer",
              .glyph = done ? "bell-ringing" : "hourglass",
              .title = watched ? i18n::tr("timer.title") : CountdownService::title(first),
              .subtitle = timers.size() == 1
                  ? when
                  : i18n::tr("timer.after-more", "first", when, "count", std::to_string(timers.size() - 1)),
              .actionGlyph = done ? "check" : paused ? "player-play" : "player-pause",
              .action =
                  [&countdowns, changed, held, id = first.id, done, paused] {
                    if (done) {
                      (void)countdowns.stop(id);
                    } else if (paused) {
                      (void)countdowns.resume(id);
                    } else {
                      held->id = id;
                      held->end.start(std::chrono::seconds(4), [changed, state = held.get()] {
                        state->id = 0;
                        changed();
                      });
                      (void)countdowns.pause(id);
                    }
                  },
              .timers = LiveActivity::Timers{.first = first, .count = timers.size()},
              .panel = "timer",
          };
          if (watched) {
            activity.timers->first.name.clear();
          }
          if (!done) {
            activity.secondaryGlyph = "close";
            activity.secondaryAction = [&countdowns, id = first.id] { (void)countdowns.stop(id); };
          }
          items.push_back(std::move(activity));
        }
    );
  }

} // namespace live_sources
