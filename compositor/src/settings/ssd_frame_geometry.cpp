#include "settings/ssd_frame_geometry.h"

#include "design_tokens.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <vector>

extern "C" {
#include <wlr/util/edges.h>
}

namespace andromeda {
  TitleBarLayout titleBarLayout(
      int width, int height, TitleBarButtonSide side, std::span<const TitleBarButton> shown, TitleBarStyle style,
      double ui
  ) {
    const auto u = [ui](double length) { return static_cast<int>(std::lround(length * ui)); };
    // Windows: line glyphs centred in 46 wide full-height cells, title 16 in. Andromeda and macOS: 12 px lights (Andromeda up to 16) 8 apart,
    // 12 from the end, title 12 in and 8 clear of the lights.
    const bool cells = style == TitleBarStyle::Windows;
    const bool mac = style == TitleBarStyle::Macos;
    // Andromeda grows its buttons with the bar, on even sizes so they centre: 12 up to a 34 px bar, 16 at the default 40.
    const int diameter = cells ? std::min(u(10), height / 2)
        : mac                  ? std::min(u(Tokens::componentWindowButtonsLight), height)
                               : std::clamp(height * 2 / 5 / 2 * 2, std::min(u(12), height), u(16));
    const int inset = (height - diameter) / 2;
    const int edge = u(12);
    const int gap = u(kTitleBarButtonGap);
    const int cellWidth = cells ? u(Tokens::componentWindowButtonsCell) : diameter + gap;
    const int pitch = cellWidth;
    const int padding = u(cells ? kTitleBarTitlePadding + 4 : kTitleBarTitlePadding);
    TitleBarLayout result{.title = {padding, 0, 0, height}, .centredTitle = style == TitleBarStyle::Macos};
    // Walk from the edge inward: the last listed button is outermost. `x` is the cell's left edge.
    int x = side == TitleBarButtonSide::Right ? width - (cells ? cellWidth : edge + diameter + gap / 2)
                                              : (cells ? 0 : edge - gap / 2);
    const int step = side == TitleBarButtonSide::Right ? -pitch : pitch;
    std::optional<int> innermost; // the inner edge of the innermost cell
    // macOS keeps its own order from the edge: close, minimize, zoom.
    std::vector<TitleBarButton> order(shown.begin(), shown.end());
    if (mac) {
      std::vector<TitleBarButton> lights;
      for (const TitleBarButton button : {TitleBarButton::Maximize, TitleBarButton::Minimize, TitleBarButton::Close}) {
        if (std::ranges::contains(shown, button)) {
          lights.push_back(button);
        }
      }
      order = std::move(lights);
    }
    for (const TitleBarButton button : std::views::reverse(order)) {
      const auto index = static_cast<size_t>(button);
      if (result.buttons[index]) {
        continue;
      }
      result.cells[index] = wlr_box{x, 0, cellWidth, height};
      result.buttons[index] = wlr_box{x + (cellWidth - diameter) / 2, inset, diameter, diameter};
      innermost = side == TitleBarButtonSide::Right ? x : x + cellWidth;
      x += step;
    }
    const int edgeGap = cells ? 0 : gap / 2;
    if (side == TitleBarButtonSide::Right) {
      result.title.width = std::max(0, innermost.value_or(width + edgeGap - padding) - edgeGap - padding);
    } else {
      if (innermost) {
        result.title.x = *innermost + edgeGap;
      }
      result.title.width = std::max(0, width - result.title.x - padding);
    }
    if (result.centredTitle) {
      // Equal room on both sides, so the title centres on the bar, not on the space beside the buttons.
      const int reserve = std::max(result.title.x, width - result.title.x - result.title.width);
      result.title = {reserve, 0, std::max(0, width - 2 * reserve), height};
    }
    return result;
  }

  SsdFramePoint ssdFramePointAt(
      int cw, int ch, int h, int b, bool resizable, TitleBarButtonSide side, std::span<const TitleBarButton> shown,
      double x, double y, TitleBarStyle style, double ui
  ) {
    if (cw <= 0 || ch <= 0 || h < 0)
      return {};
    const double band = kSsdResizeBand * ui;
    const double corner = kSsdResizeCorner * ui;
    if (x >= 0 && x < cw && y >= -h && y < 0) {
      const TitleBarLayout layout = titleBarLayout(cw, h, side, shown, style, ui);
      const auto inButton = [&layout, x](TitleBarButton button) {
        const std::optional<wlr_box>& box = layout.cells[static_cast<size_t>(button)];
        return box && x >= box->x && x < box->x + box->width;
      };
      if (inButton(TitleBarButton::Close))
        return {SsdFramePart::Close, 0};
      if (inButton(TitleBarButton::Maximize))
        return {SsdFramePart::Maximize, 0};
      if (inButton(TitleBarButton::Minimize))
        return {SsdFramePart::Minimize, 0};
      return {SsdFramePart::TitleBar, 0};
    }
    if (!resizable
        || x < -b - band
        || x >= cw + b + band
        || y < -h - b - band
        || y >= ch + b + band)
      return {};
    uint32_t edges = 0;
    if (x < 0)
      edges |= WLR_EDGE_LEFT;
    if (x >= cw)
      edges |= WLR_EDGE_RIGHT;
    if (y < -h)
      edges |= WLR_EDGE_TOP;
    if (y >= ch)
      edges |= WLR_EDGE_BOTTOM;
    if (edges == 0)
      return {};
    if ((edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0) {
      if (y < -h - b + corner)
        edges |= WLR_EDGE_TOP;
      if (y >= ch + b - corner)
        edges |= WLR_EDGE_BOTTOM;
    }
    if ((edges & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM)) != 0) {
      if (x < -b + corner)
        edges |= WLR_EDGE_LEFT;
      if (x >= cw + b - corner)
        edges |= WLR_EDGE_RIGHT;
    }
    return {SsdFramePart::Resize, edges};
  }

  wlr_box contentBoxInTile(const wlr_box& tile, int titleBarHeight) {
    return {tile.x, tile.y + titleBarHeight, tile.width, std::max(1, tile.height - titleBarHeight)};
  }
} // namespace andromeda
