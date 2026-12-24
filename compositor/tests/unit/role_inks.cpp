#include "layer/role_inks.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <iterator>

using andromeda::InkRules;
using andromeda::RoleGlass;
using andromeda::RoleInks;
using glass::Ink;
using glass::Role;

namespace {
  using Ms = std::chrono::milliseconds;

  InkRules rules(bool lightScheme, glass::RoleSettings settings = {}) {
    return {
        .lightScheme = lightScheme, .open = glass::openInk(lightScheme, settings), .looks = !settings.reduceTransparency
    };
  }
  const InkRules kDark = rules(false);
  const InkRules kLight = rules(true);

  adapt::Clock::time_point at(int ms) { return adapt::Clock::time_point{} + Ms(ms); }

  RoleInks::Piece piece(std::uint64_t identity, Role role, std::uint32_t group = 0) {
    return {.identity = identity, .glass = {.from = role, .to = role, .becomes = role, .group = group}};
  }

  void look(RoleInks& inks, std::uint64_t identity, float brightness, int ms, bool moving = false) {
    int dueMs = 0;
    inks.addPatch(identity, brightness, 100.0F);
    inks.measure(moving, at(ms), dueMs);
  }

  void settle(RoleInks& inks) {
    for (int ms = 1; ms < 5000 && inks.animating(); ms += 16) {
      inks.tick(ms);
    }
    CHECK(!inks.animating());
  }
} // namespace

// A group turns as one and tells each of its pieces; a piece outside it keeps its own ink.
ANDROMEDA_TEST(groupTurnsAsOne) {
  RoleInks inks;
  const std::array pieces{piece(1, Role::Bar, 7), piece(2, Role::Bar, 7), piece(3, Role::Dock)};
  inks.sync(pieces, kDark);
  CHECK_EQ(inks.takeChanges().size(), 3U);
  int dueMs = 0;
  std::vector<RoleInks::Change> changes;
  for (int ms = 0; ms <= 1200; ms += 100) {
    inks.addPatch(1, ms == 0 ? 0.1F : 0.95F, 100.0F);
    inks.addPatch(2, ms == 0 ? 0.1F : 0.95F, 100.0F);
    inks.addPatch(3, 0.1F, 100.0F);
    inks.measure(false, at(ms), dueMs);
    std::ranges::copy(inks.takeChanges(), std::back_inserter(changes));
  }
  CHECK_EQ(changes.size(), 2U);
  for (const auto& change : changes) {
    CHECK(change.identity != 3);
    CHECK(change.ink == Ink::Black);
    CHECK(change.animate);
  }
  settle(inks);
  CHECK(inks.shown(1) == 1.0F);
  CHECK(inks.shown(2) == 1.0F);
  CHECK(inks.shown(3) == 0.0F);
  CHECK(inks.takeChanges().empty());
}

// The bar and the island beside it are two surfaces with one ink: both count toward it, both turn and both are told; an
// equal id of another client or output is another group.
ANDROMEDA_TEST(groupSpansSurfacesOfOneOutput) {
  andromeda::InkGroups output;
  andromeda::InkGroups otherOutput;
  const int shell = 0;
  const int app = 0;
  RoleInks bar;
  RoleInks island;
  RoleInks foreign;
  RoleInks elsewhere;
  const std::array barPieces{piece(1, Role::Bar, 7)};
  const std::array islandPieces{piece(2, Role::Bar, 7)};
  bar.sync(barPieces, kDark, &output, &shell);
  island.sync(islandPieces, kDark, &output, &shell);
  foreign.sync(barPieces, kDark, &output, &app);
  elsewhere.sync(barPieces, kDark, &otherOutput, &shell);
  look(bar, 1, 0.95F, 0);
  look(island, 2, 0.1F, 0);
  (void)bar.takeChanges();
  (void)island.takeChanges();
  for (int ms = 1000; ms <= 2400; ms += 100) {
    look(bar, 1, 0.95F, ms);
    look(island, 2, 0.1F, ms);
  }
  settle(bar);
  (void)island.tick(1.0);
  CHECK(bar.shown(1) == 0.0F);
  CHECK(island.shown(2) == 0.0F);
  (void)bar.takeChanges();
  (void)island.takeChanges();
  for (int ms = 2500; ms <= 3900; ms += 100) {
    look(island, 2, 0.95F, ms);
  }
  CHECK(bar.animating());
  settle(bar);
  CHECK(bar.shown(1) == 1.0F);
  CHECK(island.animating());
  CHECK(island.tick(1.0));
  CHECK(!island.animating());
  CHECK(island.shown(2) == 1.0F);
  for (RoleInks* surface : {&bar, &island}) {
    const auto changes = surface->takeChanges();
    CHECK_EQ(changes.size(), 1U);
    CHECK(!changes.empty() && changes.front().ink == Ink::Black && changes.front().animate);
  }
  CHECK(foreign.shown(1) == 0.0F);
  CHECK(elsewhere.shown(1) == 0.0F);
}

