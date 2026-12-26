#pragma once
#include "config/config_diag.h"
#include "config/effects.h"
#include "config/keybind_parse.h"
#include "config/value_parse.h"
#include "config/window_position.h"
#include "core/animation.h"
#include "design_tokens.h"
#include "input/key_assist.h"
#include "layout/layout.h"
#include "output/auto_rotate.h"
#include "qos/policy.h"
#include "scene/ssd_frame_geometry.h"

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
#include <variant>
#include <vector>

namespace andromeda {

  struct ConfigReloadResult;

  // Direction along which an output's workspaces are arranged. Scrolling layouts
  // always scroll perpendicular to it.
  enum class WorkspaceAxis {
    Vertical,
    Horizontal,
  };

  // What a closed lid does to a built-in panel while another display is on the desktop.
  enum class LidClose : uint8_t { Disable, Keep };

  // Auto: on for a Free (floating) desktop, off elsewhere. Window rules never use it.
  enum class TitleBarMode : uint8_t { On, Negotiated, Forced, Off, Auto };

  enum class ModifierKey {
    Super,
    Alt,
    Control,
    Shift,
  };

  // Which kinds of joining window are allowed to push a fullscreen window out of
  // fullscreen (new_exits_fullscreen). A bitmask so any combination is expressible.
  enum class FullscreenExitScope : uint8_t {
    None = 0,
    Tiled = 1 << 0,
    Floating = 1 << 1,
    Pinned = 1 << 2,
    All = Tiled | Floating | Pinned,
  };

  // Which maximize state a tiled or floating-layout window's own maximize request enters (client_maximize).
  enum class ClientMaximize : uint8_t {
    Column,
    Edges,
  };

  // What a tab bar draws in each slot.
  enum class TabBarLook : uint8_t {
    Titles,
    Indicator,
  };

  // What a tab bar does with more tabs than its max_tabs.
  enum class TabOverflow : uint8_t {
    // Keep the slots at their size and scroll the strip.
    Scroll,
    // Narrow the slots until every tab fits.
    Shrink,
  };

  enum class ColorScheme : uint8_t {
    Dark,
    Light,
  };

  enum class TitleAlign : uint8_t {
    Left,
    Center,
    Right,
  };

  struct AccelProfile {
    enum class Kind {
      Flat,
      Adaptive,
      Custom,
    } kind = Kind::Flat;
    double step = 0.0;
    std::vector<double> points;
    bool operator==(const AccelProfile&) const = default;
  };

  // Per-workspace layout overrides (all optional → inherit Config::Layout).
  struct WorkspaceLayoutOverrides {
    std::optional<LayoutMode> mode;
    std::optional<int> gap;
    LayoutStrutOverrides struts;
    std::optional<std::vector<double>> extentPresets;
    std::optional<FullscreenExitScope> newExitsFullscreen;
    std::optional<ClientMaximize> clientMaximize;
    struct Scrolling {
      std::optional<double> defaultExtentFraction;
      std::optional<bool> centerUnderfullStrip;
      std::optional<CenterFocusedColumn> centerFocused;
      std::optional<bool> centerOnOverviewSelect;
      bool operator==(const Scrolling&) const = default;
    } scrolling;
    struct Dwindle {
      std::optional<bool> preserveSplit;
      std::optional<bool> newTowardCursor;
      bool operator==(const Dwindle&) const = default;
    } dwindle;
    struct Master {
      std::optional<double> defaultWidthFraction;
      std::optional<bool> newOnTop;
      std::optional<bool> newBecomesMaster;
      std::optional<MasterPosition> position;
      bool operator==(const Master&) const = default;
    } master;
    struct Tabs {
      std::optional<ColumnDisplay> defaultDisplay;
      std::optional<NewTabPosition> newTabPosition;
      std::optional<bool> wrapFocus;
      std::optional<bool> scrollSwitchesTabs;
      std::optional<bool> middleClickCloses;
      bool operator==(const Tabs&) const = default;
    } tabs;

    bool operator==(const WorkspaceLayoutOverrides&) const = default;
  };

  // Rule parsed from a [[workspace]] entry. Exactly one selector is set. A
  // name also declares a persistent member of matching dynamic inventories.
  struct WorkspaceConfig {
    std::string name;
    std::string output;       // optional output selector
    std::optional<int> index; // optional 1-based position selector
    WorkspaceLayoutOverrides layout;
    bool operator==(const WorkspaceConfig&) const = default;
  };

  // A user-defined scratchpad. An empty list means that Andromeda provides the
  // implicit scratchpad named "default" instead.
  struct ScratchpadConfig {
    std::string name;
    std::string spawnWhenEmpty;
    bool hideWhenEmpty = false;
    bool operator==(const ScratchpadConfig&) const = default;
  };

