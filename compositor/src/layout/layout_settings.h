#pragma once

#include "layout/layout_mode.h"
#include "layout/layout_types.h"
#include "layout/tab_state.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace andromeda {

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

  // Per-workspace layout overrides (all optional → inherit LayoutSettings).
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

  struct LayoutSettings {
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
    bool operator==(const LayoutSettings&) const = default;
  };

  // The layout settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const LayoutSettings& layoutSettings();

} // namespace andromeda
