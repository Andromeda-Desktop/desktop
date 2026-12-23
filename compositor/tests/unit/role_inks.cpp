#include "layer/role_inks.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <iterator>

using andromeda::RoleGlass;
using andromeda::RoleInks;
using glass::Ink;
using glass::Role;

namespace {
  using Ms = std::chrono::milliseconds;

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
  inks.sync(pieces, false);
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
  bar.sync(barPieces, false, &output, &shell);
  island.sync(islandPieces, false, &output, &shell);
  foreign.sync(barPieces, false, &output, &app);
  elsewhere.sync(barPieces, false, &otherOutput, &shell);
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
  inks.sync(pieces, false);
  CHECK(inks.takeChanges().front().ink == Ink::White);
  look(inks, 1, 0.95F, 0);
  const auto changes = inks.takeChanges();
  CHECK_EQ(changes.size(), 1U);
  CHECK(changes.front().ink == Ink::Black);
  CHECK(!changes.front().animate);
  CHECK(!inks.animating());
  CHECK(inks.shown(1) == 1.0F);
}

// Menus and notices follow the scheme and ignore the backdrop; tiles stay white.
ANDROMEDA_TEST(schemeRolesIgnoreTheBackdrop) {
  RoleInks inks;
  const std::array pieces{piece(1, Role::Menu), piece(2, Role::Module)};
  inks.sync(pieces, true);
  CHECK(!inks.followsBackdrop());
  look(inks, 1, 0.0F, 0);
  look(inks, 2, 1.0F, 0);
  CHECK(inks.shown(1) == 1.0F);
  CHECK(inks.shown(2) == 0.0F);
  (void)inks.takeChanges();
  inks.sync(pieces, false);
  const auto changes = inks.takeChanges();
  CHECK_EQ(changes.size(), 1U);
  CHECK_EQ(changes.front().identity, 1U);
  CHECK(changes.front().ink == Ink::White);
  CHECK(changes.front().animate);
  settle(inks);
  CHECK(inks.shown(1) == 0.0F);
}

// A pill that becomes a banner crosses between the two inks with the shape's progress, and finds its own ink again.
ANDROMEDA_TEST(roleChangeCrossesWithProgress) {
  RoleInks inks;
  std::array pieces{piece(1, Role::Bar)};
  inks.sync(pieces, true);
  look(inks, 1, 0.1F, 0);
  (void)inks.takeChanges();
  pieces[0].glass.to = Role::Notice;
  pieces[0].glass.becomes = Role::Notice;
  pieces[0].glass.progress = 0.25F;
  inks.sync(pieces, true);
  const auto toNotice = inks.takeChanges();
  CHECK_EQ(toNotice.size(), 1U);
  CHECK(toNotice.front().ink == Ink::Black);
  CHECK(!toNotice.front().animate);
  CHECK(inks.shown(1) == 0.25F);
  // It turns round halfway: the same pair of roles, on its way back.
  pieces[0].glass.becomes = Role::Bar;
  inks.sync(pieces, true);
  const auto back = inks.takeChanges();
  CHECK_EQ(back.size(), 1U);
  CHECK(back.front().ink == Ink::White);
  CHECK(!back.front().animate);
  pieces[0].glass.progress = 0.0F;
  inks.sync(pieces, true);
  CHECK(inks.takeChanges().empty());
  CHECK(inks.shown(1) == 0.0F);
}

// A new role is told even when its ink is the same: the client keeps one ink per role.
ANDROMEDA_TEST(newRoleIsToldItsInk) {
  RoleInks inks;
  std::array pieces{piece(1, Role::Bar)};
  inks.sync(pieces, false);
  look(inks, 1, 0.1F, 0);
  (void)inks.takeChanges();
  pieces[0] = piece(1, Role::Notice);
  inks.sync(pieces, false);
  const auto changes = inks.takeChanges();
  CHECK_EQ(changes.size(), 1U);
  CHECK(!changes.empty() && changes.front().ink == Ink::White && !changes.front().animate);
}

// The pill of a bar opens into a card or a banner: the large glass does not outvote the bar, until the workspace
// behind it is another one.
ANDROMEDA_TEST(openedCardKeepsThePillsVote) {
  RoleInks inks;
  std::array pieces{piece(1, Role::Bar, 7), piece(2, Role::Bar, 7)};
  inks.sync(pieces, false);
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
  inks.sync(pieces, false);
  lookFrom(3000, 0.95F);
  settle(inks);
  CHECK(inks.shown(1) == 0.0F);
  pieces[1] = piece(2, Role::Notice, 7);
  inks.sync(pieces, true);
  lookFrom(6000, 0.95F);
  CHECK(inks.shown(1) == 0.0F);
  pieces[1] = piece(2, Role::Bar, 7);
  pieces[1].grown = true;
  inks.sync(pieces, true);
  inks.recall("elsewhere");
  lookFrom(9000, 0.95F);
  settle(inks);
  CHECK(inks.shown(1) == 1.0F);
}

// A slide takes the ink its workspace had at the start, and a fresh map over a known workspace shows it at once.
ANDROMEDA_TEST(workspaceInkIsRecalled) {
  RoleInks inks;
  const std::array pieces{piece(1, Role::Bar)};
  inks.sync(pieces, false);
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
  inks.sync(pieces, false);
  inks.recall("bright");
  CHECK(!inks.animating());
  CHECK(inks.shown(1) == 1.0F);
  inks.keepWorkspaces({"dark"});
  inks.reset();
  inks.sync(pieces, false);
  inks.recall("bright");
  CHECK(inks.shown(1) == 0.0F);
}

int main() { return RUN_TESTS(); }