  // Fully resolved layout config. Owned by each Workspace.
  struct ResolvedLayoutConfig {
    LayoutMode mode = LayoutMode::Scrolling;
    int gap = 8;
    LayoutStruts struts;
    std::vector<double> extentPresets{1.0 / 3, 0.5, 2.0 / 3};
    FullscreenExitScope newExitsFullscreen = FullscreenExitScope::None;
    ClientMaximize clientMaximize = ClientMaximize::Column;
    struct Scrolling {
      std::optional<double> defaultExtentFraction;
      bool centerUnderfullStrip = true;
      CenterFocusedColumn centerFocused = CenterFocusedColumn::Never;
      bool centerOnOverviewSelect = false;
      // Axis-agnostic layout state is preserved when config reload changes direction.
      ScrollingDirection direction = ScrollingDirection::Horizontal;
      bool operator==(const Scrolling&) const = default;
    } scrolling;
    struct Dwindle {
      bool preserveSplit = false;
      bool newTowardCursor = false;
      bool operator==(const Dwindle&) const = default;
    } dwindle;
    struct Master {
      double defaultWidthFraction = 0.55;
      bool newOnTop = true;
      bool newBecomesMaster = false;
      MasterPosition position = MasterPosition::Left;
      bool operator==(const Master&) const = default;
    } master;
    struct Tabs {
      ColumnDisplay defaultDisplay = ColumnDisplay::Normal;
      NewTabPosition newTabPosition = NewTabPosition::End;
      bool wrapFocus = true;
      bool scrollSwitchesTabs = true;
      bool middleClickCloses = false;
      // Derived from [appearance.tab_bar]; set by resolve function. The bar's space is part of the layout.
      int barHeight = 24;
      // [appearance.tab_bar] gap, or the layout gap when that is -1.
      int barGap = 8;
      TabBarPosition barPosition = TabBarPosition::Top;
      bool hideWhenSingle = false;
      // Whether bars are drawn unless a group says otherwise.
      bool barVisible = true;
      bool operator==(const Tabs&) const = default;
    } tabs;
    // Derived from gap + appearance border widths; set by resolve function.
    int totalGap = 0; // gap + 2 * totalBorderWidth
    int edgePad = 0;  // gap + totalBorderWidth
    bool operator==(const ResolvedLayoutConfig&) const = default;
  };

  // Resolved workspace entry for a specific output. Anonymous entries use
  // their current one-based position as the protocol label; `named` keeps an
  // explicit configured name stable across inventory reconciliation.
  struct ResolvedWorkspace {
    std::string name;
    bool named = false;
    ResolvedLayoutConfig layout;
    bool operator==(const ResolvedWorkspace&) const = default;
  };
  struct ResolvedWorkspaceSet {
    bool dynamic = false;
    size_t omittedNamed = 0;
    std::vector<ResolvedWorkspace> workspaces;
    bool operator==(const ResolvedWorkspaceSet&) const = default;
  };
  enum class VrrMode {
    Disabled,
    Always,
    Fullscreen,
    // Like Fullscreen, but counts fullscreen windows on every workspace of the output, not only the active one.
    FullscreenAny,
    // Like Fullscreen, but only for a game, and never at the price of a mode change, which blanks some displays.
    Games,
  };

  // Whether a keyboard layout change applies to the whole session or only to the
  // surface that was focused when it happened.
  enum class TrackLayout : uint8_t {
    Global,
    Window,
  };

  // How the pointer moves keyboard focus. Sloppy focuses the window under a moving pointer only when it differs from
  // the window the pointer was last over, so focus given elsewhere stays until the pointer reaches another window.
  // Always also focuses the window a scene change leaves under a still pointer.
  enum class FollowsMouse : uint8_t {
    Off,
    Sloppy,
    Always,
  };
  // In FollowsMouse order.
  // Which X11 windows are drawn at the display's physical resolution on a scaled output.
  enum class XwaylandResolution : uint8_t { Off, On, Games };

  inline constexpr std::array<std::string_view, 3> kFollowsMouseNames = {"off", "sloppy", "always"};

  // How a touchpad device turns motion into scroll events: two fingers anywhere on the surface, or along
  // its edges. `none` disables scrolling. Device support varies; unset keeps the device's libinput default.
  enum class ScrollMethod : uint8_t {
    TwoFinger,
    Edge,
    None,
  };

  // How a touchpad turns a physical press into a button: soft button areas along
  // the bottom edge, or the finger count at press time.
  enum class ClickMethod : uint8_t {
    ButtonAreas,
    ClickFinger,
  };

  // Which buttons one-, two-, and three-finger taps produce.
  enum class TapButtonMap : uint8_t {
    LeftRightMiddle,
    LeftMiddleRight,
  };

  // What a three- or four-finger touchpad gesture does.
  enum class GestureUse : uint8_t {
    Auto,       // the built-in use of that gesture
    Workspaces, // switches workspaces, following the fingers
    Windows,    // scrolls the strip of windows, or steps through the window switcher where there is none
    Overview,   // opens and closes the overview, following the fingers
    Actions,    // runs an action for each way
    None,       // nothing; with nothing on the other axis either, applications get the gesture
  };

  enum class DragLock : uint8_t {
    Off,
    Timeout,
    Sticky,
  };

  enum class WindowDragToggle : uint8_t {
    None,
    Floating,
    Pinned,
  };

  // What a second Mod+right-click on the same window does; "none" disables the
  // gesture and keeps the button a pure resize drag.
  enum class ModRightDoubleClick : uint8_t {
    None,
    Maximize,
  };

