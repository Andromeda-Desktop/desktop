#include "bar/bar_overrides.h"

#include "bar/bar_settings.h"
#include "bar/panel_anchor_settings.h"
#include "config/config_service.h"
#include "config/feature_settings.h"
#include "util/string_utils.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <set>
#include <utility>

using andromeda::config::ListedTable;

namespace {

  std::vector<std::string> barPath(std::string_view name) { return {"bar", std::string(name)}; }

  std::vector<std::string> monitorPath(std::string_view barName, std::string_view match) {
    return {"bar", std::string(barName), "monitor", std::string(match)};
  }

  const BarConfig* findBarConfig(const Config& cfg, std::string_view name) {
    const auto it = std::ranges::find(bars(cfg), name, &BarConfig::name);
    return it != bars(cfg).end() ? &*it : nullptr;
  }

  const BarMonitorOverride* findBarMonitorOverride(const BarConfig& bar, std::string_view match) {
    const auto it = std::ranges::find(bar.monitorOverrides, match, &BarMonitorOverride::match);
    return it != bar.monitorOverrides.end() ? &*it : nullptr;
  }

  std::vector<std::string> barOrderNames(const std::vector<BarConfig>& bars) {
    std::vector<std::string> order;
    order.reserve(bars.size());
    for (const auto& bar : bars) {
      order.push_back(bar.name);
    }
    return order;
  }

  // A file's monitor table is listed by its `match` when it has one, else by its key.
  void barTablesInFiles(const toml::table& root, std::set<std::vector<std::string>>& paths) {
    const auto* bars = root["bar"].as_table();
    if (bars == nullptr) {
      return;
    }
    for (const auto& [barName, barNode] : *bars) {
      const auto* barTable = barNode.as_table();
      if (barTable == nullptr) {
        continue;
      }
      paths.insert(barPath(barName.str()));
      const auto* monitors = (*barTable)["monitor"].as_table();
      if (monitors == nullptr) {
        continue;
      }
      for (const auto& [monitorName, monitorNode] : *monitors) {
        const auto* monitorTable = monitorNode.as_table();
        if (monitorTable == nullptr) {
          continue;
        }
        const auto match = (*monitorTable)["match"].value<std::string>();
        paths.insert(monitorPath(barName.str(), match ? std::string_view(*match) : monitorName.str()));
      }
    }
  }

  ListedTable listedBarTable(const Config& config, const std::vector<std::string>& path) {
    if (path.size() == 2 && path[0] == "bar") {
      return findBarConfig(config, path[1]) != nullptr ? ListedTable::InEffect : ListedTable::Yes;
    }
    const bool monitor = path.size() == 4 && path[0] == "bar" && path[2] == "monitor";
    return monitor ? ListedTable::Yes : ListedTable::No;
  }

