#include "dock/dock_geometry.h"

#include "design_token_slots.h"
#include "tokens/badge.h"
#include "tokens/dock.h"
#include "ui/style.h"
#include "ui/surface_shadow.h"
#include "wayland/layer_surface.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>

namespace shell::dock {
  namespace {

    constexpr std::int32_t kCellPad = 0; // keep in sync with dock_items.cpp
    constexpr std::int32_t kAutoHideTriggerPx = 2;
    // A non-integer output scale can round the flush edge a device pixel short of the output and
    // leave a visible gap. One logical pixel of overlap covers it. At integer scales the edge
    // lands exactly, and the same overlap would only clip the panel's own bottom row.
    constexpr std::int32_t kScreenEdgeOverlapPx = 1;
    constexpr float kAutoHideSlideExtraPx = 16.0F;
    // Keep in sync with dock_items instance-count badge geometry.
    TOKENS_LIVE(kBadgeSizeRatio, Tokens::componentBadgeHeight / designIconSize());
    constexpr float kBadgeMinSize = 16.0F;
    // Badge hangs past its icon corner by this fraction of its diameter.
    TOKENS_LIVE(kBadgeCornerOverhang, Tokens::componentBadgeOverhang / Tokens::componentBadgeHeight);

    [[nodiscard]] int dockAutoHideEdgeGutter(const DockSettings& cfg) noexcept {
      const std::int32_t mEdge = dockMarginEdge(cfg);
      if (shell::chromeReservesEdge(cfg.hide) || mEdge <= 0) {
        return 0;
      }
      return mEdge;
    }

    [[nodiscard]] std::int32_t dockScreenEdgeOverlap(const DockSettings& cfg, bool fractionalScale) noexcept {
      const bool flush = dockMarginEdge(cfg) <= 0 && dockAutoHideEdgeGutter(cfg) == 0;
      return flush && fractionalScale ? kScreenEdgeOverlapPx : 0;
    }

    void constrainMainAxisToOutput(
        DockSurfaceGeometry& geometry, const DockSettings& cfg, std::int32_t outputLogicalWidth,
        std::int32_t outputLogicalHeight
    ) {
      const bool vertical = isVerticalEdge(cfg.position);
      const std::int32_t outputLength = vertical ? outputLogicalHeight : outputLogicalWidth;
      if (outputLength <= 0) {
        return;
      }
      const auto maximumLength = static_cast<std::uint32_t>(std::max(1, outputLength));
      if (vertical) {
        geometry.surfaceH = std::min(geometry.surfaceH, maximumLength);
      } else {
        geometry.surfaceW = std::min(geometry.surfaceW, maximumLength);
      }
    }

    [[nodiscard]] float dockHoverZoomPeakScale(const DockSettings& cfg) noexcept {
      if (!cfg.magnification || cfg.magnificationScale <= 1.0F) {
        return 1.0F;
      }
      return std::max(1.0F, cfg.magnificationScale);
    }

    [[nodiscard]] float dockHoverZoomBadgeOverhang(const DockSettings& cfg) noexcept {
      const float peak = dockHoverZoomPeakScale(cfg);
      if (peak <= 1.0F) {
        return 0.0F;
      }
      const float badgeSize = std::max(kBadgeMinSize, static_cast<float>(cfg.iconSize) * kBadgeSizeRatio);
      return badgeSize * kBadgeCornerOverhang * peak;
    }

  } // namespace

  std::int32_t dockPadding(const DockSettings& cfg) noexcept {
    return static_cast<std::int32_t>(std::lround(Tokens::componentDockPadding * cfg.scale));
  }

  std::int32_t dockItemSpacing(const DockSettings& cfg) noexcept {
    return static_cast<std::int32_t>(std::lround(Tokens::componentDockGap * cfg.scale));
  }

  std::int32_t dockMarginEdge(const DockSettings& cfg) noexcept {
    return static_cast<std::int32_t>(std::lround(Tokens::spaceChromeGap * cfg.scale));
  }

  float dockCornerRadius(const DockSettings& cfg) { return Style::scaledRadius(static_cast<float>(cfg.radius)); }

