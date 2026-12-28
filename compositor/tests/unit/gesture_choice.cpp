#include "input/gesture_choice.h"

#include "check.h"

using andromeda::ActionTravel;
using andromeda::GesturesSettings;
using andromeda::GestureUse;
using andromeda::pinchUse;
using andromeda::swipeUse;

ANDROMEDA_TEST(gesturesKeepTheirBuiltInUseUntilOneIsChosen) {
  const GesturesSettings gestures;
  // Three fingers along the workspaces switch them, across they move through windows, whichever way workspaces run.
  CHECK(swipeUse(gestures, 3, false, false) == GestureUse::Workspaces);
  CHECK(swipeUse(gestures, 3, true, false) == GestureUse::Windows);
  CHECK(swipeUse(gestures, 3, true, true) == GestureUse::Workspaces);
  CHECK(swipeUse(gestures, 3, false, true) == GestureUse::Windows);
  for (const bool workspacesHorizontal : {false, true}) {
    CHECK(swipeUse(gestures, 4, false, workspacesHorizontal) == GestureUse::Overview);
    CHECK(swipeUse(gestures, 4, true, workspacesHorizontal) == GestureUse::None);
  }
  CHECK(pinchUse(gestures) == GestureUse::Overview);
}

ANDROMEDA_TEST(aChosenUseHoldsWhicheverWayWorkspacesRun) {
  GesturesSettings gestures;
  gestures.threeHorizontal.use = GestureUse::Workspaces;
  gestures.fourHorizontal.use = GestureUse::Windows;
  gestures.fourPinch.use = GestureUse::Actions;
  for (const bool workspacesHorizontal : {false, true}) {
    CHECK(swipeUse(gestures, 3, true, workspacesHorizontal) == GestureUse::Workspaces);
    CHECK(swipeUse(gestures, 4, true, workspacesHorizontal) == GestureUse::Windows);
  }
  // Each gesture is its own: the others keep theirs.
  CHECK(swipeUse(gestures, 3, false, false) == GestureUse::Workspaces);
  CHECK(swipeUse(gestures, 4, false, false) == GestureUse::Overview);
  CHECK(pinchUse(gestures) == GestureUse::Actions);
}

ANDROMEDA_TEST(anActionRunsOncePerSwipe) {
  ActionTravel travel;
  travel.reset(false);
  CHECK_EQ(travel.push(30.0), 0);
  CHECK_EQ(travel.push(-10.0), 0);
  CHECK_EQ(travel.push(45.0), 1);
  // Neither more travel nor a turn back runs it, or the other one, again.
  CHECK_EQ(travel.push(400.0), 0);
  CHECK_EQ(travel.push(-900.0), 0);
  travel.reset(false);
  CHECK_EQ(travel.push(-60.0), -1);
}

ANDROMEDA_TEST(aRepeatingActionStepsBothWays) {
  ActionTravel travel;
  travel.reset(true);
  CHECK_EQ(travel.push(59.0), 0);
  CHECK_EQ(travel.push(1.0), 1);
  CHECK_EQ(travel.push(39.0), 0);
  CHECK_EQ(travel.push(1.0), 1);
  CHECK_EQ(travel.push(85.0), 2);
  // The 5 left over count toward the way back.
  CHECK_EQ(travel.push(-44.0), 0);
  CHECK_EQ(travel.push(-1.0), -1);
  // One fast reading runs every step it covers.
  travel.reset(true);
  CHECK_EQ(travel.push(-(ActionTravel::kFirstPx + 3 * ActionTravel::kStepPx)), -4);
}

int main() { return RUN_TESTS(); }
