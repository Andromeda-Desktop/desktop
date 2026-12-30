#include "system/idle_dim.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(idle_dim) {
  using idle_dim::Level;
  using idle_dim::Sources;

  // Each source alone, and the deeper of the two together.
  TEST_CHECK(Sources{}.level() == Level::None);
  TEST_CHECK((Sources{.idle = true}.level() == Level::Half));
  TEST_CHECK((Sources{.presence = true}.level() == Level::Deep));
  TEST_CHECK((Sources{.idle = true, .presence = true}.level() == Level::Deep));

  // Presence leaving while the idle dim holds goes back to half, not to the user's level.
  Sources sources{.idle = true, .presence = true};
  sources.presence = false;
  TEST_CHECK(sources.level() == Level::Half);
  // The idle source releasing while presence holds keeps the deep dim.
  sources = {.idle = true, .presence = true};
  sources.idle = false;
  TEST_CHECK(sources.level() == Level::Deep);

  TEST_CHECK(idle_dim::target(Level::None, 0.8F, 0.0F) == 0.8F);
  TEST_CHECK(idle_dim::target(Level::Half, 0.8F, 0.0F) == 0.4F);
  TEST_CHECK(idle_dim::target(Level::Half, 0.06F, 0.0F) == idle_dim::kFloor);
  TEST_CHECK(idle_dim::target(Level::Deep, 0.8F, 0.0F) == idle_dim::kFloor);
  // The display stops at the user's minimum brightness, and that is the level it is found at later.
  TEST_CHECK(idle_dim::target(Level::Half, 0.5F, 0.3F) == 0.3F);
  TEST_CHECK(idle_dim::target(Level::Deep, 0.5F, 0.3F) == 0.3F);
  return 0;
}