  std::uint32_t positionToAnchor(DockEdge edge) {
    if (edge == DockEdge::Top) {
      return LayerShellAnchor::Top;
    }
    if (edge == DockEdge::Left) {
      return LayerShellAnchor::Left;
    }
    if (edge == DockEdge::Right) {
      return LayerShellAnchor::Right;
    }
    return LayerShellAnchor::Bottom;
  }

  bool isVerticalEdge(DockEdge edge) { return edge == DockEdge::Left || edge == DockEdge::Right; }

  void shiftAlongEdge(DockEdge edge, float& x, float& y, float amount) {
    switch (edge) {
    case DockEdge::Bottom:
      y += amount;
      break;
    case DockEdge::Top:
      y -= amount;
      break;
    case DockEdge::Left:
      x -= amount;
      break;
    case DockEdge::Right:
      x += amount;
      break;
    }
  }

  float designIconSize() {
    static const auto size = static_cast<float>(
        std::ranges::find(Tokens::slots(), std::string_view("component.dock.icon"), &Tokens::Slot::path)->number
    );
    return size;
  }

  std::int32_t dockGlyphCellSize(const DockSettings& cfg) {
    return static_cast<std::int32_t>(
        std::lround(static_cast<float>(cfg.iconSize) * Tokens::componentDockGlyph / designIconSize())
    );
  }

  std::int32_t dockContentSize(
      const DockSettings& cfg, std::size_t itemCount, std::size_t separators, std::size_t glyphCells
  ) {
    const auto n = static_cast<std::int32_t>(itemCount);
    const std::int32_t cellSize = cfg.iconSize + kCellPad * 2;
    const std::int32_t mainPad = dockPadding(cfg);
    if (n == 0) {
      return cellSize + mainPad * 2;
    }
    const std::int32_t spacing = dockItemSpacing(cfg);
    const auto sepSize = static_cast<std::int32_t>(separators) * (1 + spacing);
    const auto glyphShrink = static_cast<std::int32_t>(glyphCells) * (cellSize - dockGlyphCellSize(cfg));
    return n * cellSize - glyphShrink + std::max(0, n - 1) * spacing + sepSize + mainPad * 2;
  }

  std::int32_t dockThickness(const DockSettings& cfg) { return cfg.iconSize + kCellPad * 2 + dockPadding(cfg) * 2; }

  std::int32_t dockHoverZoomCrossPad(const DockSettings& cfg) {
    const float peak = dockHoverZoomPeakScale(cfg);
    if (peak <= 1.0F) {
      return 0;
    }
    // Icons grow fully away from the screen edge (shiftAlongEdge), not half-and-half.
    const float iconGrowth = static_cast<float>(cfg.iconSize) * (peak - 1.0F);
    const float extra = iconGrowth + dockHoverZoomBadgeOverhang(cfg);
    return static_cast<std::int32_t>(std::ceil(extra + static_cast<float>(kCellPad)));
  }

  float hoverZoomScale(float pointerMain, float itemCenterMain, float itemPitch, float peak) {
    if (peak <= 1.0F) {
      return 1.0F;
    }
    constexpr float kReach = 1.5F; // pitches
    const float distance = std::abs(pointerMain - itemCenterMain);
    const float reach = itemPitch * kReach;
    if (distance >= reach) {
      return 1.0F;
    }
    // Squared cosine keeps the center pop but drops neighbors toward rest scale faster.
    const float cosine = std::cos(distance / reach * std::numbers::pi_v<float> * 0.5F);
    return 1.0F + (peak - 1.0F) * cosine * cosine;
  }

  std::vector<float> hoverSpreadOffsets(const std::vector<float>& scales, const std::vector<float>& sizes) {
    std::vector<float> offsets(scales.size(), 0.0F);
    float before = 0.0F;
    float weightSum = 0.0F;
    float weightedOffset = 0.0F;
    for (std::size_t index = 0; index < scales.size(); ++index) {
      const float growth = std::max(0.0F, scales[index] - 1.0F);
      const float extra = sizes[index] * growth;
      offsets[index] = before + extra * 0.5F;
      before += extra;
      weightSum += growth;
      weightedOffset += growth * offsets[index];
    }
    // Anchored on the growth-weighted centre, not the largest icon: the anchor stays continuous as the pointer
    // crosses from one icon to the next, so the dock never jumps sideways.
    const float anchor = weightSum > 0.0F ? weightedOffset / weightSum : 0.0F;
    for (float& offset : offsets) {
      offset -= anchor;
    }
    return offsets;
  }

