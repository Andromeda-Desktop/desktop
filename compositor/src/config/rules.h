#pragma once

#include "layout/layout_mode.h"
#include "layout/tab_state.h"
#include "qos/policy.h"
#include "settings/appearance_settings.h"
#include "settings/keybind_parse.h"
#include "settings/layer_rule.h"
#include "settings/output_settings.h"
#include "settings/ssd_frame_geometry.h"
#include "settings/window_position.h"
#include "settings/window_rule.h"

#include <algorithm>
#include <array>
#include <optional>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace andromeda {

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
    // Omitted: the window tears when its output allows it and the client asks. True tears on any output, false never.
    std::optional<bool> allowTearing;
    // Whether the window is a game. Omitted lets the compositor decide (view/game_identity.h).
    std::optional<bool> game;
    // Draw the window's own frame rate in its corner.
    std::optional<bool> showFps;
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
          && showFps == other.showFps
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

} // namespace andromeda
