// The islands bar: untouched lanes get the newest widgets, a bar the user rearranged in any lane stays as it is.

#include "config/island_lanes.h"

#include "tests/test_check.h"

int main() {
  using namespace island_lanes;
  const auto bar = [](Lane start, Lane center, Lane end) {
    BarConfig out;
    out.startWidgets = std::move(start);
    out.centerWidgets = std::move(center);
    out.endWidgets = std::move(end);
    apply(out);
    return out;
  };
  const BarConfig unset;

  // Never saved, and saved as it was before the tools came.
  for (const auto& own : {bar(unset.startWidgets, {}, unset.endWidgets), bar(kStartBefore, {}, kEndBefore),
                          bar(kStart, {}, kEndFirst), bar(kStart, kCenter, kEndTools), bar(kStart, {}, kEndKeyboard),
                          bar(kStart, {}, kEndLanguage), bar(kStart, kCenter, kEndToolsKeyboard)}) {
    TEST_CHECK(own.startWidgets == kStart && own.centerWidgets == kCenter && own.endWidgets == kEnd);
  }

  // What the user left, put back beside the clock, stays.
  const Lane left{"live_left", "clock_room", "live_ahead"};
  TEST_CHECK(bar(kStart, left, kEnd).centerWidgets == left);

  // The pills taken out of the newest bar do not come back.
  TEST_CHECK(bar(kStart, {}, kEnd).centerWidgets.empty());
  const auto toolsOnly = bar(kStart, {}, kEndTools);
  TEST_CHECK(toolsOnly.centerWidgets.empty() && toolsOnly.endWidgets == kEnd);

  // One lane rearranged: neither that one nor the others change.
  const Lane mine{"launcher_button", "media", "island_app"};
  const auto start = bar(mine, {}, kEndBefore);
  TEST_CHECK(start.startWidgets == mine && start.centerWidgets.empty() && start.endWidgets == kEndBefore);
  const auto center = bar(kStartBefore, {"media"}, kEndBefore);
  TEST_CHECK(center.startWidgets == kStartBefore && center.centerWidgets == Lane{"media"} && center.endWidgets == kEndBefore);
  const auto end = bar(kStartBefore, {}, {"notifications", "tray"});
  TEST_CHECK(end.startWidgets == kStartBefore && end.centerWidgets.empty() && end.endWidgets == (Lane{"notifications", "tray"}));

  // A bar along a side has no room for pills beside its clock.
  BarConfig side;
  side.position = "left";
  apply(side);
  TEST_CHECK(side.centerWidgets.empty() && side.endWidgets == kEnd);
  return 0;
}
