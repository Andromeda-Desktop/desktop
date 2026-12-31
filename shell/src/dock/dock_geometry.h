#pragma once

#include "dock/dock_settings.h"
#include "ui/shadow_style.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

struct InputRect;
struct LayerSurfaceConfig;

namespace shell::dock {

  struct DockPanelGeometry {
    float panelX = 0.0F;
    float panelY = 0.0F;
    float panelW = 0.0F;
    float panelH = 0.0F;
  };

  struct DockSurfaceGeometry {
    std::uint32_t surfaceW = 0;
    std::uint32_t surfaceH = 0;
    std::int32_t marginTop = 0;
    std::int32_t marginRight = 0;
    std::int32_t marginBottom = 0;
    std::int32_t marginLeft = 0;
    std::int32_t exclusiveZone = 0;
  };

  [[nodiscard]] std::int32_t dockPadding(const DockSettings& cfg) noexcept;
  [[nodiscard]] std::int32_t dockItemSpacing(const DockSettings& cfg) noexcept;
  [[nodiscard]] std::int32_t dockMarginEdge(const DockSettings& cfg) noexcept;
  [[nodiscard]] float dockCornerRadius(const DockSettings& cfg);

  [[nodiscard]] std::uint32_t positionToAnchor(DockEdge edge);
  [[nodiscard]] bool isVerticalEdge(DockEdge edge);
  void shiftAlongEdge(DockEdge edge, float& x, float& y, float amount);
  // The built-in component.dock.icon: the icon size the dock's glyph, lens and badge tokens are drawn at. A theme's or
  // the user's dock.icon writes the live token, so ratios divide by this, never by the live token.
  [[nodiscard]] float designIconSize();
  // Main-axis cell of a launcher or trash glyph: the glyph's own size, so its gaps equal the gaps between app icons.
  [[nodiscard]] std::int32_t dockGlyphCellSize(const DockSettings& cfg);
  // itemCount counts every cell; glyphCells of them are dockGlyphCellSize long instead of an icon cell.
  [[nodiscard]] std::int32_t dockContentSize(
      const DockSettings& cfg, std::size_t itemCount, std::size_t separators = 0, std::size_t glyphCells = 0
  );
  [[nodiscard]] std::int32_t dockThickness(const DockSettings& cfg);
  // Extra cross-axis surface padding so magnified icons (and badges) are not clipped.
  [[nodiscard]] std::int32_t dockHoverZoomCrossPad(const DockSettings& cfg);
  // Extra main-axis end padding for magnified icon/badge overhang past the pill ends.
  [[nodiscard]] std::int32_t dockHoverZoomMainPad(const DockSettings& cfg);
  // The largest icon size from restIconSize down to component.dock.icon_min whose row and zoom room fit outputLength
  // inside marginEdge per end; past that floor the row scrolls.
  [[nodiscard]] std::int32_t dockFitIconSize(
      const DockSettings& cfg, std::int32_t restIconSize, std::size_t itemCount, std::size_t separators,
      std::size_t glyphCells, std::int32_t outputLength
  );
  // True when `next` differs from `current` in no field that needs a new surface or scene. The compositor blur, the
  // border and the pinned apps apply to a live dock, so a change in only those is not a surface change.
  // current.iconSize is the configured size, not the fitted one.
  [[nodiscard]] bool dockSurfaceFieldsEqual(const DockSettings& current, const DockSettings& next);
  // How large an icon is drawn while the pointer is at `pointerMain`: `peak` right under it, falling to 1 over one and a
  // half pitches. The dock and its pill in the bar share it.
  [[nodiscard]] float hoverZoomScale(float pointerMain, float itemCenterMain, float itemPitch, float peak);
  // Main-axis offsets of icons drawn at `scales` (1 = rest) so no two grown icons overlap: each moves by the growth of
  // the icons before it plus half its own; the largest stays put and the rest spread out on both sides. sizes[i] is
  // icon i's rest main-axis size.
  [[nodiscard]] std::vector<float> hoverSpreadOffsets(const std::vector<float>& scales, const std::vector<float>& sizes);
  struct MainSpan {
    float start = 0.0F;
    float end = 0.0F;
  };
  // The lens behind an icon drawn at `icon`: it keeps round it, its inset growing with it.
  [[nodiscard]] MainSpan lensAround(MainSpan icon, float restSize, float restInset);
  [[nodiscard]] std::size_t dockLauncherButtonCount(DockLauncherPosition position);
  [[nodiscard]] std::size_t dockLauncherButtonCount(const DockSettings& cfg);
  // Cells drawn as a glyph (launcher without a custom image, trash), which use dockGlyphCellSize.
  [[nodiscard]] std::size_t dockGlyphCells(const DockSettings& cfg, std::size_t trashCells);
  // `fractionalScale` marks an output whose scale is not an integer: a flush dock overlaps the
  // screen edge by a logical pixel there, because the compositor can otherwise round the edge a
  // device pixel short and leave a gap.
  [[nodiscard]] DockSurfaceGeometry computeSurfaceGeometry(
      const DockSettings& cfg, const ShadowStyle&shadow, std::size_t itemCount, bool fractionalScale,
      std::int32_t outputLogicalWidth, std::int32_t outputLogicalHeight, std::size_t separators = 0,
      std::size_t glyphCells = 0
  );
  // Stands the dock `barDepth` in from its edge, past the bars there that reserve nothing. A dock that stays moves its
  // surface in. One that hides keeps its surface on the screen's edge and grows it: a pointer pushed against the edge
  // brings the dock, and keeps it on the way from there to its pill.
  void standPastBars(DockSurfaceGeometry& geometry, const DockSettings& cfg, std::int32_t barDepth);

  // `barDepth` as for standPastBars. Adds main-axis item headroom so opening/closing a few unpinned apps does not
  // resize the Wayland surface and reallocate its EGL buffers.
  [[nodiscard]] DockSurfaceGeometry dockBufferedSurfaceGeometry(
      const DockSettings& cfg, const ShadowStyle& shadow, std::size_t itemCount, std::uint32_t currentSurfaceMain,
      bool fractionalScale, std::int32_t outputLogicalWidth, std::int32_t outputLogicalHeight,
      std::size_t separators = 0, std::size_t glyphCells = 0, std::int32_t barDepth = 0
  );

  // `barDepth` as for standPastBars.
  [[nodiscard]] LayerSurfaceConfig makeLayerSurfaceConfig(
      const DockSettings& cfg, const ShadowStyle&shadow, std::size_t itemCount, bool fractionalScale,
      std::int32_t outputLogicalWidth, std::int32_t outputLogicalHeight,
      std::size_t separators = 0, std::size_t glyphCells = 0, std::int32_t barDepth = 0
  );
  [[nodiscard]] DockPanelGeometry
  computePanelGeometry(
      const DockSettings& cfg, const ShadowStyle& shadow, float surfaceW, float surfaceH,
      std::int32_t barDepth = 0, float contentMainSize = 0.0F
  );
  [[nodiscard]] std::pair<float, float> computeHiddenSlideDelta(
      const DockSettings& cfg, const ShadowStyle&shadow, float surfaceW, float surfaceH,
      const DockPanelGeometry& panel
  );
  [[nodiscard]] std::vector<InputRect> computeInputRegion(
      const DockSettings& cfg, const DockPanelGeometry& panel, int surfaceW, int surfaceH, bool hidden,
      bool fractionalScale
  );

} // namespace shell::dock