  MainSpan lensAround(MainSpan icon, float restSize, float restInset) {
    const float inset = restSize > 0.0F ? restInset * (icon.end - icon.start) / restSize : restInset;
    return {icon.start - inset, icon.end + inset};
  }

  std::int32_t dockHoverZoomMainPad(const DockSettings& cfg) {
    const float peak = dockHoverZoomPeakScale(cfg);
    if (peak <= 1.0F) {
      return 0;
    }
    const float halfIconGrowth = static_cast<float>(cfg.iconSize) * (peak - 1.0F) * 0.5F;
    const float extra = halfIconGrowth + dockHoverZoomBadgeOverhang(cfg);
    return static_cast<std::int32_t>(std::ceil(extra));
  }

  std::int32_t dockFitIconSize(
      const DockSettings& cfg, std::int32_t restIconSize, std::size_t itemCount, std::size_t separators,
      std::size_t glyphCells, std::int32_t outputLength
  ) {
    const auto floor =
        std::min(restIconSize, static_cast<std::int32_t>(std::lround(Tokens::componentDockIconMin * cfg.scale)));
    const std::int32_t available = outputLength - dockMarginEdge(cfg) * 2;
    DockSettings probe = cfg;
    for (std::int32_t size = restIconSize; size > floor; --size) {
      probe.iconSize = size;
      if (dockContentSize(probe, itemCount, separators, glyphCells) + dockHoverZoomMainPad(probe) * 2 <= available) {
        return size;
      }
    }
    return outputLength > 0 ? floor : restIconSize;
  }

  std::size_t dockLauncherButtonCount(DockLauncherPosition position) {
    return position == DockLauncherPosition::Start || position == DockLauncherPosition::End ? 1U : 0U;
  }

  std::size_t dockLauncherButtonCount(const DockSettings& cfg) { return dockLauncherButtonCount(cfg.launcherPosition); }

  std::size_t dockGlyphCells(const DockSettings& cfg, std::size_t trashCells) {
    return dockLauncherButtonCount(cfg) + trashCells;
  }

