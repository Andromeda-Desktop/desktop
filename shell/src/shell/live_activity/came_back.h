#pragma once

#include "i18n/i18n.h"
#include "shell/live_activity/center_pick.h"
#include "shell/live_activity/live_activity.h"
#include "time/time_format.h"

#include <chrono>
#include <functional>
#include <optional>
#include <string>

// What stopped when another user took the screen (switch user).
struct LeftScreen {
  std::chrono::system_clock::time_point at; // counts through a sleep
  std::string player;                       // the bus name of the player that was heard, and its title
  std::string playerTitle;
  bool recording = false;
  bool remoteControl = false;
};

// "Away 42 min" with what stopped, for a moment after the unlock; nothing after a quick look that stopped nothing.
[[nodiscard]] inline std::optional<LiveActivity>
cameBack(const LeftScreen& left, std::chrono::system_clock::time_point now, std::function<void()> play) {
  const auto away = std::chrono::duration_cast<std::chrono::seconds>(now - left.at);
  const bool moment = away < std::chrono::minutes(1);
  if (moment && left.player.empty() && !left.recording && !left.remoteControl) {
    return std::nullopt;
  }
  LiveActivity back{
      .key = "came-back",
      .glyph = "users",
      .title = moment ? i18n::tr("live-activity.away-moment") : i18n::tr("live-activity.away", "time", formatDuration(away)),
  };
  if (!left.player.empty()) {
    back.subtitle = i18n::tr("live-activity.away-paused", "title", left.playerTitle);
    // Until then the song has its own place in the bar, with this button.
    if (away >= center_pick::kPausedLife) {
      back.actionGlyph = "player-play";
      back.action = std::move(play);
    }
  } else if (left.recording) {
    back.subtitle = i18n::tr("live-activity.away-recording");
  } else if (left.remoteControl) {
    back.subtitle = i18n::tr("live-activity.away-remote");
  }
  return back;
}
