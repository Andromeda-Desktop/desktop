#include "server/settings_shortcut.h"

#include "check.h"

using andromeda::SettingsShortcut;

ANDROMEDA_TEST(settingsPresentationIsOwnerBoundAndOneShot) {
  SettingsShortcut grant;
  int owner{}, other{};
  CHECK(!grant.take(&owner, 0, 0, 1));
  const auto first = grant.offer(&owner, 100, 1);
  CHECK(first != 0);
  CHECK(!grant.take(&other, first, 101, 1));
  CHECK(!grant.take(&owner, first + 1, 101, 1));
  CHECK(grant.take(&owner, first, 102, 1));
  CHECK(!grant.take(&owner, first, 103, 1));
}

ANDROMEDA_TEST(settingsPresentationCannotFollowAChangedOrRetiredDestination) {
  SettingsShortcut grant;
  int owner{};
  const auto stale = grant.offer(&owner, 100, 5);
  CHECK(!grant.take(&owner, stale, 101, 6));
  CHECK(!grant.take(&owner, stale, 102, 5));
  const auto late = grant.offer(&owner, 200, 6);
  CHECK(!grant.take(&owner, late, 951, 6));
  const auto earlier = grant.offer(&owner, 1000, 6);
  const auto latest = grant.offer(&owner, 1001, 6);
  CHECK(!grant.take(&owner, earlier, 1002, 6));
  CHECK(grant.take(&owner, latest, 1751, 6));
  const auto dropped = grant.offer(&owner, 1800, 6);
  grant.cancel();
  CHECK(!grant.take(&owner, dropped, 1801, 6));
}

int main() { return RUN_TESTS(); }