// The first measurement shows at once, with no glide on screen.
ANDROMEDA_TEST(firstMeasurementDoesNotGlide) {
  RoleInks inks;
  const std::array pieces{piece(1, Role::Bar)};
  inks.sync(pieces, kDark);
  CHECK(inks.takeChanges().front().ink == Ink::White);
  look(inks, 1, 0.95F, 0);
  const auto changes = inks.takeChanges();
  CHECK_EQ(changes.size(), 1U);
  CHECK(changes.front().ink == Ink::Black);
  CHECK(!changes.front().animate);
  CHECK(!inks.animating());
  CHECK(inks.shown(1) == 1.0F);
}

// A tooltip follows the scheme and ignores the backdrop; tiles stay white.
ANDROMEDA_TEST(schemeRolesIgnoreTheBackdrop) {
  RoleInks inks;
  const std::array pieces{piece(1, Role::Tip), piece(2, Role::Module)};
  inks.sync(pieces, kLight);
  CHECK(!inks.followsBackdrop());
  CHECK(!inks.choosing());
  look(inks, 1, 0.0F, 0);
  look(inks, 2, 1.0F, 0);
  CHECK(inks.shown(1) == 1.0F);
  CHECK(inks.shown(2) == 0.0F);
  (void)inks.takeChanges();
  inks.sync(pieces, kDark);
  const auto changes = inks.takeChanges();
  CHECK_EQ(changes.size(), 1U);
  CHECK_EQ(changes.front().identity, 1U);
  CHECK(changes.front().ink == Ink::White);
  CHECK(changes.front().animate);
  settle(inks);
  CHECK(inks.shown(1) == 0.0F);
}

// Clear glass that opens in the light scheme takes light glass only over a bright backdrop, for all its pieces at once,
// and keeps it whatever comes behind it later. Dark, frosted and solid glass tells its ink at once and never turns it.
ANDROMEDA_TEST(openingGlassChoosesOnceForTheWholeSurface) {
  for (const Role role : {Role::Menu, Role::Panel, Role::Notice}) {
    for (const float bright : {0.1F, 0.62F, 0.73F, 0.74F, 0.95F}) {
      const Ink want = bright >= 0.74F ? Ink::Black : Ink::White;
      RoleInks inks;
      const std::array pieces{piece(1, role), piece(2, role)};
      inks.sync(pieces, kLight);
      CHECK(inks.choosing());
      CHECK(inks.takeChanges().empty());
      inks.choose(bright);
      CHECK(!inks.choosing());
      CHECK(!inks.animating());
      const auto changes = inks.takeChanges();
      CHECK_EQ(changes.size(), 2U);
      for (const auto& change : changes) {
        CHECK(change.ink == want);
        CHECK(!change.animate);
        CHECK(inks.shown(change.identity) == (want == Ink::Black ? 1.0F : 0.0F));
      }
      inks.choose(bright > 0.5F ? 0.0F : 1.0F);
      look(inks, 1, bright > 0.5F ? 0.0F : 1.0F, 5000);
      inks.sync(pieces, kLight);
      CHECK(inks.takeChanges().empty());
      CHECK(!inks.animating());
    }
    for (const auto& [fixed, want] : {
             std::pair{kDark, Ink::White},
             std::pair{rules(true, {.tint = 1.0F}), Ink::Black},
             std::pair{rules(true, {.reduceTransparency = true}), Ink::Black},
         }) {
      RoleInks inks;
      const std::array pieces{piece(1, role)};
      inks.sync(pieces, fixed);
      CHECK_EQ(inks.choosing(), fixed.looks);
      const auto changes = inks.takeChanges();
      CHECK(changes.size() == 1U && changes.front().ink == want && !changes.front().animate);
      inks.choose(0.95F);
      CHECK(inks.takeChanges().empty());
      CHECK(!inks.animating());
    }
  }
}

