#include "shell/desktop/cards/music_card_model.h"

#include "i18n/i18n.h"
#include "time/time_format.h"

#include <algorithm>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr std::int64_t kSecondUs = 1'000'000;

    bool showsProgress(const MprisPlayerInfo& player, WidgetSize size) {
      return size != WidgetSize::Small && player.lengthUs >= kSecondUs;
    }

    // A player that is stopped with no track has nothing to show.
    bool hasTrack(const MprisPlayerInfo& player) {
      return !player.title.empty() || player.playbackStatus == PlaybackStatus::Playing
          || player.playbackStatus == PlaybackStatus::Paused;
    }

  } // namespace

  std::string musicTrackTitle(const MprisPlayerInfo& player) {
    if (!hasTrack(player)) {
      return {};
    }
    return player.title.empty() ? player.identity : player.title;
  }

  MusicCardData musicCard(const MusicInput& input, WidgetSize size) {
    MusicCardData card;
    const MprisPlayerInfo* player = input.player;

    if (player == nullptr || !hasTrack(*player)) {
      if (input.lastTitle.empty()) {
        card.state = MusicState::NoPlayer;
        card.notice = {
            .symbol = "music",
            .title = i18n::tr("desktop-widgets.cards.music.none-title"),
            .line = i18n::tr("desktop-widgets.cards.music.none-line"),
            .button = i18n::tr("desktop-widgets.cards.music.open-player"),
        };
        return card;
      }
      card.state = MusicState::Quiet;
      card.title = i18n::tr("desktop-widgets.cards.music.quiet");
      // The small card has no room for the lead-in.
      card.line = size == WidgetSize::Small ? input.lastTitle
                                            : i18n::tr("desktop-widgets.cards.music.last", "title", input.lastTitle);
      card.replay = i18n::tr("desktop-widgets.cards.music.play-again");
      card.playEnabled = true;
      return card;
    }

    const bool playing = player->playbackStatus == PlaybackStatus::Playing;
    card.state = playing ? MusicState::Playing : MusicState::Paused;
    card.title = musicTrackTitle(*player);
    card.line = joinedArtists(player->artists);
    card.artPath = input.artPath;
    card.playEnabled = playing ? player->canPause : player->canPlay;
    if (size != WidgetSize::Small) {
      card.previousEnabled = player->canGoPrevious;
      card.nextEnabled = player->canGoNext;
    }
    if (size == WidgetSize::Large && input.next.has_value()) {
      card.nextTitle = input.next->title;
      card.nextArtist = joinedArtists(input.next->artists);
    }
    if (showsProgress(*player, size)) {
      const std::int64_t length = player->lengthUs / kSecondUs;
      const std::int64_t position = std::clamp<std::int64_t>(player->positionUs / kSecondUs, 0, length);
      card.progressShown = true;
      card.seekable = player->canSeek;
      card.progress = static_cast<float>(static_cast<double>(position) / static_cast<double>(length));
      card.elapsed = formatClockTime(position);
      card.length = formatClockTime(length);
    }
    return card;
  }

  std::optional<std::chrono::milliseconds> musicNextStep(const MusicInput& input, WidgetSize size) {
    const MprisPlayerInfo* player = input.player;
    if (player == nullptr
        || player->playbackStatus != PlaybackStatus::Playing
        || !showsProgress(*player, size)
        || player->positionUs >= player->lengthUs) {
      return std::nullopt;
    }
    const std::int64_t left = kSecondUs - std::max<std::int64_t>(player->positionUs, 0) % kSecondUs;
    return std::chrono::ceil<std::chrono::milliseconds>(std::chrono::microseconds{left});
  }

} // namespace desktop_cards