  DockSurfaceGeometry computeSurfaceGeometry(
      const DockSettings& cfg, const ShadowStyle&shadow, std::size_t itemCount, bool fractionalScale,
      std::int32_t outputLogicalWidth, std::int32_t outputLogicalHeight, std::size_t separators, std::size_t glyphCells
  ) {
    const DockEdge edge = cfg.position;
    const bool vertical = isVerticalEdge(edge);
    const auto sb = ui::surface_shadow::bleed(true, shadow);
    const auto panelW = dockContentSize(cfg, itemCount, separators, glyphCells);
    const auto panelH = dockThickness(cfg);
    const std::int32_t zoomPad = dockHoverZoomCrossPad(cfg);
    const std::int32_t mainPad = dockHoverZoomMainPad(cfg);
    const bool isBottom = edge == DockEdge::Bottom;
    const bool isRight = edge == DockEdge::Right;
    const std::int32_t mEdge = dockMarginEdge(cfg);
    const int edgeGutter = dockAutoHideEdgeGutter(cfg);
    const std::int32_t edgeOverlap = dockScreenEdgeOverlap(cfg, fractionalScale);

    DockSurfaceGeometry geometry;
    if (!vertical) {
      geometry.surfaceW = static_cast<std::uint32_t>(panelW + sb.left + sb.right + mainPad * 2);
      if (isBottom) {
        if (edgeGutter > 0) {
          geometry.surfaceH = static_cast<std::uint32_t>(sb.up + panelH + edgeGutter + zoomPad);
        } else {
          geometry.marginBottom = mEdge <= 0 ? -edgeOverlap : std::max(0, mEdge - sb.down);
          geometry.surfaceH = static_cast<std::uint32_t>(sb.up + panelH + std::min(mEdge, sb.down) + zoomPad);
        }
        geometry.exclusiveZone = shell::chromeReservesEdge(cfg.hide) ? (panelH + std::min(mEdge, sb.down)) : 0;
      } else {
        if (edgeGutter > 0) {
          geometry.surfaceH = static_cast<std::uint32_t>(sb.down + panelH + edgeGutter + zoomPad);
        } else {
          geometry.marginTop = mEdge <= 0 ? -edgeOverlap : std::max(0, mEdge - sb.up);
          geometry.surfaceH = static_cast<std::uint32_t>(std::min(mEdge, sb.up) + panelH + sb.down + zoomPad);
        }
        geometry.exclusiveZone = shell::chromeReservesEdge(cfg.hide) ? (std::min(mEdge, sb.up) + panelH) : 0;
      }
      constrainMainAxisToOutput(geometry, cfg, outputLogicalWidth, outputLogicalHeight);
      return geometry;
    }

    geometry.surfaceH = static_cast<std::uint32_t>(panelW + sb.up + sb.down + mainPad * 2);
    if (isRight) {
      if (edgeGutter > 0) {
        geometry.surfaceW = static_cast<std::uint32_t>(sb.left + panelH + edgeGutter + zoomPad);
      } else {
        geometry.marginRight = mEdge <= 0 ? -edgeOverlap : std::max(0, mEdge - sb.right);
        geometry.surfaceW = static_cast<std::uint32_t>(sb.left + panelH + std::min(mEdge, sb.right) + zoomPad);
      }
      geometry.exclusiveZone = shell::chromeReservesEdge(cfg.hide) ? (panelH + std::min(mEdge, sb.right)) : 0;
    } else {
      if (edgeGutter > 0) {
        geometry.surfaceW = static_cast<std::uint32_t>(sb.right + panelH + edgeGutter + zoomPad);
      } else {
        geometry.marginLeft = mEdge <= 0 ? -edgeOverlap : std::max(0, mEdge - sb.left);
        geometry.surfaceW = static_cast<std::uint32_t>(std::min(mEdge, sb.left) + panelH + sb.right + zoomPad);
      }
      geometry.exclusiveZone = shell::chromeReservesEdge(cfg.hide) ? (std::min(mEdge, sb.left) + panelH) : 0;
    }
    constrainMainAxisToOutput(geometry, cfg, outputLogicalWidth, outputLogicalHeight);
    return geometry;
  }

  void standPastBars(DockSurfaceGeometry& geometry, const DockSettings& cfg, std::int32_t barDepth) {
    if (!shell::chromeReservesEdge(cfg.hide)) {
      (isVerticalEdge(cfg.position) ? geometry.surfaceW : geometry.surfaceH) += static_cast<std::uint32_t>(barDepth);
      return;
    }
    switch (cfg.position) {
    case DockEdge::Top:
      geometry.marginTop += barDepth;
      break;
    case DockEdge::Bottom:
      geometry.marginBottom += barDepth;
      break;
    case DockEdge::Left:
      geometry.marginLeft += barDepth;
      break;
    case DockEdge::Right:
      geometry.marginRight += barDepth;
      break;
    }
  }

  DockSurfaceGeometry dockBufferedSurfaceGeometry(
      const DockSettings& cfg, const ShadowStyle& shadow, std::size_t itemCount, std::uint32_t currentSurfaceMain,
      bool fractionalScale, std::int32_t outputLogicalWidth, std::int32_t outputLogicalHeight,
      std::size_t separators, std::size_t glyphCells, std::int32_t barDepth
  ) {
    constexpr std::size_t kHeadroomItems = 4;
    const bool vertical = isVerticalEdge(cfg.position);
    auto mainOf = [vertical](const DockSurfaceGeometry& g) -> std::uint32_t {
      return vertical ? g.surfaceH : g.surfaceW;
    };
    auto setMain = [vertical](DockSurfaceGeometry& g, std::uint32_t value) {
      if (vertical) {
        g.surfaceH = value;
      } else {
        g.surfaceW = value;
      }
    };

    auto exact = computeSurfaceGeometry(
        cfg, shadow, itemCount, fractionalScale, outputLogicalWidth, outputLogicalHeight, separators, glyphCells
    );
    standPastBars(exact, cfg, barDepth);

    auto buffered = computeSurfaceGeometry(
        cfg, shadow, itemCount + kHeadroomItems, fractionalScale, outputLogicalWidth, outputLogicalHeight, separators,
        glyphCells
    );
    standPastBars(buffered, cfg, barDepth);

    if (currentSurfaceMain == 0 || mainOf(exact) > currentSurfaceMain) {
      return buffered;
    }

    auto shrinkLimit = computeSurfaceGeometry(
        cfg, shadow, itemCount + kHeadroomItems * 2, fractionalScale, outputLogicalWidth, outputLogicalHeight,
        separators, glyphCells
    );
    standPastBars(shrinkLimit, cfg, barDepth);
    if (currentSurfaceMain > mainOf(shrinkLimit)) {
      return buffered;
    }

    setMain(exact, currentSurfaceMain);
    return exact;
  }

