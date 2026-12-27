#pragma once
#include "config/config_diag.h"
#include "config/effects.h"
#include "config/keybind_parse.h"
#include "config/value_parse.h"
#include "config/window_position.h"
#include "core/animation.h"
#include "design_tokens.h"
#include "input/gesture_settings.h"
#include "input/input_settings.h"
#include "input/key_assist.h"
#include "layout/layout.h"
#include "layout/layout_settings.h"
#include "output/output_settings.h"
#include "qos/policy.h"
#include "scene/animation_settings.h"
#include "scene/appearance_settings.h"
#include "scene/ssd_frame_geometry.h"
#include "workspace/workspace_axis.h"
#include "workspace/workspace_settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace andromeda {

  struct ConfigReloadResult;

  // Which X11 windows are drawn at the display's physical resolution on a scaled output.
  enum class XwaylandResolution : uint8_t { Off, On, Games };

  enum class ContentType {
    None,
    Photo,
    Video,
    Game,
  };

  [[nodiscard]] inline constexpr std::string_view contentTypeName(ContentType type) {
    switch (type) {
    case ContentType::None:
      return "none";
    case ContentType::Photo:
      return "photo";
    case ContentType::Video:
      return "video";
    case ContentType::Game:
      return "game";
    }
    return "none";
  }

  // Window state the `match.is_*` selectors test. Every field is a live
  // property, so a change to any of them re-selects a window's rules.
  struct WindowRuleState {
    bool focused = false;
    bool floating = false;
    bool maximizedToEdges = false;
    bool pinned = false;
    bool scratchpad = false;
    bool alone = false;
    // Stricter than alone: floating windows are included.
    bool onlyWindow = false;
    // The client named a parent window for it.
    bool dialog = false;
    // A live image-copy session reads this window's capture source: a window screencast or screenshot.
    bool castTarget = false;
    // The layout of the window's workspace; none while it has no workspace.
    std::optional<LayoutMode> layout = std::nullopt;

    [[nodiscard]] bool operator==(const WindowRuleState& other) const = default;
  };

  // The alternatives of one selector, written as a single string or as an array of them; a value matches when any one
  // of them matches it. The regexes are derived, so equality is decided by the patterns alone.
  struct RegexPatterns {
    std::vector<std::string> patterns;
    std::vector<std::regex> regexes;

    // Throws `std::regex_error` on a pattern that does not compile, for the caller to report.
    RegexPatterns& add(std::string pattern) {
      regexes.emplace_back(pattern);
      patterns.push_back(std::move(pattern));
      return *this;
    }
    // A list with no pattern, or only an empty one, places no constraint.
    [[nodiscard]] bool constrains() const {
      return std::ranges::any_of(patterns, [](const std::string& pattern) { return !pattern.empty(); });
    }
    [[nodiscard]] bool operator==(const RegexPatterns& other) const { return patterns == other.patterns; }
  };

  struct WindowRule {
    // Where the rule stands; not compared, so a moved line is not a changed rule.
    std::string file;
    int line = 0;

    RegexPatterns appIdPatterns;
    RegexPatterns titlePatterns;
    RegexPatterns xdgTagPatterns;
    std::optional<ContentType> matchContentType;
    std::vector<LayoutMode> matchLayouts;
    std::optional<bool> matchFocused;
    std::optional<bool> matchFloating;
    std::optional<bool> matchMaximizedToEdges;
    std::optional<bool> matchPinned;
    std::optional<bool> matchScratchpad;
    std::optional<bool> matchAlone;
    std::optional<bool> matchOnlyWindow;
    std::optional<bool> matchDialog;
    std::optional<bool> matchCastTarget;
    std::optional<bool> matchAtStartup;
    std::optional<std::string> defaultOutput;
    std::optional<bool> defaultFloating;
    std::optional<int> defaultFloatingWidthPx;
    std::optional<int> defaultFloatingHeightPx;
    std::optional<double> defaultFloatingWidth;
    std::optional<double> defaultFloatingHeight;
    std::optional<WindowPosition> defaultPosition;
    std::optional<int> defaultScrollingExtentPx;
    std::optional<double> defaultScrollingExtent;
    std::optional<WorkspaceReference> defaultWorkspace;
    std::optional<std::string> defaultScratchpad;
    std::optional<std::string> defaultScrollingColumn;
    std::optional<int> defaultScrollingColumnOrder;
    std::optional<ColumnDisplay> defaultColumnDisplay;
    std::optional<bool> defaultFullscreen;
    std::optional<bool> defaultMaximizeToEdges;
    std::optional<bool> defaultMaximize;
    std::optional<bool> defaultFocused;
    std::optional<bool> defaultPinned;
    std::optional<bool> focusOnActivate;
    // Lets a modal dialog hang on its parent's frame (true, the default) or opens it as an ordinary window (false).
    std::optional<bool> attachToParent;
    std::optional<bool> confinePointer;
    // Multiplies touchpad scrolling sent to matching windows, on top of `[input.touchpad] scroll_factor`.
    std::optional<double> touchpadScrollFactor;
    // Whether matching windows may activate client-requested keyboard shortcut inhibition (true by default).
    std::optional<bool> allowShortcutsInhibit;
    // Keep a hidden window unsuspended and pace its frame callbacks at its output's refresh rate, for clients whose
    // non-rendering work stalls without them.
    std::optional<bool> backgroundRender;
    // App quality of service while hidden (docs/qos.md §2).
    std::optional<qos::Rule> qos;
    std::optional<VrrMode> vrr;
    // Overrides the client's tearing-control hint. Omitted follows the hint,
    // true forces async preference, and false vetoes it.
    std::optional<bool> allowTearing;
    // Whether the window is a game. Omitted lets the compositor decide (view/game_identity.h).
    std::optional<bool> game;
    // Frames a second the window may draw at most. 0: no limit.
    std::optional<double> frameLimit;
    std::optional<HdrMode> hdr;
    std::optional<double> opacity; // 0.0-1.0
    // Blend the window everywhere and cull nothing below it, for a client that declares translucent pixels opaque.
    std::optional<bool> ignoreOpaqueRegion;
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<double> blurIgnoreAlpha;
    std::optional<bool> blurOptimized;
    std::optional<TitleBarMode> titleBar;
    // Overrides [appearance.title_bar] buttons, read from the title outward.
    std::optional<std::vector<TitleBarButton>> titleBarButtons;
    // Overrides [colors.border] for windows this rule matches.
    std::optional<std::array<float, 4>> borderColorFocused;
    std::optional<std::array<float, 4>> borderColorUnfocused;
    std::optional<std::array<float, 4>> borderColorOuter;
    // Override [appearance] border_width, outer_border_width, corner_radius, and shadow.enabled for windows this rule
    // matches.
    std::optional<int> borderWidth;
    std::optional<int> outerBorderWidth;
    std::optional<int> cornerRadius;
    std::optional<bool> shadow;
    // Override [effects] border and window for windows this rule matches; "off" disables the default.
    std::optional<std::string> borderEffect;
    std::optional<std::string> windowEffect;

    // See RegexPatterns: the regexes are derived from the patterns, so equality compares the patterns alone.
    [[nodiscard]] bool operator==(const WindowRule& other) const {
      return appIdPatterns == other.appIdPatterns
          && titlePatterns == other.titlePatterns
          && xdgTagPatterns == other.xdgTagPatterns
          && matchContentType == other.matchContentType
          && matchLayouts == other.matchLayouts
          && matchFocused == other.matchFocused
          && matchFloating == other.matchFloating
          && matchMaximizedToEdges == other.matchMaximizedToEdges
          && matchPinned == other.matchPinned
          && matchScratchpad == other.matchScratchpad
          && matchAlone == other.matchAlone
          && matchOnlyWindow == other.matchOnlyWindow
          && matchDialog == other.matchDialog
          && matchCastTarget == other.matchCastTarget
          && matchAtStartup == other.matchAtStartup
          && defaultOutput == other.defaultOutput
          && defaultFloating == other.defaultFloating
          && defaultFloatingWidthPx == other.defaultFloatingWidthPx
          && defaultFloatingHeightPx == other.defaultFloatingHeightPx
          && defaultFloatingWidth == other.defaultFloatingWidth
          && defaultFloatingHeight == other.defaultFloatingHeight
          && defaultPosition == other.defaultPosition
          && defaultScrollingExtentPx == other.defaultScrollingExtentPx
          && defaultScrollingExtent == other.defaultScrollingExtent
          && defaultWorkspace == other.defaultWorkspace
          && defaultScratchpad == other.defaultScratchpad
          && defaultScrollingColumn == other.defaultScrollingColumn
          && defaultScrollingColumnOrder == other.defaultScrollingColumnOrder
          && defaultColumnDisplay == other.defaultColumnDisplay
          && defaultFullscreen == other.defaultFullscreen
          && defaultMaximizeToEdges == other.defaultMaximizeToEdges
          && defaultMaximize == other.defaultMaximize
          && defaultFocused == other.defaultFocused
          && defaultPinned == other.defaultPinned
          && focusOnActivate == other.focusOnActivate
          && attachToParent == other.attachToParent
          && confinePointer == other.confinePointer
          && touchpadScrollFactor == other.touchpadScrollFactor
          && allowShortcutsInhibit == other.allowShortcutsInhibit
          && backgroundRender == other.backgroundRender
          && qos == other.qos
          && vrr == other.vrr
          && allowTearing == other.allowTearing
          && game == other.game
          && frameLimit == other.frameLimit
          && hdr == other.hdr
          && opacity == other.opacity
          && ignoreOpaqueRegion == other.ignoreOpaqueRegion
          && blur == other.blur
          && blurPopups == other.blurPopups
          && blurIgnoreAlpha == other.blurIgnoreAlpha
          && blurOptimized == other.blurOptimized
          && titleBar == other.titleBar
          && titleBarButtons == other.titleBarButtons
          && borderColorFocused == other.borderColorFocused
          && borderColorUnfocused == other.borderColorUnfocused
          && borderColorOuter == other.borderColorOuter
          && borderWidth == other.borderWidth
          && outerBorderWidth == other.outerBorderWidth
          && cornerRadius == other.cornerRadius
          && shadow == other.shadow
          && borderEffect == other.borderEffect
          && windowEffect == other.windowEffect;
    }
  };

  // Resolved result: merge of all matching rules (last writer wins per field).
  struct ResolvedWindowRule {
    std::optional<std::string> defaultOutput;
    std::optional<bool> defaultFloating;
    std::optional<int> defaultFloatingWidthPx;
    std::optional<int> defaultFloatingHeightPx;
    std::optional<double> defaultFloatingWidth;
    std::optional<double> defaultFloatingHeight;
    std::optional<WindowPosition> defaultPosition;
    std::optional<int> defaultScrollingExtentPx;
    std::optional<double> defaultScrollingExtent;
    std::optional<WorkspaceReference> defaultWorkspace;
    std::optional<std::string> defaultScratchpad;
    std::optional<std::string> defaultScrollingColumn;
    std::optional<int> defaultScrollingColumnOrder;
    std::optional<ColumnDisplay> defaultColumnDisplay;
    std::optional<bool> defaultFullscreen;
    std::optional<bool> defaultMaximizeToEdges;
    std::optional<bool> defaultMaximize;
    std::optional<bool> defaultFocused;
    std::optional<bool> defaultPinned;
    std::optional<bool> focusOnActivate;
    std::optional<bool> attachToParent;
    std::optional<bool> confinePointer;
    // Multiplies touchpad scrolling sent to matching windows, on top of `[input.touchpad] scroll_factor`.
    std::optional<double> touchpadScrollFactor;
    std::optional<bool> allowShortcutsInhibit;
    std::optional<bool> backgroundRender;
    std::optional<qos::Rule> qos;
    std::optional<VrrMode> vrr;
    std::optional<bool> allowTearing;
    std::optional<bool> game;
    std::optional<double> frameLimit;
    std::optional<HdrMode> hdr;
    std::optional<double> opacity;
    std::optional<bool> ignoreOpaqueRegion;
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<double> blurIgnoreAlpha;
    std::optional<bool> blurOptimized;
    std::optional<TitleBarMode> titleBar;
    std::optional<std::vector<TitleBarButton>> titleBarButtons;
    std::optional<std::array<float, 4>> borderColorFocused;
    std::optional<std::array<float, 4>> borderColorUnfocused;
    std::optional<std::array<float, 4>> borderColorOuter;
    std::optional<int> borderWidth;
    std::optional<int> outerBorderWidth;
    std::optional<int> cornerRadius;
    std::optional<bool> shadow;
    std::optional<std::string> borderEffect;
    std::optional<std::string> windowEffect;
    bool operator==(const ResolvedWindowRule&) const = default;
  };

  // The layer-shell layers a `[[layer_rule]]` can select with `match.layer`.
  enum class LayerShellLayer {
    Background,
    Bottom,
    Top,
    Overlay,
  };

  struct LayerRule {
    RegexPatterns namespacePatterns;
    std::optional<LayerShellLayer> matchLayer;
    std::optional<bool> matchAtStartup;
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<double> ignoreAlpha;
    std::optional<bool> optimized;

    // See WindowRule: the regexes are derived from the patterns.
    [[nodiscard]] bool operator==(const LayerRule& other) const {
      return namespacePatterns == other.namespacePatterns
          && matchLayer == other.matchLayer
          && matchAtStartup == other.matchAtStartup
          && blur == other.blur
          && blurPopups == other.blurPopups
          && ignoreAlpha == other.ignoreAlpha
          && optimized == other.optimized;
    }
  };

  struct ResolvedLayerRule {
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<double> ignoreAlpha;
    std::optional<bool> optimized;
    bool operator==(const ResolvedLayerRule&) const = default;
  };

  // Grants extra globals to security-context clients whose metadata matches.
  // Additive only: the base allowed set cannot be narrowed from configuration.
  struct SecurityContextRule {
    RegexPatterns sandboxEnginePatterns;
    RegexPatterns appIdPatterns;
    std::vector<std::string> allowGlobals;

    // See WindowRule: the regexes are derived from the patterns.
    [[nodiscard]] bool operator==(const SecurityContextRule& other) const {
      return sandboxEnginePatterns == other.sandboxEnginePatterns
          && appIdPatterns == other.appIdPatterns
          && allowGlobals == other.allowGlobals;
    }
  };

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
