#include "shell/live_activity/came_back.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

namespace {

  using namespace std::chrono_literals;

  const auto kNow = std::chrono::system_clock::time_point{100h};

  void aQuickLookSaysNothing() {
    TEST_CHECK(!cameBack({.at = kNow - 30s}, kNow, {}));
    TEST_CHECK(cameBack({.at = kNow - 30s, .recording = true}, kNow, {}));
    TEST_CHECK(cameBack({.at = kNow - 2min}, kNow, {}));
  }

  void theSongHasItsButtonOnceTheBarDroppedIt() {
    int played = 0;
    const LeftScreen left{.at = kNow - 4min, .player = "org.mpris.MediaPlayer2.x", .playerTitle = "Slow River"};
    TEST_CHECK(!cameBack(left, kNow, [&] { ++played; })->action);
    const auto later = cameBack(left, kNow + 38min, [&] { ++played; });
    TEST_CHECK(later->action && !later->actionGlyph.empty());
    later->action();
    TEST_CHECK(played == 1);
  }

  void aClockSetBackIsAMoment() {
    TEST_CHECK(!cameBack({.at = kNow + 1h}, kNow, {}));
  }

} // namespace

TEST_MAIN(came_back) {
  aQuickLookSaysNothing();
  theSongHasItsButtonOnceTheBarDroppedIt();
  aClockSetBackIsAMoment();
  return 0;
}