  LayerSurfaceConfig makeLayerSurfaceConfig(
      const DockSettings& cfg, const ShadowStyle& shadow, std::size_t itemCount, bool fractionalScale,
      std::int32_t outputLogicalWidth, std::int32_t outputLogicalHeight, std::size_t separators, std::size_t glyphCells,
      std::int32_t barDepth
  ) {
    const auto geometry = dockBufferedSurfaceGeometry(
        cfg, shadow, itemCount, 0, fractionalScale, outputLogicalWidth, outputLogicalHeight, separators, glyphCells,
        barDepth
    );
    return LayerSurfaceConfig{
        .nameSpace = "andromeda-dock",
        .layer = LayerShellLayer::Top,
        .anchor = positionToAnchor(cfg.position),
        .width = geometry.surfaceW,
        .height = geometry.surfaceH,
        .exclusiveZone = geometry.exclusiveZone,
        .marginTop = geometry.marginTop,
        .marginRight = geometry.marginRight,
        .marginBottom = geometry.marginBottom,
        .marginLeft = geometry.marginLeft,
        .defaultWidth = geometry.surfaceW,
        .defaultHeight = geometry.surfaceH,
    };
  }

  DockPanelGeometry
  computePanelGeometry(
      const DockSettings& cfg, const ShadowStyle& shadow, float surfaceW, float surfaceH,
      std::int32_t barDepth, float contentMainSize
  ) {
    const DockEdge edge = cfg.position;
    const bool vertical = isVerticalEdge(edge);
    const auto sb = ui::surface_shadow::bleed(true, shadow);
    const auto bleedL = static_cast<float>(sb.left);
    const auto bleedR = static_cast<float>(sb.right);
    const auto bleedU = static_cast<float>(sb.up);
    const auto bleedD = static_cast<float>(sb.down);
    const auto mEdge = static_cast<float>(dockMarginEdge(cfg));
    const bool isBottom = edge == DockEdge::Bottom;
    const bool isRight = edge == DockEdge::Right;
    const auto panelThickness = static_cast<float>(dockThickness(cfg));
    const auto mainPad = static_cast<float>(dockHoverZoomMainPad(cfg));
    // The surface of a dock that hides reaches the screen's edge past the bars (standPastBars).
    const float past = shell::chromeReservesEdge(cfg.hide) ? 0.0F : static_cast<float>(barDepth);

    if (!vertical) {
      float y = isBottom ? surfaceH - std::min(mEdge, bleedD) - panelThickness : std::min(mEdge, bleedU);
      if (const int gutter = dockAutoHideEdgeGutter(cfg); gutter > 0) {
        if (isBottom) {
          y = surfaceH - static_cast<float>(gutter) - panelThickness;
        } else {
          y = static_cast<float>(gutter);
        }
      }
      const float maxPanelW = std::max(0.0F, surfaceW - bleedL - bleedR - mainPad * 2.0F);
      const float panelW = contentMainSize > 0.0F ? std::min(maxPanelW, contentMainSize) : maxPanelW;
      const float panelX =
          contentMainSize > 0.0F ? bleedL + mainPad + std::round((maxPanelW - panelW) * 0.5F) : bleedL + mainPad;
      return DockPanelGeometry{
          .panelX = panelX,
          .panelY = isBottom ? y - past : y + past,
          .panelW = panelW,
          .panelH = panelThickness,
      };
    }

    float x = isRight ? surfaceW - std::min(mEdge, bleedR) - panelThickness : std::min(mEdge, bleedL);
    if (const int gutter = dockAutoHideEdgeGutter(cfg); gutter > 0) {
      if (isRight) {
        x = surfaceW - static_cast<float>(gutter) - panelThickness;
      } else {
        x = static_cast<float>(gutter);
      }
    }
    const float maxPanelH = std::max(0.0F, surfaceH - bleedU - bleedD - mainPad * 2.0F);
    const float panelH = contentMainSize > 0.0F ? std::min(maxPanelH, contentMainSize) : maxPanelH;
    const float panelY =
        contentMainSize > 0.0F ? bleedU + mainPad + std::round((maxPanelH - panelH) * 0.5F) : bleedU + mainPad;
    return DockPanelGeometry{
        .panelX = isRight ? x - past : x + past,
        .panelY = panelY,
        .panelW = panelThickness,
        .panelH = panelH,
    };
  }

