#include "pipewire/away_profiles.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

namespace {

  constexpr AwayProfiles::Card kSpeakers{.name = "alsa_card.pci", .active = 3, .off = 0};
  constexpr AwayProfiles::Card kSpeakersOff{.name = "alsa_card.pci", .active = 0, .off = 0};
  constexpr AwayProfiles::Card kHeadset{.name = "bluez_card.1 2", .active = 2, .off = 0};

  void cardsCloseAndComeBack() {
    AwayProfiles profiles;
    TEST_CHECK(!profiles.wanted(kSpeakers));
    profiles.leave();
    TEST_CHECK(profiles.wanted(kSpeakers) == 0);
    TEST_CHECK(!profiles.wanted(kSpeakersOff)); // it is closed now
    TEST_CHECK(profiles.wanted(kHeadset) == 0); // a card that shows up while away
    profiles.back();
    TEST_CHECK(profiles.wanted(kSpeakersOff) == 3);
    TEST_CHECK(!profiles.wanted(kSpeakersOff)); // once
    TEST_CHECK(!profiles.wanted(kHeadset));     // it was opened by hand meanwhile
    TEST_CHECK(profiles.empty());
  }

  void aCardThatWasOffStaysOff() {
    AwayProfiles profiles;
    profiles.leave();
    TEST_CHECK(!profiles.wanted(kSpeakersOff));
    profiles.back();
    TEST_CHECK(!profiles.wanted(kSpeakersOff));
  }

  void cardsWithoutAnOffProfileAreLeftAlone() {
    AwayProfiles profiles;
    profiles.leave();
    TEST_CHECK(!profiles.wanted({.name = "pro", .active = 1, .off = -1}));
    TEST_CHECK(!profiles.wanted({.name = "unread", .active = -1, .off = 0}));
    TEST_CHECK(!profiles.wanted({.name = "", .active = 1, .off = 0}));
  }

  void aRestartedShellBringsThemBack() {
    AwayProfiles before;
    before.leave();
    (void)before.wanted(kSpeakers);
    (void)before.wanted(kHeadset);
    AwayProfiles after;
    after.read(before.text() + "x y\n7\n 5\n99999999 long\n");
    TEST_CHECK(after.text() == before.text());
    TEST_CHECK(after.wanted({.name = "bluez_card.1 2", .active = 0, .off = 0}) == 2);
  }

} // namespace

TEST_MAIN(away_profiles) {
  cardsCloseAndComeBack();
  aCardThatWasOffStaysOff();
  cardsWithoutAnOffProfileAreLeftAlone();
  aRestartedShellBringsThemBack();
  return 0;
}
