// The Bar page lists what the bar draws, and the first edit of an untouched bar keeps the rest of it.

#include "bar/bar_settings.h"
#include "bar/island_lanes.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/bar/bar_widget_registry.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>

TEST_MAIN(bar_shown_lanes) {
  using namespace settings;
  using island_lanes::kCenter;
  using island_lanes::kEnd;
  using island_lanes::kStart;
  using Lane = std::vector<std::string>;
  using Writes = std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>;
  const std::vector<std::string> start{"bar", "default", "start"};
  const std::vector<std::string> center{"bar", "default", "center"};
  const std::vector<std::string> end{"bar", "default", "end"};
  const auto written = [](const Writes& writes, const std::vector<std::string>& path) -> const ConfigOverrideValue* {
    const auto it = std::ranges::find(writes, path, &Writes::value_type::first);
    return it != writes.end() ? &it->second : nullptr;
  };

  // Untouched: the lanes on the screen, not the ones the config holds.
  Config fresh;
  fresh.features.get<BarSettings>().bars = {BarConfig{}};
  TEST_CHECK(shownLane(fresh, start) == kStart && shownLane(fresh, center) == kCenter && shownLane(fresh, end) == kEnd);
  TEST_CHECK(laneAsShipped(fresh, start) && laneAsShipped(fresh, center) && laneAsShipped(fresh, end));
  TEST_CHECK(!laneToRestore(fresh, end).has_value());

  // The first edit writes the whole bar down, with the gap it is drawn with: nothing else on it moves.
  Lane fewer = kEnd;
  std::erase(fewer, "tray");
  Writes writes{{end, fewer}};
  keepOtherLanes(fresh, writes);
  TEST_CHECK(writes.size() == 4);
  TEST_CHECK(written(writes, end) != nullptr && std::get<Lane>(*written(writes, end)) == fewer);
  TEST_CHECK(written(writes, start) != nullptr && std::get<Lane>(*written(writes, start)) == kStart);
  TEST_CHECK(written(writes, center) != nullptr && std::get<Lane>(*written(writes, center)) == kCenter);
  TEST_CHECK(written(writes, {"bar", "default", "widget_spacing"}) != nullptr);
  BarConfig drawnBefore;
  island_lanes::resolve(drawnBefore);
  Config edited = fresh;
  BarConfig& editedBar = edited.features.get<BarSettings>().bars[0];
  editedBar.startWidgets = kStart;
  editedBar.centerWidgets = kCenter;
  editedBar.endWidgets = fewer;
  editedBar.widgetSpacing =
      static_cast<std::int32_t>(std::get<std::int64_t>(*written(writes, {"bar", "default", "widget_spacing"})));
  BarConfig drawnAfter = editedBar;
  island_lanes::resolve(drawnAfter);
  TEST_CHECK(
      drawnAfter.startWidgets == drawnBefore.startWidgets && drawnAfter.centerWidgets == drawnBefore.centerWidgets
  );
  TEST_CHECK(drawnAfter.endWidgets == fewer && drawnAfter.widgetSpacing == drawnBefore.widgetSpacing);

  // The next edit writes its own lane only.
  Writes second{{start, Lane{"launcher_button"}}};
  keepOtherLanes(edited, second);
  TEST_CHECK(second.size() == 1);

  // Reset of the only changed lane, once its own value is gone: the bar counts as untouched again.
  TEST_CHECK(!laneAsShipped(edited, end) && laneAsShipped(edited, start));
  Config dropped = edited;
  BarConfig& droppedBar = dropped.features.get<BarSettings>().bars[0];
  droppedBar.endWidgets = BarConfig{}.endWidgets;
  TEST_CHECK(shownLane(dropped, end) == kEnd && !laneToRestore(dropped, end).has_value());
  // With another lane still the user's own, the shipped widgets are written back.
  droppedBar.startWidgets = {"launcher_button"};
  TEST_CHECK(laneToRestore(dropped, end) == std::optional(kEnd));
  droppedBar.centerWidgets.clear();
  TEST_CHECK(laneToRestore(dropped, center) == std::optional(kCenter));

  // A bar someone arranged is listed and kept as it is, old lanes included.
  Config own;
  own.features.get<BarSettings>().bars = {BarConfig{}};
  own.features.get<BarSettings>().bars[0].endWidgets = {"clock", "media"};
  TEST_CHECK(shownLane(own, start) == BarConfig{}.startWidgets && shownLane(own, end) == (Lane{"clock", "media"}));
  Writes ownWrites{{end, Lane{"clock"}}};
  keepOtherLanes(own, ownWrites);
  TEST_CHECK(ownWrites.size() == 1);

  // An untouched bar in one piece lists what it draws, and an edit keeps the other lanes.
  Config piece;
  piece.features.get<BarSettings>().bars = {BarConfig{}};
  BarConfig& pieceBar = piece.features.get<BarSettings>().bars[0];
  pieceBar.islands = false;
  TEST_CHECK(shownLane(piece, start) == island_lanes::kWholeStart && shownLane(piece, center).empty());
  TEST_CHECK(shownLane(piece, end) == island_lanes::kWholeEnd && laneAsShipped(piece, end));
  Writes pieceWrites{{start, Lane{"clock"}}};
  keepOtherLanes(piece, pieceWrites);
  TEST_CHECK(written(pieceWrites, end) != nullptr && std::get<Lane>(*written(pieceWrites, end)) == island_lanes::kWholeEnd);
  TEST_CHECK(written(pieceWrites, center) == nullptr);
  pieceBar.startWidgets = {"clock"};
  TEST_CHECK(laneToRestore(piece, end) == std::optional(island_lanes::kWholeEnd));

  // One screen of its own: the other lanes are kept there too, and the bar of the other screens is not touched.
  Config screen = fresh;
  screen.features.get<BarSettings>().bars[0].monitorOverrides.push_back(BarMonitorOverride{.match = "eDP-1"});
  Writes screenWrites{{{"bar", "default", "monitor", "eDP-1", "end"}, fewer}};
  keepOtherLanes(screen, screenWrites);
  TEST_CHECK(screenWrites.size() == 4);
  TEST_CHECK(std::ranges::all_of(screenWrites, [](const auto& write) { return write.first.size() == 5; }));

  // A bar has the widgets of its lanes, and those of a group that stands in one.
  TEST_CHECK(barHas(fresh, start, "on_screen_keyboard") && !barHas(own, end, "on_screen_keyboard"));
  Config grouped = own;
  BarConfig& groupedBar = grouped.features.get<BarSettings>().bars[0];
  groupedBar.widgetCapsuleGroups = {BarCapsuleGroupStyle{.id = "tools", .members = {"shelf", "on_screen_keyboard"}}};
  TEST_CHECK(!barHas(grouped, end, "on_screen_keyboard"));
  groupedBar.endWidgets = {"group:tools", "clock"};
  TEST_CHECK(barHas(grouped, start, "on_screen_keyboard") && !barHas(grouped, start, "screenshot"));

  // Breaks are no widgets.
  TEST_CHECK(shownWidgetCount(BarConfig{}) == kStart.size() + kCenter.size() + kEnd.size() - 2);

  // Every widget a fresh bar draws has a name of its own.
  for (const auto* lane : {&kStart, &kCenter, &kEnd}) {
    for (const auto& name : *lane) {
      const auto info = widgetReferenceInfo(fresh, name);
      TEST_CHECK(info.kind == WidgetReferenceKind::BuiltIn && info.title != name);
    }
  }
  // So does every widget that comes with a layout; one the user made or changed keeps the name it was given.
  Config seeded = fresh;
  auto& widgets = seeded.features.get<BarWidgets>().byName;
  for (const auto& [name, widget] : widgets) {
    TEST_CHECK(!widgetReferenceInfo(seeded, name).title.contains('_'));
  }
  TEST_CHECK(widgetReferenceInfo(seeded, "macos_clock").title == widgetReferenceInfo(seeded, "clock").title);
  TEST_CHECK(widgetReferenceInfo(seeded, "task_view").title != widgetReferenceInfo(seeded, "start").title);
  widgets["my_clock"].type = "clock";
  widgets["macos_clock"].type = "media";
  TEST_CHECK(widgetReferenceInfo(seeded, "my_clock").title == "my_clock");
  TEST_CHECK(widgetReferenceInfo(seeded, "macos_clock").title == "macos_clock");

  TEST_CHECK(widgetTypeForReference(fresh, "island_app") == "active_window");
  TEST_CHECK(widgetTypeForReference(fresh, "island_break").empty());
  return 0;
}