  // A capsule_group override replaces the whole array, so clearing a lane override can restore a
  // config-file lane whose group token the override no longer defines. Rewrites the affected
  // arrays in the draft so every referenced group resolves again.
  void reconcileCapsuleGroupOverrides(OverrideDraft& draft) {
    const toml::node* barNodes = draft.find({"bar"});
    const toml::table* barRoot = barNodes != nullptr ? barNodes->as_table() : nullptr;
    if (barRoot == nullptr) {
      return;
    }

    // Scope = the table owning a capsule_group array: a bar, or one of its monitor overrides.
    std::vector<std::vector<std::string>> scopePaths;
    for (const auto& [barName, barNode] : *barRoot) {
      const auto* barTable = barNode.as_table();
      if (barTable == nullptr) {
        continue;
      }
      const std::string name(barName.str());
      if (barTable->contains("capsule_group")) {
        scopePaths.push_back({"bar", name, "capsule_group"});
      }
      const auto* monitorRoot = barTable->get_as<toml::table>("monitor");
      if (monitorRoot == nullptr) {
        continue;
      }
      for (const auto& [match, monitorNode] : *monitorRoot) {
        const auto* monitorTable = monitorNode.as_table();
        if (monitorTable != nullptr && monitorTable->contains("capsule_group")) {
          scopePaths.push_back({"bar", name, "monitor", std::string(match.str()), "capsule_group"});
        }
      }
    }
    if (scopePaths.empty()) {
      return;
    }

    const auto resolved = draft.read();
    const auto fileConfig = draft.files();
    if (!resolved.has_value() || !fileConfig.has_value()) {
      return;
    }

    for (const auto& path : scopePaths) {
      const BarConfig* bar = findBarConfig(*resolved, path[1]);
      const BarConfig* fileBar = findBarConfig(*fileConfig, path[1]);
      if (bar == nullptr || fileBar == nullptr) {
        continue;
      }

      const bool monitorScope = path.size() == 5;
      const BarMonitorOverride* ovr = monitorScope ? findBarMonitorOverride(*bar, path[3]) : nullptr;
      if (monitorScope && (ovr == nullptr || !ovr->widgetCapsuleGroups.has_value())) {
        continue;
      }
      const BarMonitorOverride* fileOvr = monitorScope ? findBarMonitorOverride(*fileBar, path[3]) : nullptr;

      const std::vector<BarCapsuleGroupStyle>& current =
          monitorScope ? *ovr->widgetCapsuleGroups : bar->widgetCapsuleGroups;
      const std::vector<BarCapsuleGroupStyle>& base = fileOvr != nullptr && fileOvr->widgetCapsuleGroups.has_value()
          ? *fileOvr->widgetCapsuleGroups
          : fileBar->widgetCapsuleGroups;
      const std::set<std::string> referenced =
          monitorScope ? capsuleGroupRefsForMonitorScope(*bar, *ovr) : capsuleGroupRefsForBarScope(*bar);

      const std::vector<BarCapsuleGroupStyle> reconciled = reconcileCapsuleGroups(current, base, referenced);
      if (reconciled == current) {
        continue;
      }
      if (reconciled == base) {
        draft.erase(path);
        continue;
      }
      draft.set(path, overrideRows(reconciled));
    }
  }

  // {"bar", name, lane} or {"bar", name, "monitor", match, lane}, lane being a widget list.
  bool isBarLanePath(const std::vector<std::string>& path) {
    const bool barScope = path.size() == 3 && path[0] == "bar";
    const bool monitorScope = path.size() == 5 && path[0] == "bar" && path[2] == "monitor";
    if (!barScope && !monitorScope) {
      return false;
    }
    const std::string& lane = path.back();
    return lane == "start" || lane == "center" || lane == "end";
  }

  std::vector<std::string> capsuleGroupPathForBarLanePath(const std::vector<std::string>& lanePath) {
    std::vector<std::string> path(lanePath.begin(), lanePath.end() - 1);
    path.emplace_back("capsule_group");
    return path;
  }

  const std::vector<std::string>* barLaneWidgets(const Config& cfg, const std::vector<std::string>& lanePath) {
    const BarConfig* bar = findBarConfig(cfg, lanePath[1]);
    if (bar == nullptr) {
      return nullptr;
    }
    const std::string& lane = lanePath.back();
    if (lanePath.size() == 5) {
      const BarMonitorOverride* ovr = findBarMonitorOverride(*bar, lanePath[3]);
      if (ovr == nullptr) {
        return nullptr;
      }
      const std::optional<std::vector<std::string>>& laneOverride =
          lane == "start" ? ovr->startWidgets : (lane == "center" ? ovr->centerWidgets : ovr->endWidgets);
      if (laneOverride.has_value()) {
        return &*laneOverride;
      }
    }
    return lane == "start" ? &bar->startWidgets : (lane == "center" ? &bar->centerWidgets : &bar->endWidgets);
  }

  const std::vector<BarCapsuleGroupStyle>*
  barLaneCapsuleGroups(const Config& cfg, const std::vector<std::string>& lanePath) {
    const BarConfig* bar = findBarConfig(cfg, lanePath[1]);
    if (bar == nullptr) {
      return nullptr;
    }
    if (lanePath.size() == 5) {
      const BarMonitorOverride* ovr = findBarMonitorOverride(*bar, lanePath[3]);
      if (ovr != nullptr && ovr->widgetCapsuleGroups.has_value()) {
        return &*ovr->widgetCapsuleGroups;
      }
    }
    return &bar->widgetCapsuleGroups;
  }

