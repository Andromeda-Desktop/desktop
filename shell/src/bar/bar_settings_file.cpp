#include "bar/bar_overrides.h"
#include "bar/bar_settings_schema.h"
#include "config/config_migrations.h"
#include "config/schema/engine.h"
#include "core/log.h"

#include <algorithm>
#include <any>
#include <cstddef>
#include <exception>
#include <utility>

using namespace andromeda::config::schema;

// [bar] in the files: named tables, one per bar, with their order in the array `order` beside them.
namespace {
  constexpr Logger kLog("config");

  // Reads `table` over `target`; a value the schema refuses leaves `target` as it was.
  template <typename T>
  void readBarTable(
      const toml::table& table, T& target, const Schema<T>& schema, std::string_view path, Diagnostics& diag
  ) {
    T candidate = target;
    try {
      readInto(table, candidate, schema, path, diag);
      target = std::move(candidate);
    } catch (const std::exception& e) {
      diag.error(std::string(path), e.what());
      kLog.warn("{}: {}", path, e.what());
    }
  }

  void readBars(const toml::table& barTblMap, Config& config, Diagnostics& diag) {
    std::vector<BarConfig> parsedBars;
    for (const auto& [barName, barNode] : barTblMap) {
      const auto* barTbl = barNode.as_table();
      if (barTbl == nullptr) {
        continue;
      }

      BarConfig bar;
      bar.name = std::string(barName.str());
      // position is read explicitly (the base bar always emits it; monitor
      // overrides emit it conditionally), the rest via the shared schema.
      if (auto v = (*barTbl)["position"].value<std::string>()) {
        bar.position = *v;
      }
      readBarTable(*barTbl, bar, barFieldsSchema(), "bar." + bar.name, diag);

      // Parse [bar.<name>.monitor.*] overrides — insertion order preserved by toml++.
      if (const auto* monTblMap = (*barTbl)["monitor"].as_table()) {
        for (const auto& [monName, monNode] : *monTblMap) {
          const auto* monTbl = monNode.as_table();
          if (monTbl == nullptr) {
            continue;
          }
          BarMonitorOverride ovr;
          ovr.match = std::string(monName.str()); // key is the match unless an explicit `match` overrides it
          readBarTable(
              *monTbl, ovr, barMonitorOverrideSchema(), "bar." + bar.name + ".monitor." + std::string(monName.str()),
              diag
          );
          bar.monitorOverrides.push_back(std::move(ovr));
        }
      }

      parsedBars.push_back(std::move(bar));
    }

    std::vector<std::string> order;
    if (const auto* orderNode = barTblMap["order"].as_array()) {
      for (const auto& item : *orderNode) {
        if (const auto* name = item.as_string()) {
          order.push_back(name->get());
        }
      }
    }

    std::vector<BarConfig> ordered;
    std::vector<bool> used(parsedBars.size(), false);
    for (const auto& orderedName : order) {
      for (std::size_t i = 0; i < parsedBars.size(); ++i) {
        if (!used[i] && parsedBars[i].name == orderedName) {
          used[i] = true;
          ordered.push_back(std::move(parsedBars[i]));
          break;
        }
      }
    }

    for (std::size_t i = 0; i < parsedBars.size(); ++i) {
      if (!used[i]) {
        ordered.push_back(std::move(parsedBars[i]));
      }
    }
    config.features.get<BarSettings>().bars = std::move(ordered);
  }

  // Base bar always emits position; the concrete fields come from the schema.
  // Each monitor override is resolved against the base and flattened through the
  // same schema, with match + (optional) position written explicitly — the
  // override's own optional fields are never serialized directly.
  toml::table barTable(const BarConfig& bar) {
    toml::table table = writeTable(bar, barFieldsSchema());
    table.insert_or_assign("position", bar.position);

    if (!bar.monitorOverrides.empty()) {
      toml::table monitors;
      for (const auto& ovr : bar.monitorOverrides) {
        if (ovr.match.empty()) {
          continue;
        }
        toml::table monitor = writeTable(resolveBarMonitorOverride(bar, ovr), barFieldsSchema());
        monitor.insert_or_assign("match", ovr.match);
        if (ovr.position) {
          monitor.insert_or_assign("position", *ovr.position);
        }
        monitors.insert_or_assign(ovr.match, std::move(monitor));
      }
      table.insert_or_assign("monitor", std::move(monitors));
    }
    return table;
  }

  toml::table writeBars(const Config& config) {
    toml::table root;
    toml::array order;
    for (const auto& bar : bars(config)) {
      if (bar.name.empty()) {
        continue;
      }
      order.push_back(bar.name);
      root.insert_or_assign(bar.name, barTable(bar));
    }
    root.insert_or_assign("order", std::move(order));
    return root;
  }

  void listBarPaths(std::vector<std::string>& paths) {
    paths.insert(paths.end(), {"bar.order", "bar.<name>.position"});
    listSettingPaths(barFieldsSchema(), "bar.<name>", paths);
    listSettingPaths(barMonitorOverrideSchema(), "bar.<name>.monitor.<match>", paths);
  }

