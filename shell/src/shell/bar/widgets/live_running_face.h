#pragma once

#include "i18n/i18n.h"
#include "shell/live_activity/live_activity.h"
#include "shell/live_activity/live_place_view.h"

#include <algorithm>
#include <cmath>
#include <format>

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
      .opens = static_cast<bool>(item.open),
      .tooltip = item.subtitle.empty() ? item.title : item.title + "\n" + item.subtitle,
  };
  if (item.since.has_value()) {
    face.subtitle = live_activity::elapsedText(*item.since);
    if (item.compact == LiveActivity::Compact::Call) {
      face.tone = LivePlaceFace::Tone::Good;
    }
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
      .opens = static_cast<bool>(item.open),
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
  }
  return face;
}