  enum class HdrMode {
    Off,
    On,
    Auto,
    Fullscreen,
  };
  enum class SdrTransfer {
    Gamma22,
    Srgb,
  };
  [[nodiscard]] constexpr std::string_view hdrModeName(HdrMode mode) {
    switch (mode) {
    case HdrMode::Off:
      return "off";
    case HdrMode::On:
      return "on";
    case HdrMode::Auto:
      return "auto";
    case HdrMode::Fullscreen:
      return "fullscreen";
    }
    return "off";
  }
  [[nodiscard]] constexpr bool vrrEnabled(VrrMode mode, bool fullscreen) {
    return mode == VrrMode::Always || (mode != VrrMode::Disabled && fullscreen);
  }
  [[nodiscard]] constexpr bool hdrEnabled(HdrMode mode, bool fullscreen, bool autoEligible) {
    return mode == HdrMode::On
        || (mode == HdrMode::Auto && autoEligible)
        || (mode == HdrMode::Fullscreen && fullscreen);
  }
  [[nodiscard]] constexpr bool effectiveVrrEnabled(
      VrrMode outputMode, bool outputFullscreen, std::optional<VrrMode> windowMode, bool windowFullscreen
  ) {
    return windowMode ? vrrEnabled(*windowMode, windowFullscreen) : vrrEnabled(outputMode, outputFullscreen);
  }
  [[nodiscard]] constexpr bool
  tearingEnabled(bool outputAllowed, std::optional<bool> windowOverride, bool clientHintAsync) {
    return outputAllowed && windowOverride.value_or(clientHintAsync);
  }
  struct OutputRule {
    std::string name;
    // False powers the monitor off, removes it from the layout, and hides its
    // workspaces from the desktop. Content is preserved while disabled.
    bool enabled = true;
    std::optional<OutputMode> mode;
    std::optional<std::array<int, 2>> position;
    std::optional<double> scale;
    std::optional<int> transform;
    VrrMode vrr = VrrMode::Games;
    bool focusAtStartup = false;
    // Global safety gate. Even a client async hint or a window-rule override
    // cannot request tearing unless the owning output enables it.
    bool allowTearing = false;
    // Allow eligible fullscreen buffers to bypass composition on this output.
    bool directScanout = true;
    // Put a covering, updating buffer (video) on the primary plane and the UI above it on one overlay plane.
    bool overlayPlanes = true;
    HdrMode hdr = HdrMode::Off;
    float sdrWhite = 203.0F;
    SdrTransfer sdrTransfer = SdrTransfer::Gamma22;
    std::optional<std::string> screenEffect; // "off" disables the default
    // Corrects SDR colors for the display: the absolute path of its ICC profile, "display" for what the display says of
    // itself, or empty for none.
    std::string colorProfile;
    // Render bit depth for SDR output: 8 (default) or 10 for 10-bit SDR.
    int bitDepth = 8;
    // Explicit workspace inventory. A count creates anonymous positional
    // members, while a string list creates named members. Omitted is dynamic.
    using WorkspaceInventory = std::variant<size_t, std::vector<std::string>>;
    std::optional<WorkspaceInventory> workspaces;
    // Smallest workspace count a dynamic output keeps. Rejected alongside an
    // explicit inventory, which already states an exact count.
    int minWorkspaces = 1;
    // Wrap a workspace step around the ends of the inventory instead of stopping
    // there: workspace-next/previous and the window and column move variants that
    // name a step.
    bool cyclicWorkspaces = false;
    // Descriptor or connector of the output this one mirrors instead of joining the desktop.
    std::optional<std::string> mirror;
    // Direction this output's workspaces are arranged along. Scrolling layouts on
    // it scroll perpendicular to this.
    WorkspaceAxis workspaceAxis = WorkspaceAxis::Vertical;
    // Built-in panels only. Disable takes the panel off the desktop while the lid is closed; nothing is saved.
    LidClose lidClose = LidClose::Keep;
    // Built-in panels only. When the panel turns with the computer; the turn is never saved.
    AutoRotate autoRotate = AutoRotate::Tablet;
    // The wl_output_transform a turning panel is held at, or unset while it is free to turn.
    std::optional<int> rotationLock;
    struct Layout {
      // Layout mode inherited by workspaces on this output.
      std::optional<LayoutMode> mode;
      struct Scrolling {
        // Initial strip-axis extent inherited by workspaces on this output.
        std::optional<double> defaultExtentFraction;
        bool operator==(const Scrolling&) const = default;
      } scrolling;
      bool operator==(const Layout&) const = default;
    } layout;
    bool operator==(const OutputRule&) const = default;
  };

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

  // A rulebook spring (docs/design/rulebook.md 7.2) as a configurable curve.
  [[nodiscard]] inline AnimationCurve tokenCurve(const Tokens::Spring& token) {
    // The tokens are floats; the decimal they stand for, so that a config stating the same spring equals the default.
    const auto decimal = [](float value) { return std::round(static_cast<double>(value) * 1e3) / 1e3; };
    return {
        .easing = Easing::Spring, .spring = {.damping = decimal(token.damping), .stiffness = decimal(token.stiffness)}
    };
  }