  void collectLaneGroupIds(const std::vector<std::string>& lane, std::set<std::string>& out) {
    for (const std::string& entry : lane) {
      if (isCapsuleGroupToken(entry)) {
        out.insert(capsuleGroupTokenId(entry));
      }
    }
  }

  // Lane equality as the settings GUI presents it: the widget list plus the styles of the capsule
  // groups that list references. Groups the lane does not reference belong to another lane.
  bool barLaneContentEqual(const Config& a, const Config& b, const std::vector<std::string>& lanePath) {
    const std::vector<std::string>* laneA = barLaneWidgets(a, lanePath);
    const std::vector<std::string>* laneB = barLaneWidgets(b, lanePath);
    if (laneA == nullptr || laneB == nullptr) {
      return laneA == laneB;
    }
    if (*laneA != *laneB) {
      return false;
    }
    const std::vector<BarCapsuleGroupStyle>* groupsA = barLaneCapsuleGroups(a, lanePath);
    const std::vector<BarCapsuleGroupStyle>* groupsB = barLaneCapsuleGroups(b, lanePath);
    for (const std::string& entry : *laneA) {
      if (!isCapsuleGroupToken(entry)) {
        continue;
      }
      const std::string id = capsuleGroupTokenId(entry);
      const auto findGroup = [&id](const std::vector<BarCapsuleGroupStyle>* groups) -> const BarCapsuleGroupStyle* {
        if (groups == nullptr) {
          return nullptr;
        }
        const auto it = std::ranges::find(*groups, id, &BarCapsuleGroupStyle::id);
        return it != groups->end() ? &*it : nullptr;
      };
      const BarCapsuleGroupStyle* groupA = findGroup(groupsA);
      const BarCapsuleGroupStyle* groupB = findGroup(groupsB);
      if (groupA == nullptr || groupB == nullptr) {
        if (groupA != groupB) {
          return false;
        }
        continue;
      }
      if (*groupA != *groupB) {
        return false;
      }
    }
    return true;
  }

} // namespace

const andromeda::config::OverrideHooks& barOverrideHooks() {
  static const andromeda::config::OverrideHooks hooks{
      .tablesInFiles = barTablesInFiles,
      .listedTable = listedBarTable,
      .keepsEmptyTables = true,
      // A monitor's lane stays when it equals its bar's: the monitor then no longer follows the bar.
      .presenceIsSemantic = [](const std::vector<std::string>& path) {
        return path.size() == 5 && isBarLanePath(path);
      },
      .tidyOverrides = reconcileCapsuleGroupOverrides,
  };
  return hooks;
}

bool isOverrideOnlyBar(const ConfigService& config, std::string_view name) {
  return !name.empty() && config.isOverrideOnlyTable(barPath(name));
}

bool canMoveBarOverride(const ConfigService& config, std::string_view name, int direction) {
  if (direction == 0 || name.empty()) {
    return false;
  }

  const std::vector<BarConfig>& bars = ::bars(config.config());
  const auto barIt = std::ranges::find(bars, name, &BarConfig::name);
  if (barIt == bars.end()) {
    return false;
  }

  if (direction < 0) {
    return barIt != bars.begin();
  }

  return std::next(barIt) != bars.end();
}

bool canDeleteBarOverride(const ConfigService& config, std::string_view name) {
  return bars(config.config()).size() > 1 && isOverrideOnlyBar(config, name);
}

bool createBarOverride(ConfigService& config, std::string_view name) {
  return config.editOverrides(
      [&config, name = std::string(name)](OverrideDraft& draft) {
        if (name.empty() || findBarConfig(config.config(), name) != nullptr || draft.find(barPath(name)) != nullptr) {
          return false;
        }

        const std::vector<BarConfig>& bars = ::bars(config.config());
        const toml::node* held = draft.find({"bar"});
        const toml::table* heldBars = held != nullptr ? held->as_table() : nullptr;
        // The built-in bar is there only while nobody defines one, so the first bar added writes it down too.
        if (!config.filesHoldTableUnder({"bar"})
            && (heldBars == nullptr || heldBars->empty())
            && bars.size() == 1
            && bars.front().name == "default") {
          draft.set({"bar", "default", "enabled"}, bars.front().enabled);
        }
        draft.set({"bar", name, "enabled"}, true);

        auto order = barOrderNames(bars);
        order.push_back(name);
        draft.set({"bar", "order"}, std::move(order));
        return true;
      },
      nullptr
  );
}

