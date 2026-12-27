#pragma once

#include "dbus/mpris/mpris_service.h"
#include "shell/desktop/cards/card_model.h"
#include "shell/desktop/widget_grid.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace desktop_cards {

  // NoPlayer shows the notice; Quiet knows what played last.
  enum class MusicState : std::uint8_t { NoPlayer, Quiet, Playing, Paused };

  struct MusicInput {
    // The active player with its position now; null without one.
    const MprisPlayerInfo* player = nullptr;
    // The title that played last, while this card's owner was running.
    std::string lastTitle;
    // The local file of the player's art; empty while there is none.
    std::string artPath;
    // The track after the current one, when the player gives it.
    std::optional<MprisTrack> next;
  };

  // Every line and state a music card of one size shows.
  struct MusicCardData {
    MusicState state = MusicState::NoPlayer;
    CardNotice notice;
    std::string title;
    // The artist, or the last title while quiet.
    std::string line;
    std::string artPath;
    // "Play again" while quiet.
    std::string replay;
    bool previousEnabled = false;
    bool playEnabled = false;
    bool nextEnabled = false;
    bool progressShown = false;
    bool seekable = false;
    // Played part, 0 to 1, in whole seconds.
    float progress = 0.0F;
    std::string elapsed;
    std::string length;
    // The next track on the large card; both empty when there is none to show.
    std::string nextTitle;
    std::string nextArtist;

    bool operator==(const MusicCardData&) const = default;
  };

  [[nodiscard]] MusicCardData musicCard(const MusicInput& input, desktop_widgets::WidgetSize size);

  // How long until the shown progress moves on; empty when it stands still or is not shown.
  [[nodiscard]] std::optional<std::chrono::milliseconds>
  musicNextStep(const MusicInput& input, desktop_widgets::WidgetSize size);

  // The title to remember for the quiet card; empty while the player names no track.
  [[nodiscard]] std::string musicTrackTitle(const MprisPlayerInfo& player);

} // namespace desktop_cards