  std::pair<float, float> computeHiddenSlideDelta(
      const DockSettings& cfg, const ShadowStyle&shadow, float surfaceW, float surfaceH,
      const DockPanelGeometry& panel
  ) {
    float contentLeft = panel.panelX;
    float contentTop = panel.panelY;
    float contentRight = panel.panelX + panel.panelW;
    float contentBottom = panel.panelY + panel.panelH;
    if (ui::surface_shadow::enabled(true, shadow)) {
      const auto offset = shadowDirectionOffset(shadow.direction);
      const float sx = panel.panelX + static_cast<float>(offset.x);
      const float sy = panel.panelY + static_cast<float>(offset.y);
      contentLeft = std::min(contentLeft, sx);
      contentTop = std::min(contentTop, sy);
      contentRight = std::max(contentRight, sx + panel.panelW);
      contentBottom = std::max(contentBottom, sy + panel.panelH);
    }

    const DockEdge edge = cfg.position;
    if (!isVerticalEdge(edge)) {
      if (edge == DockEdge::Bottom) {
        return {0.0F, (surfaceH - contentTop) + kAutoHideSlideExtraPx};
      }
      return {0.0F, -(contentBottom + kAutoHideSlideExtraPx)};
    }
    if (edge == DockEdge::Right) {
      return {(surfaceW - contentLeft) + kAutoHideSlideExtraPx, 0.0F};
    }
    return {-(contentRight + kAutoHideSlideExtraPx), 0.0F};
  }

  std::vector<InputRect> computeInputRegion(
      const DockSettings& cfg, const DockPanelGeometry& panel, int surfaceW, int surfaceH, bool hidden,
      bool fractionalScale
  ) {
    if (hidden) {
      const DockEdge edge = cfg.position;
      // The part of the surface pushed past the output edge cannot be hovered, so the trigger
      // strip grows by the overlap to keep its on-screen thickness.
      const int trigger = kAutoHideTriggerPx + dockScreenEdgeOverlap(cfg, fractionalScale);
      if (edge == DockEdge::Bottom) {
        return {InputRect{0, surfaceH - trigger, surfaceW, trigger}};
      }
      if (edge == DockEdge::Left) {
        return {InputRect{0, 0, trigger, surfaceH}};
      }
      if (edge == DockEdge::Right) {
        return {InputRect{surfaceW - trigger, 0, trigger, surfaceH}};
      }
      return {InputRect{0, 0, surfaceW, trigger}};
    }

    // The gap between the pill and the screen edge belongs to the dock: a pointer pushed against the edge keeps it.
    int x = static_cast<int>(std::lround(panel.panelX));
    int y = static_cast<int>(std::lround(panel.panelY));
    int w = static_cast<int>(std::lround(panel.panelW));
    int h = static_cast<int>(std::lround(panel.panelH));
    switch (cfg.position) {
    case DockEdge::Bottom:
      h = surfaceH - y;
      break;
    case DockEdge::Top:
      h += y;
      y = 0;
      break;
    case DockEdge::Left:
      w += x;
      x = 0;
      break;
    case DockEdge::Right:
      w = surfaceW - x;
      break;
    }
    return {InputRect{x, y, w, h}};
  }

  bool dockSurfaceFieldsEqual(const DockSettings& current, const DockSettings& next) {
    DockSettings comparable = next;
    comparable.compositorBlur = current.compositorBlur;
    comparable.pinned = current.pinned;
    return comparable == current;
  }

} // namespace shell::dock