bool moveBarOverride(ConfigService& config, std::string_view name, int direction) {
  return config.editOverrides(
      [&config, name = std::string(name), direction](OverrideDraft& draft) {
        if (!canMoveBarOverride(config, name, direction)) {
          return false;
        }

        auto order = barOrderNames(bars(config.config()));
        const auto currentIt = std::ranges::find(order, name);
        if (currentIt == order.end()) {
          return false;
        }

        if (direction < 0) {
          std::iter_swap(currentIt, std::prev(currentIt));
        } else {
          std::iter_swap(currentIt, std::next(currentIt));
        }
        draft.set({"bar", "order"}, std::move(order));
        return true;
      },
      nullptr
  );
}

bool renameBarOverride(ConfigService& config, std::string_view oldName, std::string_view newName) {
  return config.editOverrides(
      [&config, oldName = std::string(oldName), newName = std::string(newName)](OverrideDraft& draft) {
        if (oldName.empty() || newName.empty() || oldName == newName || !isOverrideOnlyBar(config, oldName)) {
          return false;
        }
        if (findBarConfig(config.config(), newName) != nullptr) {
          return false;
        }

        auto order = barOrderNames(bars(config.config()));
        if (const auto it = std::ranges::find(order, oldName); it != order.end()) {
          *it = newName;
        }
        draft.set({"bar", "order"}, std::move(order));
        // shell.panel_anchor_bar names a bar; follow the rename so panels keep opening.
        if (panelAnchorBar(config.config()) == oldName) {
          draft.set({"shell", "panel_anchor_bar"}, newName);
        }
        return draft.rename(barPath(oldName), barPath(newName));
      },
      nullptr
  );
}

bool deleteBarOverride(ConfigService& config, std::string_view name) {
  return config.editOverrides(
      [&config, name = std::string(name)](OverrideDraft& draft) {
        if (!canDeleteBarOverride(config, name)) {
          return false;
        }

        auto order = barOrderNames(bars(config.config()));
        std::erase(order, name);
        draft.set({"bar", "order"}, std::move(order));
        draft.erase(barPath(name));
        // shell.panel_anchor_bar names a bar; drop it with the bar so panels fall back to per-source resolution.
        if (panelAnchorBar(config.config()) == name) {
          draft.erase({"shell", "panel_anchor_bar"});
        }
        reconcileCapsuleGroupOverrides(draft);
        return true;
      },
      nullptr
  );
}

bool isOverrideOnlyMonitorOverride(const ConfigService& config, std::string_view barName, std::string_view match) {
  return !barName.empty() && !match.empty() && config.isOverrideOnlyTable(monitorPath(barName, match));
}

bool createMonitorOverride(ConfigService& config, std::string_view barName, std::string_view match) {
  return config.editOverrides(
      [&config, barName = std::string(barName), match = std::string(match)](OverrideDraft& draft) {
        if (barName.empty() || match.empty()) {
          return false;
        }
        const BarConfig* bar = findBarConfig(config.config(), barName);
        if (bar == nullptr
            || findBarMonitorOverride(*bar, match) != nullptr
            || draft.find(monitorPath(barName, match)) != nullptr) {
          return false;
        }
        draft.ensure(monitorPath(barName, match));
        return true;
      },
      nullptr
  );
}

bool renameMonitorOverride(
    ConfigService& config, std::string_view barName, std::string_view oldMatch, std::string_view newMatch
) {
  return config.editOverrides(
      [&config, barName = std::string(barName), oldMatch = std::string(oldMatch),
       newMatch = std::string(newMatch)](OverrideDraft& draft) {
        if (barName.empty()
            || oldMatch.empty()
            || newMatch.empty()
            || oldMatch == newMatch
            || !isOverrideOnlyMonitorOverride(config, barName, oldMatch)) {
          return false;
        }
        const BarConfig* bar = findBarConfig(config.config(), barName);
        if (bar == nullptr || findBarMonitorOverride(*bar, newMatch) != nullptr) {
          return false;
        }
        return draft.rename(monitorPath(barName, oldMatch), monitorPath(barName, newMatch));
      },
      nullptr
  );
}

