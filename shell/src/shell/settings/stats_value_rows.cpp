#include "shell/settings/stats_value_rows.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/live_activity/stats_pick.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_page_rows.h"
#include "ui/controls/reorder_controller.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/toggle.h"
#include "ui/style.h"

#include <algorithm>
#include <span>
#include <utility>

namespace settings {

  // What the stats show, like the widgets of a lane: one row per value with its switch, and a handle on those that
  // show, whose order is the order in the bar. Every change is in the bar at once. With three on, the switches of the
  // others wait, and the last one on stays on.
  void addStatsValueRows(Flex& card, const StatsValueRows& rows) {
    const float scale = rows.scale;
    auto shown = std::make_shared<std::vector<std::string>>();
    for (const stats_pick::Metric metric : stats_pick::parse(rows.keys)) {
      shown->emplace_back(stats_pick::keyOf(metric));
    }
    const auto commit = [setOverride = rows.setOverride, changed = rows.changed, path = rows.path, shown] {
      setOverride(path, *shown);
      changed();
    };
    const bool full = shown->size() >= stats_pick::kMost;
    const auto addRow = [&](Flex& list, stats_pick::Metric metric, std::unique_ptr<Node> handle) {
      const std::string key(stats_pick::keyOf(metric));
      const bool on = std::ranges::contains(*shown, key);
      auto row = page_rows::row(scale);
      row->setGap(Style::spaceMd * scale);
      if (handle != nullptr) {
        row->addChild(std::move(handle));
      }
      const std::string name = i18n::tr(stats_pick::nameKey(metric));
      row->addChild(page_rows::title(name, scale));
      row->addChild(ui::toggle({
          .checked = on,
          .enabled = on ? shown->size() > 1 : !full,
          .scale = scale,
          .onChange =
              [shown, commit, key](bool checked) {
                std::erase(*shown, key);
                if (checked) {
                  shown->push_back(key);
                }
                commit();
              },
          .configure =
              [&](Toggle& toggle) {
                toggle.setTabFocusKey("settings.bar.stats." + key); // the rows are rebuilt with every change
                toggle.accessibleState().name = name;
              },
      }));
      return list.addChild(std::move(row));
    };

    auto list = std::make_unique<ReorderList>(scale, [shown, commit](ReorderDrag::Move move) {
      if (applyReorder(*shown, move)) {
        commit();
      }
    });
    list->setAlign(FlexAlign::Stretch);
    std::vector<Node*> places;
    for (std::size_t i = 0; i < shown->size(); ++i) {
      places.push_back(addRow(
          *list, stats_pick::parse(std::span(*shown).subspan(i, 1)).front(),
          list->reorder().makeHandle(i, i18n::tr("settings.controls.list.drag"))
      ));
    }
    addSettingsRowSeparators(*list, scale);
    std::vector<Node*> separators;
    for (const auto& child : list->children()) {
      if (!std::ranges::contains(places, child.get())) {
        separators.push_back(child.get());
      }
    }
    list->reorder().attach(*list, std::move(places), std::move(separators));
    card.addChild(std::move(list));

    for (const stats_pick::Name& name : stats_pick::names(rows.game)) {
      if (!std::ranges::contains(*shown, std::string(name.key))) {
        addRow(card, name.metric, nullptr);
      }
    }
    if (full) {
      page_rows::addFootnote(card, i18n::tr("stats.menu.full"), scale);
    }
  }

} // namespace settings
