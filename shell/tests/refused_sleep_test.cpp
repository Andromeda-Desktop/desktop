#include "idle/refused_sleep.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(refused_sleep) {
  const IdleActionRequest suspend{.kind = IdleActionKind::LockAndSuspend, .command = {}};

  // A backup blocks the idle sleep; it runs once, when the backup is done.
  RefusedSleep sleep;
  TEST_CHECK(!sleep.onBlocked(true).has_value());
  sleep.refused(suspend);
  TEST_CHECK(!sleep.onBlocked(true).has_value());
  TEST_CHECK(sleep.onBlocked(false) == suspend);
  TEST_CHECK(!sleep.onBlocked(true).has_value());
  TEST_CHECK(!sleep.onBlocked(false).has_value());

  // Someone came back meanwhile: the end of the backup does not put the computer to sleep under their hands.
  (void)sleep.onBlocked(true);
  sleep.refused(suspend);
  sleep.drop();
  TEST_CHECK(!sleep.onBlocked(false).has_value());

  // Refused for another reason, with nothing blocking: not tried in a loop.
  sleep.refused(suspend);
  TEST_CHECK(!sleep.onBlocked(false).has_value());
  return 0;
}
