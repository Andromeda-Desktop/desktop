#include "server/settings_shortcut.h"

#include "check.h"

using andromeda::SettingsShortcut;

ANDROMEDA_TEST(settingsPresentationIsOwnerBoundAndOneShot) {
  SettingsShortcut grant;
  int owner{}, other{};
  CHECK(!grant.take(&owner, 0, 0));
  const auto first = grant.offer(&owner, 100);
  CHECK(first != 0);
  CHECK(!grant.take(&other, first, 101));
  CHECK(!grant.take(&owner, first + 1, 101));
  CHECK(grant.take(&owner, first, 102));
  CHECK(!grant.take(&owner, first, 103));
}

ANDROMEDA_TEST(settingsPresentationCannotFollowAChangedOrRetiredDestination) {
  SettingsShortcut grant;
  int owner{};
  const auto stale = grant.offer(&owner, 100);
  grant.cancel(); // Focus, workspace, input or session changed, even if the destination returns.
  CHECK(!grant.take(&owner, stale, 101));
  CHECK(!grant.take(&owner, stale, 102));
  const auto late = grant.offer(&owner, 200);
  CHECK(!grant.take(&owner, late, 951));
  const auto earlier = grant.offer(&owner, 1000);
  const auto latest = grant.offer(&owner, 1001);
  CHECK(!grant.take(&owner, earlier, 1002));
  CHECK(grant.take(&owner, latest, 1751));
  const auto dropped = grant.offer(&owner, 1800);
  grant.cancel();
  CHECK(!grant.take(&owner, dropped, 1801));
}

int main() { return RUN_TESTS(); }
