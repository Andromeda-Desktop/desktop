#include "i18n/i18n_service.h"
#include "shell/desktop/cards/music_card_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>

namespace {

  using namespace std::chrono;
  using desktop_cards::MusicCardData;
  using desktop_cards::MusicInput;
  using desktop_cards::musicCard;
  using desktop_cards::MusicState;
  using desktop_widgets::WidgetSize;

  MprisPlayerInfo playing() {
    MprisPlayerInfo player;
    player.identity = "Player";
    player.playbackStatus = PlaybackStatus::Playing;
    player.title = "First Bloom";
    player.artists = {"Nova Drift"};
    player.positionUs = 84'250'000;
    player.lengthUs = 230'900'000;
    player.canPlay = true;
    player.canPause = true;
    player.canGoNext = true;
    player.canGoPrevious = true;
    player.canSeek = true;
    return player;
  }

  void track() {
    const MprisPlayerInfo player = playing();
    const MusicInput input{.player = &player, .lastTitle = {}, .artPath = "/tmp/cover.png"};
    const MusicCardData card = musicCard(input, WidgetSize::Medium);
    TEST_CHECK(card.state == MusicState::Playing);
    TEST_CHECK(card.title == "First Bloom");
    TEST_CHECK(card.line == "Nova Drift");
    TEST_CHECK(card.artPath == "/tmp/cover.png");
    TEST_CHECK(card.previousEnabled && card.playEnabled && card.nextEnabled);
    TEST_CHECK(card.progressShown && card.seekable);
    TEST_CHECK(card.elapsed == "1:24");
    TEST_CHECK(card.length == "3:50");
    TEST_CHECK(std::abs(card.progress - 84.0F / 230.0F) < 0.0001F);
    TEST_CHECK(musicNextStep(input, WidgetSize::Medium) == milliseconds{750});
    TEST_CHECK(musicNextStep(input, WidgetSize::Large) == milliseconds{750});
  }

  void nextTrackOnTheLargeCard() {
    const MprisPlayerInfo player = playing();
    MusicInput input{.player = &player, .lastTitle = {}, .artPath = {}, .next = {}};
    TEST_CHECK(musicCard(input, WidgetSize::Large).nextTitle.empty());
    input.next = MprisTrack{.title = "Paper Boats", .artists = {"Nova Drift", "Elm"}};
    const MusicCardData large = musicCard(input, WidgetSize::Large);
    TEST_CHECK(large.nextTitle == "Paper Boats");
    TEST_CHECK(large.nextArtist == "Nova Drift, Elm");
    TEST_CHECK(musicCard(input, WidgetSize::Medium).nextTitle.empty());
    input.player = nullptr;
    input.lastTitle = "First Bloom";
    TEST_CHECK(musicCard(input, WidgetSize::Large).nextTitle.empty());
  }

  // Within one second nothing on the card differs, so nothing is redrawn.
  void sameSecondSameCard() {
    MprisPlayerInfo player = playing();
    const MusicInput input{.player = &player, .lastTitle = {}, .artPath = {}};
    const MusicCardData first = musicCard(input, WidgetSize::Medium);
    player.positionUs += 600'000;
    TEST_CHECK(musicCard(input, WidgetSize::Medium) == first);
    player.positionUs += 200'000;
    TEST_CHECK(musicCard(input, WidgetSize::Medium) != first);
  }

  void smallHasNoProgress() {
    const MprisPlayerInfo player = playing();
    const MusicInput input{.player = &player, .lastTitle = {}, .artPath = {}};
    const MusicCardData card = musicCard(input, WidgetSize::Small);
    TEST_CHECK(!card.progressShown);
    TEST_CHECK(card.playEnabled);
    TEST_CHECK(!musicNextStep(input, WidgetSize::Small).has_value());
  }

  void standsStillUnlessPlaying() {
    MprisPlayerInfo player = playing();
    const MusicInput input{.player = &player, .lastTitle = {}, .artPath = {}};
    player.playbackStatus = PlaybackStatus::Paused;
    TEST_CHECK(musicCard(input, WidgetSize::Medium).state == MusicState::Paused);
    TEST_CHECK(!musicNextStep(input, WidgetSize::Medium).has_value());
    player.playbackStatus = PlaybackStatus::Playing;
    player.positionUs = player.lengthUs;
    TEST_CHECK(!musicNextStep(input, WidgetSize::Medium).has_value());
  }

  void limitedPlayers() {
    MprisPlayerInfo player = playing();
    const MusicInput input{.player = &player, .lastTitle = {}, .artPath = {}};
    player.canSeek = false;
    player.canGoNext = false;
    player.canGoPrevious = false;
    MusicCardData card = musicCard(input, WidgetSize::Medium);
    TEST_CHECK(card.progressShown && !card.seekable);
    TEST_CHECK(!card.previousEnabled && !card.nextEnabled);

    player.lengthUs = 0;
    card = musicCard(input, WidgetSize::Medium);
    TEST_CHECK(!card.progressShown);
    TEST_CHECK(card.elapsed.empty() && card.length.empty());
    TEST_CHECK(!musicNextStep(input, WidgetSize::Medium).has_value());

    player.lengthUs = 100'000'000;
    player.positionUs = 500'000'000;
    TEST_CHECK(musicCard(input, WidgetSize::Medium).progress == 1.0F);
    player.positionUs = -5;
    TEST_CHECK(musicCard(input, WidgetSize::Medium).elapsed == "0:00");

    player.title.clear();
    player.artists.clear();
    card = musicCard(input, WidgetSize::Medium);
    TEST_CHECK(card.title == "Player");
    TEST_CHECK(card.line.empty());
  }

  void nothingPlaying() {
    const MusicCardData never = musicCard({}, WidgetSize::Medium);
    TEST_CHECK(never.state == MusicState::NoPlayer);
    TEST_CHECK(never.notice.button == "Open Player");

    const MusicCardData quiet = musicCard({.player = nullptr, .lastTitle = "First Bloom", .artPath = {}}, WidgetSize::Medium);
    TEST_CHECK(quiet.state == MusicState::Quiet);
    TEST_CHECK(quiet.title == "Quiet now");
    TEST_CHECK(quiet.line == "Last: First Bloom");
    TEST_CHECK(quiet.replay == "Play again");
    TEST_CHECK(musicCard({.player = nullptr, .lastTitle = "First Bloom", .artPath = {}}, WidgetSize::Small).line == "First Bloom");

    MprisPlayerInfo stopped = playing();
    stopped.playbackStatus = PlaybackStatus::Stopped;
    stopped.title.clear();
    TEST_CHECK(desktop_cards::musicTrackTitle(stopped).empty());
    TEST_CHECK(
        musicCard({.player = &stopped, .lastTitle = "First Bloom", .artPath = {}}, WidgetSize::Small).state
        == MusicState::Quiet
    );
  }

} // namespace

TEST_MAIN(music_card_model) {
  i18n::Service::instance().init("en");
  track();
  nextTrackOnTheLargeCard();
  sameSecondSameCard();
  smallHasNoProgress();
  standsStillUnlessPlaying();
  limitedPlayers();
  nothingPlaying();
  return 0;
}