// Dark glass takes its smoke from the same look: all of it over a bright place, none over a dark or mixed one.
ANDROMEDA_TEST(darkGlassTakesSmokeOnlyOverABrightPlace) {
  for (const Role role : {Role::Menu, Role::Panel, Role::Notice}) {
    for (const auto& [bright, want] : {std::pair{0.2F, 0.0F}, std::pair{0.55F, 0.0F}, std::pair{0.95F, 1.0F}}) {
      RoleInks inks;
      const std::array pieces{piece(1, role)};
      inks.sync(pieces, kDark);
      CHECK_EQ(inks.smoke(), 0.0F);
      inks.choose(bright);
      CHECK_EQ(inks.smoke(), want);
      inks.choose(1.0F - bright);
      inks.sync(pieces, kDark);
      CHECK_EQ(inks.smoke(), want);
      inks.sync({}, kDark);
      CHECK_EQ(inks.smoke(), 0.0F);
    }
  }
}

// The scheme changes under open glass: it turns on the spring, both ways, by what it opened over.
ANDROMEDA_TEST(openGlassFollowsTheScheme) {
  RoleInks inks;
  const std::array pieces{piece(1, Role::Panel)};
  inks.sync(pieces, kLight);
  inks.choose(0.95F);
  (void)inks.takeChanges();
  inks.sync(pieces, kDark);
  const auto changes = inks.takeChanges();
  CHECK(changes.size() == 1U && changes.front().ink == Ink::White && changes.front().animate);
  settle(inks);
  CHECK(inks.shown(1) == 0.0F);
  inks.sync(pieces, kLight);
  CHECK(!inks.choosing());
  const auto back = inks.takeChanges();
  CHECK(back.size() == 1U && back.front().ink == Ink::Black && back.front().animate);
}

// A surface that stays (the island, the toasts) chooses again for the next banner, not for one more beside the first.
ANDROMEDA_TEST(nextBannerChoosesAgain) {
  RoleInks inks;
  std::vector<RoleInks::Piece> pieces{piece(1, Role::Notice)};
  inks.sync(pieces, kLight);
  inks.choose(0.95F);
  pieces.push_back(piece(2, Role::Notice));
  inks.sync(pieces, kLight);
  CHECK(!inks.choosing());
  CHECK(inks.shown(2) == 1.0F);
  pieces.erase(pieces.begin());
  inks.sync(pieces, kLight);
  CHECK(!inks.choosing());
  inks.sync({}, kLight);
  inks.sync(pieces, kLight);
  CHECK(inks.choosing());
}

// The spring of a banner that turns back into a pill passes its rest and returns: that is no new banner.
ANDROMEDA_TEST(leavingBannerChoosesNothing) {
  RoleInks inks;
  std::array pieces{piece(1, Role::Notice)};
  inks.sync(pieces, kLight);
  inks.choose(0.95F);
  for (const float progress : {0.4F, 0.0F, 0.02F}) {
    pieces[0].glass = {.from = Role::Bar, .to = Role::Notice, .progress = progress, .becomes = Role::Bar};
    inks.sync(pieces, kLight);
    CHECK(!inks.choosing());
  }
}

// The announced glass and the shape that then stands for it are one piece of glass: it chooses once.
ANDROMEDA_TEST(announcedGlassGoesOnAsItsShape) {
  RoleInks inks;
  inks.sync(std::array{piece(0, Role::Menu)}, kLight);
  inks.choose(0.95F);
  inks.sync(std::array{piece(1, Role::Menu)}, kLight);
  CHECK(!inks.choosing());
  CHECK(inks.shown(1) == 1.0F);
  CHECK(!inks.animating());
}

// A submenu opens with the ink of its menu; a parent with none leaves it to look for itself.
ANDROMEDA_TEST(submenuTakesItsMenusInk) {
  RoleInks menu;
  RoleInks submenu;
  const std::array pieces{piece(1, Role::Menu)};
  menu.sync(pieces, kLight);
  submenu.sync(pieces, kLight);
  CHECK(!submenu.adopt(menu));
  CHECK(submenu.choosing());
  menu.choose(0.95F);
  CHECK(submenu.adopt(menu));
  CHECK(submenu.shown(1) == 1.0F);
  CHECK(!submenu.animating());
}

