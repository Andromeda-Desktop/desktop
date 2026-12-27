#pragma once
#include "config/config_diag.h"
#include "config/effects.h"
#include "config/keybind_parse.h"
#include "config/rules.h"
#include "input/gesture_settings.h"
#include "input/input_settings.h"
#include "layout/layout_settings.h"
#include "output/output_settings.h"
#include "scene/animation_settings.h"
#include "scene/appearance_settings.h"
#include "workspace/workspace_settings.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace andromeda {

  struct ConfigReloadResult;

  // Which X11 windows are drawn at the display's physical resolution on a scaled output.
  enum class XwaylandResolution : uint8_t { Off, On, Games };

  // `[overview] style`; same order as ov::Style.
  enum class OverviewStyle : uint8_t {
    Spaces,
    TaskView,
    Strip,
    Deck,
  };

  // `[overview] titles`: when a window card shows its title capsule.
  enum class OverviewTitles : uint8_t {
    Hover,
    Always,
  };

  struct Config {
    ColorSettings colors;

    AppearanceSettings appearance;

    AnimationSettings animation;
    Effects effects;

    struct Overview {
      // How the overview arranges workspaces (overview/style.h): Spaces (thumbs on top, current workspace below),
      // TaskView (current workspace spread out, desktops along the bottom), Strip (a zoomed row per
      // workspace) or Deck (workspaces fanned along a horizontal perspective carousel).
      OverviewStyle style = OverviewStyle::Spaces;
      // Title capsule under each window card: always, or only on the hovered or selected card.
      OverviewTitles titles = OverviewTitles::Always;
      // Strip only: each workspace row's scale.
      double zoom = 0.62;
      // Touchpad travel and wheel accumulation in the overview, by the physical direction of the movement rather
      // than the output's workspace axis. Independent of an input device's own scroll_factor.
      double scrollFactorHorizontal = 1.0;
      double scrollFactorVertical = 1.0;
      // Blur the wallpaper behind the filmstrip while the overview is visible. Uses [appearance.blur] parameters;
      // inert when appearance blur is disabled.
      bool backgroundBlur = true;
      // Mirror the output's background- and bottom-layer surfaces inside every workspace preview instead of the flat
      // colors.overview.workspace_background fill. The real bottom layer is hidden while the overview is open, so a
      // surface there appears once per workspace rather than twice at two scales.
      bool workspaceWallpaper = true;
      bool operator==(const Overview&) const = default;
    } overview;

    HotCornersSettings hotCorners;

    GesturesSettings gestures;

    ScreenCornersSettings screenCorners;

    LayoutSettings layout;

    WorkspacesSettings workspaces;

    struct ScreenCast {
      // Allow target-changing actions immediately. By default, the first such
      // action during a share requires explicit confirmation.
      bool disableDynamicConfirmation = false;
      bool operator==(const ScreenCast&) const = default;
    } screenCast;

    struct General {
      std::vector<std::string> autostart;
      // Symbolic `Mod` in keybinds. Unset preserves the runtime default:
      // Super on DRM, Alt when running nested.
      std::optional<ModifierKey> modKey;
      // Start wlroots' Xwayland server (lazily) for X11 app support. Requires restart.
      bool xwayland = true;
      // Present outputs to X11 clients at their physical resolution, so they render at native size instead of being
      // upscaled on scaled outputs. Games: only from the first game or game launcher on, and only a game that covers its
      // output is drawn that way; every other X11 window keeps its size. Requires restart.
      XwaylandResolution xwaylandNativeResolution = XwaylandResolution::Games;
      // Run an XSETTINGS manager in Xwayland that announces the X screen scale and cursor theme. Requires restart.
      bool xwaylandXsettings = true;
      // Honor activation requests by focusing and revealing the target window.
      bool focusOnActivate = false;
      // Hang a modal dialog on its parent's frame, so it follows the parent and holds its input.
      bool attachModalDialogs = true;
      // Honor maximized state restored by a client while its window opens.
      bool honorRestoredMaximize = false;
      // Slow frames write a stall report with the main thread's stack and the GPU tasks' kernel stacks.
      bool developerDiagnostics = false;
      // Let app units with no mapped window freeze when hidden long on battery (docs/qos.md §3, T3).
      bool freezeBackgroundApps = false;
      // In power saver on battery, freeze every app hidden long (T3), not only windowless ones (docs/qos.md §3).
      bool freezeHiddenApps = true;
      // Hidden apps drop to lower CPU tiers (docs/qos.md §3); off keeps every app at the visible tier unless its own
      // qos rule or a system-health hold says otherwise.
      bool optimizeBackgroundApps = true;
      bool operator==(const General&) const = default;
    } general;

    DrmSettings drm;

    struct Environment {
      // Ordered NAME=value pairs exported to the compositor and the native session's systemd user manager.
      std::vector<std::pair<std::string, std::string>> variables;
      bool operator==(const Environment&) const = default;
    } environment;

    struct Events {
      std::string lidClose;
      std::string lidOpen;
      bool operator==(const Events&) const = default;
    } events;

    InputSettings input;

    std::vector<Keybind> keybinds;
    // A [global_shortcuts] chord; `useMod` resolves to general.modKey when matched, as in keybinds.
    struct GlobalShortcutChord {
      uint32_t modifiers = 0;
      bool useMod = false;
      uint32_t keysym = 0;
      bool operator==(const GlobalShortcutChord&) const = default;
    };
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