bool deleteMonitorOverride(ConfigService& config, std::string_view barName, std::string_view match) {
  return config.editOverrides(
      [&config, barName = std::string(barName), match = std::string(match)](OverrideDraft& draft) {
        if (!isOverrideOnlyMonitorOverride(config, barName, match)) {
          return false;
        }
        draft.erase(monitorPath(barName, match));
        reconcileCapsuleGroupOverrides(draft);
        return true;
      },
      nullptr
  );
}

bool hasEffectiveBarLaneOverride(const ConfigService& config, const std::vector<std::string>& lanePath) {
  if (!isBarLanePath(lanePath)) {
    return false;
  }
  if (config.hasEffectiveOverride(lanePath)) {
    return true;
  }

  // The lane list itself matches the config file, but a group token in it can still carry the
  // change: moving a widget into a lane's capsule group only edits the scope's capsule_group array.
  const std::vector<std::string> groupPath = capsuleGroupPathForBarLanePath(lanePath);
  if (!config.hasOverride(groupPath)) {
    return false;
  }

  return config.cachedOverrideAnswer("lane:" + StringUtils::join(lanePath, "."), [&] {
    OverrideDraft without = config.draft();
    without.erase(lanePath);
    without.erase(groupPath);
    const auto baseline = without.read();
    return !baseline.has_value() || !barLaneContentEqual(config.config(), *baseline, lanePath);
  });
}

bool resetBarLaneOverride(ConfigService& config, const std::vector<std::string>& lanePath, bool* changed) {
  return config.editOverrides(
      [&config, lanePath](OverrideDraft& draft) {
        if (!isBarLanePath(lanePath)) {
          return false;
        }

        bool anyChanged = draft.erase(lanePath);

        // Restore the groups this lane holds. The scope's capsule_group array is shared with the other
        // lanes, so it is rewritten rather than cleared: only ids this lane references go back to their
        // config-file style, and GUI-created ones disappear with it.
        const std::vector<std::string> groupPath = capsuleGroupPathForBarLanePath(lanePath);
        if (draft.find(groupPath) != nullptr) {
          OverrideDraft withoutGroups = draft;
          withoutGroups.erase(groupPath);
          const auto baseline = withoutGroups.read();
          if (!baseline.has_value()) {
            return false;
          }
          const std::vector<BarCapsuleGroupStyle>* baseGroups = barLaneCapsuleGroups(*baseline, lanePath);
          // Current state comes from the live config: the draft already dropped the lane override, so
          // its lane no longer names the groups that exist only because of it.
          const std::vector<BarCapsuleGroupStyle>* currentGroups = barLaneCapsuleGroups(config.config(), lanePath);
          const std::vector<std::string>* baseLane = barLaneWidgets(*baseline, lanePath);
          const std::vector<std::string>* currentLane = barLaneWidgets(config.config(), lanePath);
          if (baseGroups != nullptr && currentGroups != nullptr && baseLane != nullptr && currentLane != nullptr) {
            std::set<std::string> owned;
            collectLaneGroupIds(*baseLane, owned);
            collectLaneGroupIds(*currentLane, owned);

            std::vector<BarCapsuleGroupStyle> restored;
            restored.reserve(currentGroups->size());
            for (const auto& group : *currentGroups) {
              if (!owned.contains(group.id)) {
                restored.push_back(group);
                continue;
              }
              const auto it = std::ranges::find(*baseGroups, group.id, &BarCapsuleGroupStyle::id);
              if (it != baseGroups->end()) {
                restored.push_back(*it);
              }
            }
            for (const auto& group : *baseGroups) {
              if (owned.contains(group.id) && !std::ranges::contains(restored, group.id, &BarCapsuleGroupStyle::id)) {
                restored.push_back(group);
              }
            }

            if (restored != *currentGroups) {
              draft.set(groupPath, overrideRows(restored));
              anyChanged = true;
            }
          }
        }

        if (anyChanged) {
          reconcileCapsuleGroupOverrides(draft);
        }
        return true;
      },
      changed
  );
}
