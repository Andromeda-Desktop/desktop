#pragma once

#include "config/feature_settings.h"
#include "config/widget_setting_value.h"
#include "widgets/setting_spec.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class ConfigService;

namespace scripting {
  class PluginRegistry;
}

struct DesktopWidgetsGridState {
  bool visible = true;
  std::int32_t cellSize = 16;
  std::int32_t majorInterval = 4;

  bool operator==(const DesktopWidgetsGridState&) const = default;
};

struct DesktopWidgetState {
  std::string id;
  std::string type = "clock";
  std::string outputName;
  float cx = 0.0F;
  float cy = 0.0F;
  // Logical output size the position was last stored against. Zero denotes a
  // legacy position whose reference size has not been recorded yet.
  float placementWidth = 0.0F;
  float placementHeight = 0.0F;
  // Box size of the widget's grid tile, in logical px. 0 means "unsized": the tile
  // auto-fits the content's natural size. Resizing in the editor sets explicit values.
  float boxWidth = 0.0F;
  float boxHeight = 0.0F;
  float rotationRad = 0.0F;
  bool flipX = false;
  bool flipY = false;
  bool enabled = true;
  std::unordered_map<std::string, WidgetSettingValue> settings;

  bool operator==(const DesktopWidgetState&) const = default;
};

struct DesktopWidgetsConfig {
  bool enabled = true;
  std::int32_t schemaVersion = 2;
  DesktopWidgetsGridState grid;
  std::vector<DesktopWidgetState> widgets;

  bool operator==(const DesktopWidgetsConfig&) const = default;
};

struct LockscreenWidgetsConfig {
  bool enabled = false;
  std::int32_t schemaVersion = 2;
  DesktopWidgetsGridState grid;
  std::vector<DesktopWidgetState> widgets;

  bool operator==(const LockscreenWidgetsConfig&) const = default;
};

// What [desktop_widgets] and [lockscreen_widgets] share: widgets placed by hand on a screen. The owner of a section says
// which types it has and what each takes.
namespace widgets {

  struct PlacedKind {
    std::string_view section; // the root table
    std::string_view name;    // of its widgets, in a warning
    bool (*isBuiltInType)(std::string_view type);
    // What a widget of `type` takes; a null registry: the live one.
    andromeda::config::schema::WidgetSettingSchema (*schemaOf)(
        std::string_view type, scripting::PluginRegistry* registry
    );
    bool knowsWidgetPaths; // `config` takes a path into one placed widget for a setting
  };

  [[nodiscard]] const andromeda::config::schema::Schema<DesktopWidgetsConfig>& desktopWidgetsSchema();
  [[nodiscard]] const andromeda::config::schema::Schema<LockscreenWidgetsConfig>& lockscreenWidgetsSchema();

  // Write the state to overrides.toml and reload. They leave no step in the undo history: the widget editor has its
  // own, and the shell seeds the layout itself.
  bool setDesktopWidgetsState(ConfigService& config, const DesktopWidgetsConfig& state);
  // Keeps only what the config files and the built-in values do not give without it.
  bool setLockscreenWidgetsState(ConfigService& config, const LockscreenWidgetsConfig& state);

  void validatePlacedWidgets(
      const toml::table& root, const PlacedKind& kind, andromeda::config::schema::Diagnostics& diag,
      andromeda::config::ValidationScope& scope
  );

  // False when `ownerPath` names no widget of the section.
  bool restorePlacedWidget(
      std::vector<DesktopWidgetState>& candidate, const std::vector<DesktopWidgetState>& active,
      const PlacedKind& kind, std::string_view ownerPath
  );

  namespace detail {
    void readPlacedWidgets(
        const toml::table& section, const PlacedKind& kind, bool& enabled, std::int32_t& schemaVersion,
        DesktopWidgetsGridState& grid, std::vector<DesktopWidgetState>& widgets
    );
    // Compares numbers by value: 1 and 1.0 are the same setting.
    [[nodiscard]] bool
    samePlacedWidgets(const std::vector<DesktopWidgetState>& a, const std::vector<DesktopWidgetState>& b);
    [[nodiscard]] toml::table writePlacedSection(
        bool enabled, std::int32_t schemaVersion, const DesktopWidgetsGridState& grid,
        const std::vector<DesktopWidgetState>& widgets
    );
    [[nodiscard]] bool knowsPlacedPath(const std::vector<std::string>& path, bool knowsWidgetPaths);
    void listPlacedPaths(std::string_view section, std::vector<std::string>& paths);
  } // namespace detail

  // The feature of one section. `kind` is a static; `settingsSchema` describes the section's plain keys.
  template <typename Section>
  andromeda::config::FeatureSettings declarePlacedSection(
      const PlacedKind& kind, std::string_view after,
      const andromeda::config::schema::Schema<Section>& (*settingsSchema)(),
      bool (*restore)(Config& candidate, const Config& active, std::string_view ownerPath)
  ) {
    namespace schema = andromeda::config::schema;
    const PlacedKind* placed = &kind;
    schema::SectionSpec row{
        .name = kind.section,
        .read =
            [placed](const toml::table& tbl, Config& out, schema::Diagnostics& /*diag*/) {
              Section& section = out.features.template get<Section>();
              detail::readPlacedWidgets(
                  tbl, *placed, section.enabled, section.schemaVersion, section.grid, section.widgets
              );
            },
        .write =
            [](const Config& in) {
              const Section& section = in.features.template get<Section>();
              return detail::writePlacedSection(section.enabled, section.schemaVersion, section.grid, section.widgets);
            },
        // `validate` gives all of the section's warnings.
        .collectUnknown = [](const toml::table&, std::vector<std::string>&) {},
        .listPaths =
            [placed, settingsSchema](std::vector<std::string>& paths) {
              schema::listSettingPaths(settingsSchema(), placed->section, paths);
              detail::listPlacedPaths(placed->section, paths);
            },
        .checkAgainstDefaults = [](const toml::table&, schema::Diagnostics&) {},
        .sectionEqual = {},
        .allowUnknownPaths = {},
        .knowsPath =
            [placed, settingsSchema](const std::vector<std::string>& path) {
              if (detail::knowsPlacedPath(path, placed->knowsWidgetPaths)) {
                return true;
              }
              if (path.size() < 2) {
                return false;
              }
              std::vector<std::string> unknown;
              schema::collectUnknownKeys(schema::nestedFromPath(path, 1), settingsSchema(), placed->section, unknown);
              return unknown.empty();
            },
    };
    andromeda::config::FeatureSettings declared = andromeda::config::declareRootSection<Section>(
        after, std::move(row), +[](const Section& a, const Section& b) {
          return a.enabled == b.enabled
              && a.schemaVersion == b.schemaVersion
              && a.grid == b.grid
              && detail::samePlacedWidgets(a.widgets, b.widgets);
        }
    );
    declared.validate =
        [placed](const toml::table& root, schema::Diagnostics& diag, andromeda::config::ValidationScope& scope) {
          validatePlacedWidgets(root, *placed, diag, scope);
        };
    declared.restore = restore;
    return declared;
  }

} // namespace widgets
