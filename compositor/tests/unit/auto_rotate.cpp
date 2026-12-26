#include "output/auto_rotate.h"

#include "check.h"

#include <array>
#include <optional>

using andromeda::AutoRotate;
using andromeda::autoRotates;
using andromeda::AutoRotateState;
using andromeda::PanelEdgeUp;
using andromeda::PanelSize;
using andromeda::PanelTurn;
using andromeda::panelTurn;
using andromeda::shiftBesideTurn;
using andromeda::uprightTransform;
using andromeda::usedAsTablet;

namespace {

  constexpr PanelTurn kChosen{.kind = PanelTurn::Kind::Chosen};
  constexpr PanelTurn kKept{.kind = PanelTurn::Kind::Kept};

  constexpr PanelTurn turned(int transform) { return {.kind = PanelTurn::Kind::Turned, .transform = transform}; }

} // namespace

ANDROMEDA_TEST(theTabletSwitchDecidesAndTouchAloneCountsWithoutOne) {
  CHECK(usedAsTablet(true, false, true));
  CHECK(!usedAsTablet(false, true, false));
  CHECK(usedAsTablet(std::nullopt, true, false));
  CHECK(!usedAsTablet(std::nullopt, true, true));
  CHECK(!usedAsTablet(std::nullopt, false, false));
}

ANDROMEDA_TEST(theUpperEdgeGivesTheTransform) {
  CHECK_EQ(uprightTransform(PanelEdgeUp::Unknown), std::optional<int>());
  CHECK_EQ(uprightTransform(PanelEdgeUp::Top), std::optional(0));
  CHECK_EQ(uprightTransform(PanelEdgeUp::Left), std::optional(1));
  CHECK_EQ(uprightTransform(PanelEdgeUp::Bottom), std::optional(2));
  CHECK_EQ(uprightTransform(PanelEdgeUp::Right), std::optional(3));
}

ANDROMEDA_TEST(aPanelTurnsOnlyWhenItsModeAsks) {
  AutoRotateState state{.mode = AutoRotate::Tablet, .tablet = false, .edge = PanelEdgeUp::Left};
  CHECK_EQ(panelTurn(state), kChosen);
  CHECK(!autoRotates(state));
  state.tablet = true;
  CHECK_EQ(panelTurn(state), turned(1));
  CHECK(autoRotates(state));
  state.mode = AutoRotate::Never;
  CHECK_EQ(panelTurn(state), kChosen);
  CHECK(!autoRotates(state));
  state = {.mode = AutoRotate::Always, .tablet = false, .edge = PanelEdgeUp::Bottom};
  CHECK_EQ(panelTurn(state), turned(2));
  CHECK(autoRotates(state));
}

ANDROMEDA_TEST(noReadingKeepsWhatThePanelShows) {
  CHECK_EQ(panelTurn({.mode = AutoRotate::Always, .edge = PanelEdgeUp::Unknown}), kKept);
  // Back in laptop use it does not matter how the computer was last held.
  CHECK_EQ(panelTurn({.mode = AutoRotate::Tablet, .tablet = false, .edge = PanelEdgeUp::Unknown}), kChosen);
}

ANDROMEDA_TEST(theLockHoldsWithoutTheSensorAndOnlyWhereThePanelWouldTurn) {
  AutoRotateState state{.mode = AutoRotate::Tablet, .tablet = true, .edge = PanelEdgeUp::Top, .locked = 3};
  CHECK_EQ(panelTurn(state), turned(3));
  CHECK(!autoRotates(state));
  state.edge = PanelEdgeUp::Unknown;
  CHECK_EQ(panelTurn(state), turned(3));
  state.tablet = false;
  CHECK_EQ(panelTurn(state), kChosen);
}

ANDROMEDA_TEST(aTransformPickedByHandHoldsUntilTheNextTurn) {
  AutoRotateState state{.mode = AutoRotate::Always, .edge = PanelEdgeUp::Left, .dismissed = PanelEdgeUp::Left};
  CHECK_EQ(panelTurn(state), kChosen);
  // The sensor is still needed to see that turn.
  CHECK(autoRotates(state));
  state.edge = PanelEdgeUp::Top;
  CHECK_EQ(panelTurn(state), turned(0));
}

ANDROMEDA_TEST(displaysRightAndBelowStayNextToATurnedPanel) {
  const std::array panel{100, 50};
  const PanelSize landscape{1920, 1200};
  const PanelSize portrait{1200, 1920};
  const auto shift = [&](std::array<int, 2> position) { return shiftBesideTurn(panel, landscape, portrait, position); };
  CHECK_EQ(shift({2020, 50}), (std::array{-720, 0}));
  CHECK_EQ(shift({100, 1250}), (std::array{0, 720}));
  CHECK_EQ(shift({2020, 1250}), (std::array{-720, 720}));
  // Left of it, above it, or beside only a part of it.
  CHECK_EQ(shift({-1820, 50}), (std::array{0, 0}));
  CHECK_EQ(shift({100, -1030}), (std::array{0, 0}));
  CHECK_EQ(shiftBesideTurn(panel, landscape, landscape, {2020, 50}), (std::array{0, 0}));
}

int main() { return RUN_TESTS(); }
