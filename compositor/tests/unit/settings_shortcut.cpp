#include "shell_link/utility_shortcut.h"

#include "check.h"

using andromeda::UtilityShortcutOffer;
using andromeda::UtilityShortcutRole;

ANDROMEDA_TEST(settingsPresentationIsOwnerBoundAndOneShot) {
  UtilityShortcutOffer grant;
  constexpr auto role = UtilityShortcutRole::Settings;
  int owner{}, other{};
  CHECK(!grant.take(&owner, role, 0, 0));
  const auto first = grant.offer(&owner, role, 100);
  CHECK(first != 0);
  CHECK(!grant.take(&other, role, first, 101));
  CHECK(!grant.take(&owner, role, first + 1, 101));
  CHECK(grant.take(&owner, role, first, 102));
  CHECK(!grant.take(&owner, role, first, 103));
}

ANDROMEDA_TEST(settingsPresentationCannotFollowAChangedOrRetiredDestination) {
  UtilityShortcutOffer grant;
  constexpr auto role = UtilityShortcutRole::Settings;
  int owner{};
  const auto stale = grant.offer(&owner, role, 100);
  grant.cancel(); // Focus, workspace, input or session changed, even if the destination returns.
  CHECK(!grant.take(&owner, role, stale, 101));
  CHECK(!grant.take(&owner, role, stale, 102));
  const auto late = grant.offer(&owner, role, 200);
  CHECK(!grant.take(&owner, role, late, 951));
  const auto earlier = grant.offer(&owner, role, 1000);
  const auto latest = grant.offer(&owner, role, 1001);
  CHECK(!grant.take(&owner, role, earlier, 1002));
  CHECK(grant.take(&owner, role, latest, 1751));
  const auto dropped = grant.offer(&owner, role, 1800);
  grant.cancel();
  CHECK(!grant.take(&owner, role, dropped, 1801));
}

ANDROMEDA_TEST(utilityRolesCannotSpendEachOthersOffers) {
  UtilityShortcutOffer grant;
  int owner{};
  constexpr auto settings = UtilityShortcutRole::Settings;
  constexpr auto activity = UtilityShortcutRole::Activity;
  constexpr auto wallpaper = UtilityShortcutRole::Wallpaper;
  const auto first = grant.offer(&owner, settings, 100);
  CHECK(!grant.take(&owner, activity, first, 101));
  CHECK(!grant.take(&owner, wallpaper, first, 101));
  CHECK(grant.take(&owner, settings, first, 102));
  CHECK(!grant.take(&owner, settings, first, 103));
  const auto replaced = grant.offer(&owner, settings, 104);
  const auto latest = grant.offer(&owner, activity, 105);
  CHECK(!grant.take(&owner, settings, replaced, 106));
  CHECK(!grant.take(&owner, settings, latest, 107));
  CHECK(grant.take(&owner, activity, latest, 108));
  CHECK(!grant.take(&owner, activity, latest, 109));
  const auto picker = grant.offer(&owner, wallpaper, 110);
  CHECK(!grant.take(&owner, settings, picker, 111));
  CHECK(!grant.take(&owner, activity, picker, 111));
  CHECK(grant.take(&owner, wallpaper, picker, 112));
  CHECK(!grant.take(&owner, wallpaper, picker, 113));
}

int main() { return RUN_TESTS(); }
