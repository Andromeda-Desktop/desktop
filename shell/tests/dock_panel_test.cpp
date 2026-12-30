// The dock as a pill of the panel: when it goes there by itself, when only by choice, and what stands in the lanes then.

#include "dock/dock_panel.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(dock_panel) {
  using island_lanes::Lane;
  const auto bar = [](std::string position) {
    BarConfig out;
    out.position = std::move(position);
    out.islands = true;
    island_lanes::apply(out);
    return out;
  };
  const DockSettings unset;

  // By itself: at the bottom only, from the dock's own default place, in lanes the user never touched.
  TEST_CHECK(dock_panel::shown(unset, bar("bottom")));
  TEST_CHECK(!dock_panel::shown(unset, bar("top")));
  DockSettings left;
  left.position = DockEdge::Left;
  TEST_CHECK(!dock_panel::shown(left, bar("bottom")));
  BarConfig mine = bar("bottom");
  mine.startWidgets = {"launcher", "island_app", "media"};
  TEST_CHECK(!dock_panel::shown(unset, mine));

  // By choice: also at the top and in a bar of the user's own. A dock placed at an edge stays there.
  DockSettings chosen;
  chosen.place = DockPlace::Panel;
  TEST_CHECK(dock_panel::shown(chosen, bar("top")) && dock_panel::shown(chosen, mine));
  DockSettings placed;
  placed.place = DockPlace::Edge;
  TEST_CHECK(!dock_panel::shown(placed, bar("bottom")));

  // Where there is no room for it, or no dock, there is no pill.
  BarConfig full = bar("bottom");
  full.islands = false;
  TEST_CHECK(!dock_panel::shown(chosen, bar("left")) && !dock_panel::shown(chosen, full));
  DockSettings off = chosen;
  off.enabled = false;
  TEST_CHECK(!dock_panel::shown(off, bar("bottom")));

  // Settings asks without lanes resolved.
  BarConfig raw;
  raw.position = "bottom";
  raw.islands = true;
  TEST_CHECK(dock_panel::barShowing(unset, {raw}) != nullptr && dock_panel::barShowing(placed, {raw}) == nullptr);

  // It takes the app name's place as an island of its own, and the Trash stands before the Shelf. Applied twice, once.
  BarConfig holding = bar("bottom");
  dock_panel::apply(holding, unset);
  dock_panel::apply(holding, unset);
  TEST_CHECK(std::ranges::count(holding.startWidgets, dock_panel::kApps) == 1);
  TEST_CHECK(!std::ranges::contains(holding.startWidgets, "island_app"));
  TEST_CHECK(holding.startWidgets.back() == dock_panel::kApps && *(holding.startWidgets.end() - 2) == "island_break");
  const auto trash = std::ranges::find(holding.endWidgets, dock_panel::kTrash);
  TEST_CHECK(trash != holding.endWidgets.end() && *std::next(trash) == "shelf");
  TEST_CHECK(holding.centerWidgets == bar("bottom").centerWidgets);

  dock_panel::apply(mine, chosen);
  TEST_CHECK((mine.startWidgets == Lane{"launcher", "island_break", dock_panel::kApps, "island_break", "media"}));

  DockSettings bare = chosen;
  bare.showTrash = false;
  BarConfig noTrash = bar("top");
  dock_panel::apply(noTrash, bare);
  TEST_CHECK(noTrash.endWidgets == bar("top").endWidgets);
  return 0;
}
