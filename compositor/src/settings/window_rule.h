#pragma once

#include "layout/layout_mode.h"
#include "layout/tab_state.h"
#include "qos/policy.h"
#include "settings/appearance_settings.h"
#include "settings/keybind_parse.h"
#include "settings/output_settings.h"
#include "settings/ssd_frame_geometry.h"
#include "settings/window_position.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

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
    std::optional<bool> showFps;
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

} // namespace andromeda