// A pill that becomes a banner crosses between the two inks with the shape's progress, and finds its own ink again.
ANDROMEDA_TEST(roleChangeCrossesWithProgress) {
  RoleInks inks;
  std::array pieces{piece(1, Role::Bar)};
  inks.sync(pieces, kLight);
  look(inks, 1, 0.1F, 0);
  (void)inks.takeChanges();
  pieces[0].glass.to = Role::Notice;
  pieces[0].glass.becomes = Role::Notice;
  pieces[0].glass.progress = 0.25F;
  inks.sync(pieces, kLight);
  inks.choose(0.95F);
  const auto toNotice = inks.takeChanges();
  CHECK_EQ(toNotice.size(), 1U);
  CHECK(toNotice.front().ink == Ink::Black);
  CHECK(!toNotice.front().animate);
  CHECK(inks.shown(1) == 0.25F);
  // It turns round halfway: the same pair of roles, on its way back.
  pieces[0].glass.becomes = Role::Bar;
  inks.sync(pieces, kLight);
  const auto back = inks.takeChanges();
  CHECK_EQ(back.size(), 1U);
  CHECK(back.front().ink == Ink::White);
  CHECK(!back.front().animate);
  CHECK(inks.shown(1) == 0.25F);
  pieces[0].glass.progress = 0.0F;
  inks.sync(pieces, kLight);
  CHECK(inks.takeChanges().empty());
  CHECK(inks.shown(1) == 0.0F);
}

// A new role is told even when its ink is the same: the client keeps one ink per role.
ANDROMEDA_TEST(newRoleIsToldItsInk) {
  RoleInks inks;
  std::array pieces{piece(1, Role::Bar)};
  inks.sync(pieces, kDark);
  look(inks, 1, 0.1F, 0);
  (void)inks.takeChanges();
  pieces[0] = piece(1, Role::Notice);
  inks.sync(pieces, kDark);
  const auto changes = inks.takeChanges();
  CHECK_EQ(changes.size(), 1U);
  CHECK(!changes.empty() && changes.front().ink == Ink::White && !changes.front().animate);
}

// The pill of a bar opens into a card or a banner: the large glass does not outvote the bar, until the workspace
// behind it is another one.
ANDROMEDA_TEST(openedCardKeepsThePillsVote) {
  RoleInks inks;
  std::array pieces{piece(1, Role::Bar, 7), piece(2, Role::Bar, 7)};
  inks.sync(pieces, kDark);
  const auto lookFrom = [&inks](int fromMs, float card) {
    int dueMs = 0;
    for (int ms = fromMs; ms <= fromMs + 2000; ms += 100) {
      inks.addPatch(1, 0.1F, 100.0F);
      inks.addPatch(2, card, card > 0.5F ? 5000.0F : 100.0F);
      inks.measure(false, at(ms), dueMs);
    }
  };
  lookFrom(0, 0.1F);
  settle(inks);
  pieces[1].grown = true;
  inks.sync(pieces, kDark);
  lookFrom(3000, 0.95F);
  settle(inks);
  CHECK(inks.shown(1) == 0.0F);
  pieces[1] = piece(2, Role::Notice, 7);
  inks.sync(pieces, kLight);
  lookFrom(6000, 0.95F);
  CHECK(inks.shown(1) == 0.0F);
  pieces[1] = piece(2, Role::Bar, 7);
  pieces[1].grown = true;
  inks.sync(pieces, kLight);
  inks.recall("elsewhere");
  lookFrom(9000, 0.95F);
  settle(inks);
  CHECK(inks.shown(1) == 1.0F);
}

// A slide takes the ink its workspace had at the start, and a fresh map over a known workspace shows it at once.
ANDROMEDA_TEST(workspaceInkIsRecalled) {
  RoleInks inks;
  const std::array pieces{piece(1, Role::Bar)};
  inks.sync(pieces, kDark);
  look(inks, 1, 0.95F, 0);
  inks.remember("bright");
  look(inks, 1, 0.1F, 100);
  look(inks, 1, 0.1F, 1300);
  inks.remember("dark");
  settle(inks);
  (void)inks.takeChanges();
  inks.recall("bright");
  CHECK(inks.takeChanges().front().ink == Ink::Black);
  CHECK(inks.animating());
  inks.reset();
  inks.sync(pieces, kDark);
  inks.recall("bright");
  CHECK(!inks.animating());
  CHECK(inks.shown(1) == 1.0F);
  inks.keepWorkspaces({"dark"});
  inks.reset();
  inks.sync(pieces, kDark);
  inks.recall("bright");
  CHECK(inks.shown(1) == 0.0F);
}

int main() { return RUN_TESTS(); }
