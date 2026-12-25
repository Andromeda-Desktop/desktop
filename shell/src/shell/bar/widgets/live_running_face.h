#pragma once

#include "countdown/countdown.h"
#include "i18n/i18n.h"
#include "shell/live_activity/live_activity.h"
#include "shell/live_activity/live_place_view.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <string>

namespace live_activity {

  // What a timer shows of its time: "6:12", "1h 04", and once it ended "Done".
  [[nodiscard]] inline std::string timerText(const countdown::Item& timer, const countdown::Clock& now) {
    return timer.state == countdown::State::Done ? i18n::tr("live-activity.timer-done")
                                                 : countdown::clockText(countdown::left(timer, now));
  }

  // The time after which a face of `item` shows another text by itself, so it is drawn then and no more often; nothing
  // while it stands still. From an hour on a timer shows whole minutes.
  [[nodiscard]] inline std::optional<std::chrono::milliseconds> untilNextText(
      const LiveActivity& item, const countdown::Clock& now
  ) {
    using namespace std::chrono_literals;
    if (!item.timers.has_value() || item.timers->first.state != countdown::State::Running) {
      return std::nullopt;
    }
    const std::chrono::milliseconds left = countdown::left(item.timers->first, now);
    const std::chrono::milliseconds wait = left > 1h ? (left + 1s - 1ms) % 60000 + 1ms : (left - 1ms) % 1000 + 1ms;
    return std::max(wait, std::chrono::milliseconds(20));
  }

  // The ring, the symbol and the count of the timers, alike in a pill and in a place.
  inline void showTimers(LivePlaceFace& face, const LiveActivity::Timers& timers, const countdown::Clock& now) {
    const countdown::Item& first = timers.first;
    face.paused = first.state == countdown::State::Paused;
    if (first.state == countdown::State::Done) {
      face.tone = LivePlaceFace::Tone::Alert;
      return;
    }
    face.progress = first.total.count() > 0
        ? static_cast<float>(static_cast<double>(countdown::left(first, now).count()) / static_cast<double>(first.total.count()))
        : 0.0F;
    face.ringText = timers.count > 1 ? std::to_string(timers.count) : std::string();
  }

} // namespace live_activity

// A running thing in one line: its name and how long or how far it is.
[[nodiscard]] inline LivePlaceFace runningPillFace(const LiveActivity& item) {
  LivePlaceFace face{
      .key = item.key,
      .glyph = item.glyph,
      .title = item.placeTitle.empty() ? item.title : item.placeTitle,
      .progress = item.progress,
      .actionGlyph = item.action ? item.actionGlyph : std::string(),
      .actionDestructive = item.actionDestructive,
      .actionGood = item.actionGood,
      .opens = item.open || !item.panel.empty(),
      .tooltip = item.subtitle.empty() ? item.title : item.title + "\n" + item.subtitle,
  };
  if (item.since.has_value()) {
    face.subtitle = live_activity::elapsedText(*item.since);
    if (item.compact == LiveActivity::Compact::Call) {
      face.tone = LivePlaceFace::Tone::Good;
    }
  } else if (item.timers.has_value()) {
    const countdown::Clock now = countdown::Clock::now();
    live_activity::showTimers(face, *item.timers, now);
    // Without a name the time stands alone, in the place of the title.
    face.title = item.timers->first.name;
    (face.title.empty() ? face.title : face.subtitle) = live_activity::timerText(item.timers->first, now);
  } else if (item.progress.has_value()) {
    face.subtitle = std::format("{}%", std::lround(std::clamp(*item.progress, 0.0F, 1.0F) * 100.0F));
  }
  return face;
}

// The same in two lines, for a place on a tall bar and a row of the card.
[[nodiscard]] inline LivePlaceFace runningPlaceFace(const LiveActivity& item) {
  LivePlaceFace face{
      .key = item.key,
      .glyph = item.glyph,
      .title = item.placeTitle.empty() ? item.title : item.placeTitle,
      .subtitle = item.placeSubtitle.empty() ? item.subtitle : item.placeSubtitle,
      .progress = item.progress,
      .actionGlyph = item.action ? item.actionGlyph : std::string(),
      .actionDestructive = item.actionDestructive,
      .actionGood = item.actionGood,
      .opens = item.open || !item.panel.empty(),
      .tooltip = item.subtitle.empty() ? item.title : item.title + "\n" + item.subtitle,
  };
  if (item.since.has_value()) {
    const std::string elapsed = live_activity::elapsedText(*item.since);
    if (item.compact == LiveActivity::Compact::Call) {
      face.tone = LivePlaceFace::Tone::Good;
      face.subtitle = i18n::tr("live-activity.on-call", "time", elapsed);
    } else {
      face.subtitle = elapsed;
    }
  } else if (item.timers.has_value()) {
    const countdown::Item& first = item.timers->first;
    const countdown::Clock now = countdown::Clock::now();
    live_activity::showTimers(face, *item.timers, now);
    face.title = first.name.empty() ? i18n::tr("timer.title") : first.name;
    const std::string time = live_activity::timerText(first, now);
    // "Paused, 6:12" has no room beside the button: the grey ring and the play symbol say it.
    face.subtitle = first.state == countdown::State::Done ? time : i18n::tr("live-activity.timer-left", "time", time);
  }
  return face;
}