  struct Config {
    // Every color Andromeda draws, each an independent literal. `background`
    // through `error` are the palette Andromeda's own panels paint with: the
    // diagnostics banner and the quit confirmation.
    struct Colors {
      struct TitleBar {
        // Unset: the scheme's header, label_1 and label_3, so the bar follows light and dark.
        std::optional<std::array<float, 4>> background;
        std::optional<std::array<float, 4>> backgroundUnfocused;
        std::optional<std::array<float, 4>> text;
        std::optional<std::array<float, 4>> textUnfocused;
        std::array<float, 4> close{1.0F, 0.4196078F, 0.4196078F, 1.0F};
        std::array<float, 4> maximize{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        std::array<float, 4> minimize{1.0F, 0.8196078F, 0.4F, 1.0F};
        bool operator==(const TitleBar&) const = default;
      } titleBar;
      std::array<float, 4> background{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      std::array<float, 4> textPrimary{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
      std::array<float, 4> textMuted{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
      std::array<float, 4> accentPrimary{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> accentSecondary{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
      std::array<float, 4> warning{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
      std::array<float, 4> error{1.0F, 0.4196078F, 0.4196078F, 1.0F};
      // Drop-target preview during a drag. Unset: the accent (insertHintColor).
      std::optional<std::array<float, 4>> insertHint;
      // Fullscreen gaps and the lock screen.
      std::array<float, 4> backdrop{0.0F, 0.0F, 0.0F, 1.0F};
      std::array<float, 4> shadow{0.0F, 0.0F, 0.0F, 0.4980392F};

      struct Border {
        std::array<float, 4> focused{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        std::array<float, 4> unfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
        // No focus variant.
        std::array<float, 4> outer{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
        bool operator==(const Border&) const = default;
      } border;

      struct Overview {
        // Composited over the desktop background by open progress: a 20 % dim (rulebook P18).
        std::array<float, 4> backgroundTint{0.0F, 0.0F, 0.0F, 0.2F};
        // Rounded background behind each workspace; alpha controls opacity.
        std::array<float, 4> workspaceBackground{0.0F, 0.0F, 0.0F, 0.2666667F};
        std::array<float, 4> badge{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        bool operator==(const Overview&) const = default;
      } overview;

      struct TabBar {
        // Every tab that is neither shown nor urgent.
        std::array<float, 4> background{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
        std::array<float, 4> text{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
        // The shown tab of the focused column.
        std::array<float, 4> active{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        std::array<float, 4> activeText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        // The shown tab of any other column.
        std::array<float, 4> activeUnfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
        std::array<float, 4> activeUnfocusedText{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
        // A hidden tab whose window asks for attention.
        std::array<float, 4> urgent{1.0F, 0.4196078F, 0.4196078F, 1.0F};
        std::array<float, 4> urgentText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        bool operator==(const TabBar&) const = default;
      } tabBar;

      bool operator==(const Colors&) const = default;
    } colors;

    struct Appearance {
      struct TitleBar {
        TitleBarMode mode = TitleBarMode::Auto;
        // Board desktop-layouts.html section 5: 40 high (as the Settings title bar), title 13 px semibold.
        int height = 40;
        std::string font = "sans Semi-Bold 9.75";
        TitleBarButtonSide buttonPosition = TitleBarButtonSide::Right;
        TitleBarStyle style = TitleBarStyle::Andromeda;
        int buttonCornerRadius = -1;
        // Read from the title outward: the last one sits at the bar's edge.
        std::vector<TitleBarButton> buttons{TitleBarButton::Minimize, TitleBarButton::Maximize, TitleBarButton::Close};
        bool operator==(const TitleBar&) const = default;
      } titleBar;
      // Off: the active window shows by its full shadow and title bar (macOS, Windows 11), not a coloured ring.
      int borderWidth = 0;
      int outerBorderWidth = 0;
      // A faint scheme-stroke hairline just inside each decorated window, so black windows keep an edge on black.
      bool windowEdge = true;
      int cornerRadius = static_cast<int>(Tokens::componentWindowRadius);
      // The shell's Interface Corners scale, applied before adding a content card's inset.
      double cornerScale = 1.0;
      // The shell's ui_scale (accessibility), set in its runtime layer; compositor chrome sizes and fonts scale by it.
      double uiScale = 1.0;
      // The shell's language tag (its loaded catalog, e.g. "de"), set in its runtime layer; empty = English.
      std::string language;
      double dragOpacity = 0.75;
      // Fullscreen windows ignore window rule opacity and draw over the backdrop. When false, a fullscreen window with
      // rule or client transparency shows the desktop instead.
      bool opaqueFullscreen = true;
      struct Blur {
        bool enabled = true;
        bool optimized = true;
        int passes = Tokens::blurPasses;
        int radius = Tokens::blurRadius;
        double saturation = Tokens::blurSaturation;
        bool operator==(const Blur&) const = default;
      } blur;
      struct Shadow {
        bool enabled = true;
        // Window shadows keep the pre-rulebook look until they move to elevation.e4.
        int softness = 48;
        int offsetX = 0;
        int offsetY = 18;
        // On: unfocused windows draw half the shadow, so a focus change visibly swaps two shadows.
        bool dimUnfocused = false;
        bool operator==(const Shadow&) const = default;
      } shadow;
      // The strip a tabbed column draws across one edge.
      struct TabBar {
        // Titles shows each tab's title in its slot; indicator draws the slots alone, as a thin strip.
        TabBarLook style = TabBarLook::Titles;
        TabBarPosition position = TabBarPosition::Top;
        // Thickness: the bar's height on the top or bottom edge, its width on the left or right.
        int height = 24;
        // A Pango font description.
        std::string font = "sans 10";
        // Space a title keeps from either end of its slot.
        int padding = 8;
        // Space between neighbouring slots.
        int tabGap = 2;
        // Space between the bar and its window; -1 follows the layout gap.
        int gap = -1;
        // -1 follows corner_radius.
        int cornerRadius = -1;
        // {title}, {app_id} and {index} are replaced; a window without a title shows its app id instead.
        std::string titleFormat = "{title}";
        TitleAlign titleAlign = TitleAlign::Center;
        // A tabbed column of one window draws no bar and gives up its space.
        bool hideWhenSingle = false;
        // False draws no bar for any tab group the user has not shown one for; the tabs keep working, and take its
        // space.
        bool visible = true;
        // Slots the bar shows at once; 0 shows every tab.
        int maxTabs = 0;
        TabOverflow overflow = TabOverflow::Scroll;
        bool operator==(const TabBar&) const = default;
      } tabBar;
      bool preferNoCsd = true;
      // Live appearance state (docs/architecture-v2.md): the shell, greeter and our apps read it as managed settings.
      ColorScheme scheme = ColorScheme::Dark;
      // Unset: the design-token accent.
      std::optional<std::array<float, 4>> accent;
      // Desktop glass (glass::RoleSettings): 0 each role's clear glass to 1 frosted, 0.5 each role's own blur and bend.
      double glassTint = 0.0;
      double glassBlur = 0.5;
      double glassLens = 0.5;
      // The specular edge of all glass.
      bool edgeReflection = true;
      // 0 no edge light to 1 the brightest.
      double edgeReflectionStrength = 0.5;
      // App window glass, 0 to 1.
      double windowGlassTint = 0.5;
      double windowGlassBlur = 0.4;
      // Replaces glass with solids.
      bool reduceTransparency = false;
      bool increaseContrast = false;
      // Rulebook §4.3: dark planes and tints keep their L* distance from view, and view sits on black.
      bool pureBlack = false;
      bool reduceMotion = false;

      [[nodiscard]] int totalBorderWidth() const { return borderWidth + outerBorderWidth; }
      bool operator==(const Appearance&) const = default;
    } appearance;

    struct Animation {
      bool enabled = true;
      // Time scale of every animation: 2 runs twice as fast. Applied once by applyAnimationSpeed() on commit.
      double speed = 1.0;
      int durationMs = 250;
      AnimationCurve curve{.easing = Easing::EaseOutCubic};
      std::map<std::string, BezierCurve> beziers;
      std::map<std::string, SpringConfig> springs;
      // While windows_resize.wait_for_redraw holds the tiles that fill a closed tile's space, an instant close keeps
      // the closed tile's last frame there until they have redrawn and landed.
      bool holdsClosedTile() const { return windowsResize.waitsForClient(enabled) && !(enabled && windowsOut.enabled); }

      struct WindowsIn {
        std::string effect;
        bool enabled = true;
        // Springs derive their own length; duration_ms stays at the shared value for a duration-based curve.
        int durationMs = 250;
        // Rulebook P15: a launch grows from its icon, other opens from scale 0.94.
        AnimationCurve curve = tokenCurve(Tokens::springOpen);
        std::string style = "popin";
        double scale = 0.94;
        bool operator==(const WindowsIn&) const = default;
      } windowsIn;

      struct WindowsOut {
        std::string effect;
        bool enabled = true;
        // A spring derives its own length. A duration_ms here or under [animation] without a curve here selects an
        // ease-out-cubic duration curve; dialogs, dim_unfocused and layers do the same.
        int durationMs = 250;
        // The timeline of `fade_out` runs to 1e-4 of the travel, ~190 ms; the last visible level (1/256) is reached
        // near 120 ms.
        AnimationCurve curve = tokenCurve(Tokens::springFadeOut);
        std::string style = "popin";
        double scale = 0.96; // rulebook P16
        bool operator==(const WindowsOut&) const = default;
      } windowsOut;

      struct WindowsMove {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve = tokenCurve(Tokens::springMove);
        bool operator==(const WindowsMove&) const = default;
      } windowsMove;

      // The size half of a tiled window's layout change; windows_move keeps the position.
      struct WindowsResize {
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve = tokenCurve(Tokens::springMove);
        // While the size does not animate, a reflow that resizes tiles keeps showing their frames, and hides openers,
        // until every resized client has redrawn (or kRedrawWaitMs passes), then lands in one frame.
        bool waitForRedraw = false;
        bool waitsForClient(bool animationEnabled) const { return waitForRedraw && !(animationEnabled && enabled); }
        bool operator==(const WindowsResize&) const = default;
      } windowsResize;

      struct Workspaces {
        std::string style = "slide";
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        // Carries the release velocity of a gesture.
        AnimationCurve curve = tokenCurve(Tokens::springPage);
        bool operator==(const Workspaces&) const = default;
      } workspaces;

      struct Overview {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        // While this is a spring, the close runs on `close` and a gesture release on `page` (rulebook 7.2); a duration
        // curve drives all three.
        AnimationCurve curve = tokenCurve(Tokens::springOpen);
        // Filmstrip movement between workspace previews, for the wheel, the keyboard and touchpad releases alike. A
        // spring curve settles from the current position and carries the release velocity of a gesture; any other
        // curve runs over duration_ms and ignores it. A card reflow runs on `move` while this is a spring, else on it.
        AnimationCurve workspaceCurve = tokenCurve(Tokens::springPage);
        bool operator==(const Overview&) const = default;
      } overview;

      struct Scratchpad {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve = tokenCurve(Tokens::springOpen);
        // Hiding; a configured curve drives it too.
        AnimationCurve hideCurve = tokenCurve(Tokens::springClose);
        double dim = 0.8;
        bool blur = false;
        bool operator==(const Scratchpad&) const = default;
      } scratchpad;

      // The shade over a window while a modal dialog is attached to it. `dim` stays without the fade when disabled.
      struct Dialogs {
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve = tokenCurve(Tokens::springFade);
        // Unset: the scheme's scrim (rulebook 9.10).
        std::optional<double> dim;
        bool operator==(const Dialogs&) const = default;
      } dialogs;

      struct Border {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve = tokenCurve(Tokens::springFade);
        bool operator==(const Border&) const = default;
      } border;

      struct DimUnfocused {
        std::string effect;
        bool enabled = false;
        int durationMs = 250;
        AnimationCurve curve = tokenCurve(Tokens::springFade);
        double dim = 0.0;
        bool operator==(const DimUnfocused&) const = default;
      } dimUnfocused;

      struct Layers {
        std::string effect;
        bool enabled = false;
        int durationMs = 250;
        AnimationCurve curve = tokenCurve(Tokens::springFade);
        // Unmap; a configured curve drives it too.
        AnimationCurve hideCurve = tokenCurve(Tokens::springFadeOut);
        bool operator==(const Layers&) const = default;
      } layers;

      struct WindowsDrag {
        // Deform the window like an elastic sheet while it is dragged by the pointer.
        bool physics = false;
        // Spring sheet tuning (see view/drag_physics.h); the defaults are the
        // values the simulation shipped with.
        double stiffness = 36.0;
        double damping = 6.5;
        double coupling = 100.0;
        double pointerResponse = 2.0;
        double maxDisplacementPx = 200.0;
        double settleAfterPauseS = 0.25;
        bool operator==(const WindowsDrag&) const = default;
      } windowsDrag;

      // The preset an event names through `effect =` and whether the event is enabled. `effect` is null for slots
      // without a config event.
      struct EventEffect {
        const std::string* effect = nullptr;
        bool enabled = false;
      };
      [[nodiscard]] EventEffect eventEffect(AnimationEvent event) const {
        switch (event) {
        case AnimationEvent::WindowsIn:
          return {&windowsIn.effect, windowsIn.enabled};
        case AnimationEvent::WindowsOut:
          return {&windowsOut.effect, windowsOut.enabled};
        case AnimationEvent::WindowsMove:
          return {&windowsMove.effect, windowsMove.enabled};
        case AnimationEvent::Workspaces:
          return {&workspaces.effect, workspaces.enabled};
        case AnimationEvent::Overview:
          return {&overview.effect, overview.enabled};
        case AnimationEvent::Scratchpad:
          return {&scratchpad.effect, scratchpad.enabled};
        case AnimationEvent::Border:
          return {&border.effect, border.enabled};
        case AnimationEvent::DimUnfocused:
          return {&dimUnfocused.effect, dimUnfocused.enabled};
        case AnimationEvent::Layers:
          return {&layers.effect, layers.enabled};
        case AnimationEvent::Window:
        case AnimationEvent::Overlay:
        case AnimationEvent::BorderEffect:
        case AnimationEvent::Drag:
          return {};
        }
        return {};
      }

      bool operator==(const Animation&) const = default;
    } animation;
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

    struct HotCorner {
      bool enabled = false;
      int delayMs = 500;
      std::optional<Keybind> action;
      bool operator==(const HotCorner&) const = default;
    };

    struct HotCorners {
      // Corners are ordered top-left, top-right, bottom-left, bottom-right.
      std::array<HotCorner, 4> corners;
      bool operator==(const HotCorners&) const = default;
    } hotCorners;

    struct Gesture {
      GestureUse use = GestureUse::Auto;
      // For GestureUse::Actions: left and right, up and down, or in and out.
      std::array<std::optional<Keybind>, 2> actions;
      // Run the action again for each further step the fingers go.
      bool repeat = false;
      bool operator==(const Gesture&) const = default;
    };

    // Touchpad gestures of three and four fingers.
    struct Gestures {
      Gesture threeHorizontal;
      Gesture threeVertical;
      Gesture fourHorizontal;
      Gesture fourVertical;
      Gesture fourPinch;
      bool operator==(const Gestures&) const = default;
    } gestures;

    // Black rounded corners drawn over every output, above all surfaces.
    struct ScreenCorners {
      bool enabled = false;
      // Logical pixels; the size of the square each corner occupies.
      int size = 32;
      bool operator==(const ScreenCorners&) const = default;
    } screenCorners;

    struct Layout {
      LayoutMode mode = LayoutMode::Scrolling;
      int gap = 8;
      LayoutStruts struts;
      std::vector<double> extentPresets{1.0 / 3, 0.5, 2.0 / 3};
      FullscreenExitScope newExitsFullscreen = FullscreenExitScope::None;
      ClientMaximize clientMaximize = ClientMaximize::Column;
      struct Scrolling {
        std::optional<double> defaultExtentFraction;
        bool centerUnderfullStrip = true;
        CenterFocusedColumn centerFocused = CenterFocusedColumn::Never;
        // Center the column picked in the overview on close, like column-center, whatever centerFocused says.
        bool centerOnOverviewSelect = false;
        bool operator==(const Scrolling&) const = default;
      } scrolling;
      struct Dwindle {
        bool preserveSplit = false;
        bool newTowardCursor = false;
        bool operator==(const Dwindle&) const = default;
      } dwindle;
      struct Master {
        double defaultWidthFraction = 0.55;
        bool newOnTop = true;
        bool newBecomesMaster = false;
        MasterPosition position = MasterPosition::Left;
        bool operator==(const Master&) const = default;
      } master;
      struct Tabs {
        ColumnDisplay defaultDisplay = ColumnDisplay::Normal;
        NewTabPosition newTabPosition = NewTabPosition::End;
        bool wrapFocus = true;
        bool scrollSwitchesTabs = true;
        bool middleClickCloses = false;
        bool operator==(const Tabs&) const = default;
      } tabs;
      bool operator==(const Layout&) const = default;
    } layout;

    // Clear `layout.gap` outside decoration edges: borders are drawn outside the
    // surface, so tile spacing and usable-area insets include total border width.
    [[nodiscard]] int layoutGap() const { return layout.gap + 2 * appearance.totalBorderWidth(); }
    [[nodiscard]] int layoutEdgePad() const { return layout.gap + appearance.totalBorderWidth(); }

    struct Workspaces {
      // Re-selecting the active workspace jumps back to the previous one.
      bool backAndForth = false;
      bool emptyAbove = false;
      bool operator==(const Workspaces&) const = default;
    } workspaces;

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

    struct Drm {
      // Absolute card or render-node paths. Either node excludes the whole GPU.
      std::vector<std::string> ignoredDevices;
      // Canonical PCI domain:bus:slot.function addresses.
      std::vector<std::string> ignoredPciAddresses;

      [[nodiscard]] bool configured() const { return !ignoredDevices.empty() || !ignoredPciAddresses.empty(); }
      bool operator==(const Drm&) const = default;
    } drm;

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

    struct Input {
      // Advertise and accept the primary-selection clipboard used for
      // middle-click paste.
      bool middleClickPaste = true;
      // Super+C/V/X/Z/A on a focused window reach it as Ctrl+key (Ctrl+Shift+C/V in a terminal), before any bind.
      bool macEditShortcuts = false;
      // Let a client start an interactive move from its own drag area
      // (xdg_toplevel.move), such as a CSD title bar or Chromium tab strip.
      bool clientWindowDrag = true;
      // Preview and apply half or quarter placement while dragging to output edges.
      bool windowSnapping = true;
      // Free mode: resting on a title bar maximize button opens the Snap Layouts flyout.
      bool snapLayoutsHover = true;
      // Windows placed together through snap assist raise and restore together.
      bool snapGroups = true;
      // Retarget an interactive window drag with the free mouse button: float
      // it, pin it, or leave the drag alone.
      WindowDragToggle windowDragToggle = WindowDragToggle::None;
      // What a second Mod+right-click on the same window within the
      // double-click window does. "none" keeps Mod+right-click a pure resize
      // drag.
      ModRightDoubleClick modRightDoubleClick = ModRightDoubleClick::None;

      struct Keyboard {
        // Comma-separated XKB layout list ("us,de"); the first entry is active at startup. `options` carries XKB option
        // names such as `grp:alt_shift_toggle`, which is what makes a second layout reachable from the keyboard itself
        // rather than only through the `keyboard-layout-next` action.
        std::string layout;
        std::string variant;
        std::string options;
        std::string model;
        int repeatRate = 25;
        int repeatDelay = 600;
        bool numlockToggle = false;
        // Global by default: the layout is one session-wide setting, which is the
        // behaviour every existing config already relies on.
        TrackLayout trackLayout = TrackLayout::Global;
        bool operator==(const Keyboard&) const = default;
      } keyboard;

      struct Touchpad {
        bool enabled = true;
        std::optional<bool> tap = true;
        std::optional<bool> tapAndDrag;
        std::optional<DragLock> dragLock;
        std::optional<bool> naturalScroll;
        // Three-finger swipe direction; unset follows the device's natural scroll setting.
        std::optional<bool> naturalSwipe;
        std::optional<bool> leftHanded;
        std::optional<AccelProfile> accelProfile;
        std::optional<double> sensitivity;
        // Touchpad scroll speed multiplier. `scroll_factor` is either one number
        // for both axes or a table with per-axis `horizontal`/`vertical` overrides.
        // A missing axis, or the whole key absent, stays at identity 1.0. Only the
        // continuous two-finger delta is scaled, never the discrete notches.
        struct ScrollFactor {
          std::optional<double> horizontal = std::nullopt;
          std::optional<double> vertical = std::nullopt;
          bool operator==(const ScrollFactor&) const = default;
        };
        std::optional<ScrollFactor> scrollFactor;
        std::optional<bool> disableWhileTyping;
        std::optional<bool> disableOnExternalMouse;
        std::optional<ScrollMethod> scrollMethod;
        std::optional<ClickMethod> clickMethod;
        std::optional<TapButtonMap> tapButtonMap;
        bool operator==(const Touchpad&) const = default;
      } touchpad;

      struct Mouse {
        std::optional<bool> naturalScroll;
        std::optional<bool> leftHanded;
        std::optional<AccelProfile> accelProfile;
        // Evdev BTN_* code libinput turns into a scroll modifier: holding it makes pointer motion scroll instead of
        // clicking. Unset leaves the device's libinput default alone.
        std::optional<uint32_t> scrollButton;
        // One press latches scrolling on, the next releases it, instead of requiring a hold.
        std::optional<bool> scrollButtonLock;
        double sensitivity = 0.0;
        int scrollWheelStep = 60;
        bool operator==(const Mouse&) const = default;
      } mouse;

      struct Cursor {
        std::string theme;
        int size = 24;
        bool hardwareCursor = true;
        // Warp to the window selected by explicit focus-navigation actions.
        bool followsFocus = false;
        // Whether followsFocus also holds on a workspace in the floating layout.
        bool followsFocusFloating = false;
        bool followsFocusIn(LayoutMode mode) const {
          return followsFocus && (mode != LayoutMode::Floating || followsFocusFloating);
        }
        bool hideWhenTyping = false;
        // Milliseconds without pointer activity before hiding the cursor. Zero disables it.
        int hideTimeoutMs = 0;
        // Shaking the mouse shows the pointer large until it rests.
        bool shakeToFind = true;
        bool operator==(const Cursor&) const = default;
      } cursor;

      // Auto-scroll a scrolling layout while a data drag sits near one of its ends.
      struct DragEdgeScroll {
        bool enabled = true;
        int triggerZone = 30;
        int delayMs = 100;
        double maxSpeed = 1500.0;
        bool operator==(const DragEdgeScroll&) const = default;
      } dragEdgeScroll;

      struct Focus {
        FollowsMouse followsMouse = FollowsMouse::Off;
        bool followsMouseEnabled() const { return followsMouse != FollowsMouse::Off; }
        // Whether followsMouse also holds on a workspace in the floating layout, where windows overlap and a pointer on
        // its way to one crosses others.
        bool followsMouseFloating = false;
        bool followsMouseIn(LayoutMode mode) const {
          return followsMouseEnabled() && (mode != LayoutMode::Floating || followsMouseFloating);
        }
        std::optional<double> followsMouseMaxScroll;
        // false narrows hover to focus alone: raising is left to clicks, keybinds, and activation, so sweeping the
        // pointer across a larger window underneath cannot bury the window above it.
        bool hoverRaises = true;
        bool operator==(const Focus&) const = default;
      } focus;

      struct Tablet {
        // false silences the tablet and its pads via libinput
        bool enabled = true;
        // empty = no static output mapping
        std::string mapToOutput;
        bool mapToFocusedOutput = false;
        bool mapToFocusedWindow = false;
        bool leftHanded = false;
        std::optional<std::array<float, 6>> calibrationMatrix;
        bool operator==(const Tablet&) const = default;
      } tablet;

      struct Touch {
        bool enabled = true;
        // empty = no static output mapping
        std::string mapToOutput;
        bool operator==(const Touch&) const = default;
      } touch;

      // Sticky, slow, bounce and mouse keys; input/key_assist.h owns the type.
      KeyAssistSettings accessibility;

      struct Device {
        std::string name;
        std::optional<std::string> layout;
        std::optional<std::string> variant;
        std::optional<std::string> options;
        std::optional<std::string> model;
        std::optional<int> repeatRate;
        std::optional<int> repeatDelay;
        std::optional<bool> enabled;
        std::optional<bool> tap;
        std::optional<bool> tapAndDrag;
        std::optional<DragLock> dragLock;
        std::optional<bool> naturalScroll;
        std::optional<bool> leftHanded;
        std::optional<AccelProfile> accelProfile;
        std::optional<double> sensitivity;
        std::optional<bool> disableWhileTyping;
        std::optional<ScrollMethod> scrollMethod;
        std::optional<ClickMethod> clickMethod;
        std::optional<TapButtonMap> tapButtonMap;
        std::optional<uint32_t> scrollButton;
        std::optional<bool> scrollButtonLock;
        bool operator==(const Device&) const = default;
      };

      std::vector<Device> devices;
      [[nodiscard]] const Device* findDevice(std::string_view name) const;
      bool operator==(const Input&) const = default;
    } input;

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

  // Palette order shaders see through andromeda_palette_at: accent_primary, accent_secondary, warning, error.
  [[nodiscard]] inline std::array<std::array<float, 4>, 4> effectPalette(const Config::Colors& colors) {
    return {colors.accentPrimary, colors.accentSecondary, colors.warning, colors.error};
  }

  [[nodiscard]] const Config& config();
  // A plane or tint token (0xRRGGBBAA) of the light or dark scheme, with pure black applied to dark (rulebook §4.3).
  // Main thread only.
  [[nodiscard]] std::uint32_t schemePlane(std::uint32_t token, bool light);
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
  // Whether anything may slide, scale, bounce or travel now; a no still allows a fade or a jump. What follows the
  // finger or the pointer one to one does not ask.
  [[nodiscard]] inline bool mayMove() {
    return config().animation.enabled && !config().appearance.reduceMotion;
  }
  // Divides every event duration by animation.speed and speeds up every spring curve by the same factor.
  void applyAnimationSpeed(Config::Animation& animation);
  [[nodiscard]] inline int windowCornerRadius(const Config::Appearance& appearance, bool card, double zoom = 1.0) {
    // Only inset cards grow the default frame. Scale the gap with the UI, never with the corner preference.
    const bool standard = appearance.cornerRadius == static_cast<int>(Tokens::componentWindowRadius);
    if (card && standard && appearance.cornerScale > 0.0) {
      const double inner = Tokens::componentWindowCardRadius * appearance.cornerScale;
      return static_cast<int>(std::lround((inner + Tokens::componentWindowCardGap) * appearance.uiScale * zoom));
    }
    return static_cast<int>(std::lround(appearance.cornerRadius * appearance.cornerScale * appearance.uiScale * zoom));
  }

  [[nodiscard]] inline int windowCornerRadius(double zoom = 1.0) {
    return windowCornerRadius(config().appearance, false, zoom);
  }
  // A length of the compositor's own chrome, from the config or a token, at appearance.ui_scale. A length that shows
  // stays at least one pixel.
  [[nodiscard]] inline int scaledChrome(const Config::Appearance& appearance, double length) {
    const auto scaled = static_cast<int>(std::lround(length * appearance.uiScale));
    return length > 0.0 ? std::max(1, scaled) : scaled;
  }

  [[nodiscard]] inline int scaledChrome(double length) { return scaledChrome(config().appearance, length); }

  // The drop preview's tint: colors.insert_hint, else the accent at half strength.
  [[nodiscard]] inline std::array<float, 4> insertHintColor(const Config::Colors& colors) {
    constexpr float kInsertHintAlpha = 0.5F;
    const auto& accent = colors.accentPrimary;
    return colors.insertHint.value_or(std::array{accent[0], accent[1], accent[2], kInsertHintAlpha});
  }

  // The space between a tab bar and its window; the layout's own gap unless the config sets one.
  [[nodiscard]] inline int tabBarGap(const Config::Appearance& appearance, int layoutGap) {
    return appearance.tabBar.gap < 0 ? layoutGap : scaledChrome(appearance, appearance.tabBar.gap);
  }

  // The height of a title bar that shows.
  [[nodiscard]] inline int windowTitleBarHeight() { return scaledChrome(config().appearance.titleBar.height); }

  // A design-token radius at appearance.corner_scale, times `factor` (a zoom or a progress).
  [[nodiscard]] inline int scaledRadius(float token, double factor = 1.0) {
    return static_cast<int>(std::lround(token * config().appearance.cornerScale * factor));
  }
  // A rulebook spring (docs/design/rulebook.md 7.2) at animation.speed, scaled the way applyAnimationSpeed scales one.
  [[nodiscard]] inline SpringConfig motionSpring(const Tokens::Spring& token) {
    const double speed = config().animation.speed;
    return {.damping = token.damping, .stiffness = token.stiffness * speed * speed};
  }

} // namespace andromeda
