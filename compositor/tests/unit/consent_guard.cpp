#include "chrome/consent_guard.h"

#include "check.h"

using andromeda::ConsentGuard;
using namespace std::chrono_literals;

ANDROMEDA_TEST(aYesCountsOnlyAfterAQuietSecond) {
  ConsentGuard guard;
  const ConsentGuard::Clock::time_point start{1h};
  guard.asked(start);
  CHECK(!guard.takesYes(start + 300ms, true));
  // Enter again and again, as in a game: none of them answers.
  CHECK(!guard.takesYes(start + 1100ms, true));
  CHECK(!guard.takesYes(start + 2000ms, true));
  CHECK(guard.takesYes(start + 3000ms, true));
  guard.asked(start + 4s);
  CHECK(!guard.takesYes(start + 4500ms, true));
}

ANDROMEDA_TEST(aYesNeedsALitScreen) {
  ConsentGuard guard;
  const ConsentGuard::Clock::time_point start{1h};
  guard.asked(start);
  CHECK(!guard.takesYes(start + 1min, false));
  CHECK(!guard.takesYes(start + 1min + 500ms, true));
  CHECK(guard.takesYes(start + 1min + 2s, true));
}

int main() { return RUN_TESTS(); }
