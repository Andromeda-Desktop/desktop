// Settings > Keyboard and mouse > Touchpad gestures: what each choice writes and how it reads back.

#include "shell/settings/gesture_choices.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>

namespace {

  using namespace settings::gestures;

  // The settings after `writes`, as the compositor would report them.
  State apply(const Slot& slot, State state, const Writes& writes) {
    for (const auto& [key, value] : writes) {
      if (key == "use") {
        state.use = value;
      } else if (key == "repeat") {
        state.repeat = value == "true";
      } else {
        state.actions[key == slot.ways[0] ? 0 : 1] = value;
      }
    }
    return state;
  }

} // namespace

TEST_MAIN(gesture_choices) {
  const auto& [threeSide, threeUp, fourSide, fourUp, pinch] = kSlots;
  const State untouched{.use = "auto", .actions = {}};

  // The built-in uses follow the way the workspaces run.
  TEST_CHECK(shown(threeSide, untouched, false) == Use::Windows);
  TEST_CHECK(shown(threeUp, untouched, false) == Use::Workspaces);
  TEST_CHECK(shown(threeSide, untouched, true) == Use::Workspaces);
  TEST_CHECK(shown(threeUp, untouched, true) == Use::Windows);
  TEST_CHECK(shown(fourSide, untouched, false) == Use::Nothing);
  TEST_CHECK(shown(fourUp, untouched, true) == Use::Overview);
  TEST_CHECK(shown(pinch, untouched, false) == Use::Overview);

  for (const Slot& slot : kSlots) {
    // Every choice reads back as itself, also after another one.
    for (const Use use : uses(slot)) {
      const State chosen = apply(slot, untouched, choose(slot, use));
      TEST_CHECK(shown(slot, chosen, false) == use);
      TEST_CHECK(shown(slot, chosen, true) == use);
      for (const Use next : uses(slot)) {
        TEST_CHECK(shown(slot, apply(slot, chosen, choose(slot, next)), false) == next);
      }
      // A way of its own starts from what the gesture did, and going back leaves nothing behind.
      const State ways = apply(slot, chosen, split(slot, chosen, false));
      TEST_CHECK(ways.use == "actions" && !ways.actions[0].empty() && !ways.actions[1].empty());
      const State back = apply(slot, ways, reset(slot));
      TEST_CHECK(back.use == "auto" && back.actions == untouched.actions && !back.repeat);
    }
    TEST_CHECK(std::ranges::find(uses(slot), Use::Own) == uses(slot).end());
  }

  // Up and right are louder, whichever way comes first.
  TEST_CHECK(apply(threeUp, untouched, choose(threeUp, Use::Volume)).actions[0] == "shell:volume-up");
  TEST_CHECK(apply(fourSide, untouched, choose(fourSide, Use::Volume)).actions[1] == "shell:volume-up");
  TEST_CHECK(apply(fourSide, untouched, choose(fourSide, Use::Volume)).repeat);

  // Only steps repeat: opening the launcher again at each centimetre would close it.
  State own = apply(pinch, untouched, split(pinch, untouched, false));
  own = apply(pinch, own, chooseAction(pinch, own, 0, "shell:volume-down"));
  TEST_CHECK(!own.repeat && own.actions[1] == "overview-toggle");
  own = apply(pinch, own, chooseAction(pinch, own, 1, "none"));
  TEST_CHECK(own.repeat && shown(pinch, own, false) == Use::Own);
  own = apply(pinch, own, chooseAction(pinch, own, 1, "shell:panel-toggle launcher"));
  TEST_CHECK(!own.repeat && own.actions[0] == "shell:volume-down");
  own = apply(pinch, own, chooseAction(pinch, own, 0, "none"));
  own = apply(pinch, own, chooseAction(pinch, own, 1, "none"));
  TEST_CHECK(!own.repeat && own.actions[0] == "none" && own.actions[1] == "none");

  // Actions written by hand that no choice covers show as each way's own.
  TEST_CHECK(
      shown(fourSide, {.use = "actions", .actions = {"shell:volume-down", "shell:volume-up"}}, false) == Use::Own
  );
  return 0;
}
