#pragma once
#include "config/rules.h"
#include "layout/layout_settings.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "settings/config_diag.h"
#include "settings/effects.h"
#include "settings/gesture_settings.h"
#include "settings/input_settings.h"
#include "settings/keybind_parse.h"
#include "settings/output_settings.h"
#include "settings/overview_settings.h"
#include "settings/session_settings.h"
#include "settings/workspace_settings.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace andromeda {

  struct ConfigReloadResult;

  struct Config {
    ColorSettings colors;

    AppearanceSettings appearance;

    AnimationSettings animation;
    Effects effects;

    OverviewSettings overview;

    HotCornersSettings hotCorners;

    GesturesSettings gestures;

    ScreenCornersSettings screenCorners;

    LayoutSettings layout;

    WorkspacesSettings workspaces;

    ScreenCastSettings screenCast;

    GeneralSettings general;

    DrmSettings drm;

    EnvironmentSettings environment;

    EventSettings events;

    InputSettings input;

    std::vector<Keybind> keybinds;
    // By app id, then shortcut id; nullopt disables the shortcut.
    std::map<std::string, std::map<std::string, std::optional<GlobalShortcutChord>>> globalShortcuts;
    std::vector<OutputRule> outputs;
    std::vector<WindowRule> windowRules;
    std::vector<LayerRule> layerRules;
    std::vector<SecurityContextRule> securityContextRules;
    std::vector<ScratchpadConfig> scratchpads;   // [[scratchpad]] definitions
    std::vector<WorkspaceConfig> workspaceRules; // [[workspace]] declarations and layout rules

    // True when any surface may sample the cached background blur, so every
    // output has to keep its optimized blur node alive.
    [[nodiscard]] bool optimizedBlurNeeded() const {
      if (appearance.blur.optimized) {
        return true;
      }
      for (const WindowRule& rule : windowRules) {
        if (rule.blurOptimized.value_or(false)) {
          return true;
        }
      }
      for (const LayerRule& rule : layerRules) {
        if (rule.optimized.value_or(false)) {
          return true;
        }
      }
      return false;
    }

    bool operator==(const Config&) const = default;
  };

  [[nodiscard]] const Config& config();
  void loadConfig(const char* explicitPath);
  [[nodiscard]] ConfigReloadResult replaceConfig(const std::filesystem::path& explicitPath, std::string& errors);
  [[nodiscard]] ConfigReloadResult reloadConfig();
  // What the config watcher calls: no reload when the watched files are the ones the last reload read.
  [[nodiscard]] std::optional<ConfigReloadResult> reloadConfigIfChanged();
  [[nodiscard]] const std::vector<std::filesystem::path>& configWatchPaths();
  // displays.toml beside the root config, where display changes are saved; nullopt when the root does not include it,
  // so a saved change would be lost at the next login.
  [[nodiscard]] std::optional<std::filesystem::path> includedDisplaysFile();
  [[nodiscard]] const std::vector<ConfigDiagnostic>& configDiagnostics();
  [[nodiscard]] const std::filesystem::path& configRootPath();
  // An [output.<name>] table of the root config file itself (includes left out) and the keys it sets.
  struct RootOutputTable {
    std::string name;
    std::vector<std::string> keys;
    bool operator==(const RootOutputTable&) const = default;
  };
  // Read once per successful load; empty for a damaged or missing file.
  [[nodiscard]] const std::vector<RootOutputTable>& configRootOutputTables();
  [[nodiscard]] bool configHasMissingIncludes();
  // Applies the live appearance keys to the settings they govern: appearance.accent replaces colors.accent_primary;
  // reduce_transparency turns blur off; increase_contrast draws borders at least 2 px wide;
  // reduce_motion turns window open and close into fades, the workspace switch and the overview into crossfades, and
  // drops the window move and resize and scratchpad animations, the drag physics and the event effect shaders; fades,
  // such as layer fades, stay.
  void applyLiveAppearance(Config& config);

} // namespace andromeda
