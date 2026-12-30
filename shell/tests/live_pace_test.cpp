// When a live wallpaper plays and how often it may draw, and when the screensaver comes.
#include "lockscreen/lockscreen_settings.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "wallpaper/live_pace.h"

TEST_MAIN(live_pace) {
  using Live = WallpaperLiveConfig;
  Live live;
  TEST_CHECK(livePace(live, {}).plays);
  TEST_CHECK(livePace(live, {.onBattery = true}).plays);
  TEST_CHECK(!livePace(live, {.powerSaver = true}).plays);
  TEST_CHECK(!livePace(live, {.reduceMotion = true}).plays);

  live.pauseInPowerSaver = false;
  TEST_CHECK(livePace(live, {.powerSaver = true}).plays);
  TEST_CHECK(!livePace(live, {.powerSaver = true, .reduceMotion = true}).plays);

  live.play = Live::Play::PluggedIn;
  TEST_CHECK(livePace(live, {}).plays);
  TEST_CHECK(!livePace(live, {.onBattery = true}).plays);
  live.play = Live::Play::Never;
  TEST_CHECK(!livePace(live, {}).plays);

  live = {};
  TEST_CHECK(livePace(live, {}).speed == 1.0);
  live.motion = Live::Motion::Calm;
  TEST_CHECK(livePace(live, {}).speed == 0.5);
  live.smoothness = Live::Smoothness::Low;
  const double low = livePace(live, {}).shortest;
  live.smoothness = Live::Smoothness::High;
  TEST_CHECK(livePace(live, {}).shortest < low);
  // On battery it draws no more often than at Low.
  TEST_CHECK(livePace(live, {.onBattery = true}).shortest == low);

  LockSaverConfig saver;
  TEST_CHECK(lockSaverPlays(saver, false, false) && !lockSaverPlays(saver, true, false));
  saver.play = LockSaverConfig::Play::Always;
  TEST_CHECK(lockSaverPlays(saver, true, false) && !lockSaverPlays(saver, true, true));
  saver.play = LockSaverConfig::Play::Never;
  TEST_CHECK(!lockSaverPlays(saver, false, false));
  return 0;
}
