#include "lockscreen/lockscreen_settings.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>

// The unlock fades into the desktop until someone chooses effects of their own.
TEST_MAIN(unlock_fade) {
  using enum LockscreenTransition;
  LockscreenConfig config;
  TEST_CHECK(unlockFades(config));
  config.transitions = {Fade};
  TEST_CHECK(unlockFades(config));
  config.transitions = {};
  TEST_CHECK(!unlockFades(config));
  config.transitions = {Melt};
  TEST_CHECK(!unlockFades(config));
  config.transitions = {Fade, Melt};
  TEST_CHECK(!unlockFades(config));
  // All of them, in any order, is what nobody has touched.
  config.transitions = LockscreenConfig{}.transitions;
  std::ranges::reverse(config.transitions);
  TEST_CHECK(unlockFades(config));
  return 0;
}