  // {"bar"} / {"bar",name} / {"bar",name,"monitor"[,match]} are container
  // levels; deeper keys validate against the bar field schemas.
  bool isKnownBarPath(const std::vector<std::string>& path) {
    if (path.size() <= 2) {
      return true;
    }
    if (path[2] == "monitor") {
      if (path.size() <= 4) {
        return true;
      }
      std::vector<std::string> unknown;
      collectUnknownKeys(nestedFromPath(path, 4), barMonitorOverrideSchema(), "bar", unknown);
      return unknown.empty();
    }
    if (path.size() == 3 && (path[2] == "position" || path[2] == "name")) {
      return true; // emitted/keyed outside barFieldsSchema
    }
    std::vector<std::string> unknown;
    collectUnknownKeys(nestedFromPath(path, 2), barFieldsSchema(), "bar", unknown);
    return unknown.empty();
  }

  void validateBars(const toml::table& root, Diagnostics& diag, andromeda::config::ValidationScope&) {
    const auto* barRoot = root["bar"].as_table();
    if (barRoot == nullptr) {
      return;
    }
    for (const auto& [name, node] : *barRoot) {
      if (name.str() == std::string_view("order")) {
        if (const auto* arr = node.as_array()) {
          (void)readStringArray(*arr, "bar.order", diag);
        } else {
          warnWrongType(diag, "bar.order", node, "an array of strings");
        }
        continue;
      }
      const auto* barTbl = node.as_table();
      if (barTbl == nullptr) {
        warnWrongType(diag, "bar." + std::string(name.str()), node, "a table");
        continue;
      }
      const std::string base = "bar." + std::string(name.str());
      if (const toml::node* position = barTbl->get("position"); position != nullptr && !position->is_string()) {
        warnWrongType(diag, base + ".position", *position, "a string");
      }
      std::vector<std::string> unknown;
      collectUnknownKeys(*barTbl, barFieldsSchema(), base, unknown);
      for (const auto& path : unknown) {
        // position + the monitor override map are handled outside barFieldsSchema.
        if (path == base + ".position"
            || path == base + ".monitor"
            || andromeda::config::isRetiredConfigPath(path)) {
          continue;
        }
        diag.warn(path, "unknown setting");
      }
      BarConfig tmpBar{};
      try {
        readInto(*barTbl, tmpBar, barFieldsSchema(), base, diag);
      } catch (const std::exception& e) {
        diag.error(base, e.what());
      }
      if (const auto* monitors = (*barTbl)["monitor"].as_table()) {
        for (const auto& [match, monNode] : *monitors) {
          const auto* monTbl = monNode.as_table();
          if (monTbl == nullptr) {
            continue;
          }
          const std::string monBase = base + ".monitor." + std::string(match.str());
          std::vector<std::string> monUnknown;
          collectUnknownKeys(*monTbl, barMonitorOverrideSchema(), monBase, monUnknown);
          for (const auto& path : monUnknown) {
            if (!andromeda::config::isRetiredConfigPath(path)) {
              diag.warn(path, "unknown setting");
            }
          }
          BarMonitorOverride tmpOvr{};
          try {
            readInto(*monTbl, tmpOvr, barMonitorOverrideSchema(), monBase, diag);
          } catch (const std::exception& e) {
            diag.error(monBase, e.what());
          }
        }
      }
    }
  }

  // Compares two bars ignoring their monitor-override lists (those are resolved + compared separately by
  // barConfigEqual). BarConfig's defaulted operator== covers every field, so new bar fields participate
  // automatically; no list to keep in sync here.
  bool barBaseConfigEqual(const BarConfig& a, const BarConfig& b) {
    BarConfig aa = a;
    BarConfig bb = b;
    aa.monitorOverrides.clear();
    bb.monitorOverrides.clear();
    return aa == bb;
  }

  // Monitor overrides are resolved and clamped before they are compared.
  bool barConfigEqual(const BarConfig& a, const BarConfig& b) {
    return barBaseConfigEqual(a, b)
        && std::ranges::equal(
               a.monitorOverrides, b.monitorOverrides,
               [&a](const BarMonitorOverride& lhs, const BarMonitorOverride& rhs) {
                 return lhs.match == rhs.match
                     && barBaseConfigEqual(resolveBarMonitorOverride(a, lhs), resolveBarMonitorOverride(a, rhs));
               }
        );
  }

  bool barSettingsEqual(const BarSettings& a, const BarSettings& b) {
    return std::ranges::equal(a.bars, b.bars, barConfigEqual);
  }

  // No [bar.*] in effect still shows one bar.
  void seedBar(std::any& settings, const toml::table& /*root*/, Diagnostics& /*diag*/) {
    auto& shown = std::any_cast<BarSettings>(&settings)->bars;
    if (shown.empty()) {
      shown.emplace_back();
    }
  }
} // namespace

const andromeda::config::FeatureSettings& barFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = [] {
    SectionSpec row{
        .name = "bar",
        .read = readBars,
        .write = writeBars,
        // Its warnings keep their own place, after the store's cross-section checks: `validate` gives them all.
        .collectUnknown = [](const toml::table&, std::vector<std::string>&) {},
        .listPaths = listBarPaths,
        .checkAgainstDefaults = [](const toml::table&, Diagnostics&) {},
        .sectionEqual = {},
        .allowUnknownPaths = {},
        .knowsPath = isKnownBarPath,
    };
    andromeda::config::FeatureSettings declared = andromeda::config::declareRootSection<BarSettings>(
        andromeda::config::RootPlace::BeforeStore, std::move(row), barSettingsEqual
    );
    declared.resolve = seedBar;
    declared.validate = validateBars;
    declared.overrides = barOverrideHooks();
    return declared;
  }();
  return feature;
}
