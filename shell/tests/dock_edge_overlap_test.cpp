// The dock floats off its screen edge, so its surface never overlaps the edge, and hover spread and overflow keep
// the icons inside the output.

#include "config/config_types.h"
#include "dock/dock_geometry.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/shadow_style.h"
#include "wayland/surface.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <random>
#include <vector>

namespace {

  constexpr std::size_t kItemCount = 4;

  DockSettings dockAt(DockEdge edge) {
    DockSettings cfg;
    cfg.position = edge;
    return cfg;
  }

  shell::dock::DockSurfaceGeometry geometryFor(const DockSettings& cfg, bool fractionalScale) {
    const ShadowStyle shadow;
    return shell::dock::computeSurfaceGeometry(cfg, shadow, kItemCount, fractionalScale, 1920, 1080);
  }

  int edgeMargin(const shell::dock::DockSurfaceGeometry& geometry, DockEdge edge) {
    switch (edge) {
    case DockEdge::Bottom:
      return geometry.marginBottom;
    case DockEdge::Top:
      return geometry.marginTop;
    case DockEdge::Left:
      return geometry.marginLeft;
    case DockEdge::Right:
      return geometry.marginRight;
    }
    return 0;
  }

  float panelGap(const DockSettings& cfg, DockEdge edge) {
    const auto surface = geometryFor(cfg, /*fractionalScale=*/false);
    const ShadowStyle shadow;
    const auto panel = shell::dock::computePanelGeometry(
        cfg, shadow, static_cast<float>(surface.surfaceW), static_cast<float>(surface.surfaceH)
    );
    switch (edge) {
    case DockEdge::Bottom:
      return static_cast<float>(surface.surfaceH) - panel.panelY - panel.panelH;
    case DockEdge::Top:
      return panel.panelY;
    case DockEdge::Left:
      return panel.panelX;
    case DockEdge::Right:
      return static_cast<float>(surface.surfaceW) - panel.panelX - panel.panelW;
    }
    return -1.0F;
  }

} // namespace

namespace {

  // Random hover scales (1 to 2.5, any shape): no two drawn icons come closer than at rest, and a tiny scale change
  // (the pointer moving one step, even across an icon boundary) moves no icon by more than a tiny amount.
  void checkHoverSpreadNeverOverlaps() {
    constexpr float kIcon = 48.0F;
    constexpr float kGlyph = 38.0F;
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> scale(1.0F, 2.5F);
    std::uniform_int_distribution<std::size_t> count(1, 12);
    std::bernoulli_distribution glyphSlot(0.25);
    for (int run = 0; run < 2000; ++run) {
      std::vector<float> scales(count(rng));
      std::vector<float> sizes(scales.size());
      for (std::size_t i = 0; i < scales.size(); ++i) {
        scales[i] = scale(rng);
        sizes[i] = glyphSlot(rng) ? kGlyph : kIcon;
      }
      const std::vector<float> offsets = shell::dock::hoverSpreadOffsets(scales, sizes);
      TEST_CHECK(offsets.size() == scales.size());
      constexpr float kStep = 0.001F;
      std::vector<float> nudged = scales;
      nudged[run % nudged.size()] += kStep;
      const std::vector<float> moved = shell::dock::hoverSpreadOffsets(nudged, sizes);
      for (std::size_t i = 0; i < scales.size(); ++i) {
        TEST_CHECK(std::abs(moved[i] - offsets[i]) <= kIcon * kStep * static_cast<float>(scales.size()));
      }
      // Cells sit side by side at rest, so grown neighbours must part by half of each one's growth.
      for (std::size_t i = 1; i < scales.size(); ++i) {
        const float growth = (sizes[i - 1] * (scales[i - 1] - 1.0F) + sizes[i] * (scales[i] - 1.0F)) * 0.5F;
        TEST_CHECK(offsets[i] - offsets[i - 1] - growth >= -0.01F);
      }
    }
    // The pointer halfway between two icons: either one may be the larger by a hair.
    const std::vector<float> sizes(4, kIcon);
    const std::vector<float> leftAhead = shell::dock::hoverSpreadOffsets({1.0F, 1.801F, 1.8F, 1.0F}, sizes);
    const std::vector<float> rightAhead = shell::dock::hoverSpreadOffsets({1.0F, 1.8F, 1.801F, 1.0F}, sizes);
    for (std::size_t i = 0; i < leftAhead.size(); ++i) {
      TEST_CHECK(std::abs(leftAhead[i] - rightAhead[i]) <= 0.5F);
    }
  }

} // namespace

TEST_MAIN(dock_edge_overlap) {
  checkHoverSpreadNeverOverlaps();
  constexpr DockEdge kEdges[] = {DockEdge::Bottom, DockEdge::Top, DockEdge::Left, DockEdge::Right};

  for (const DockEdge edge : kEdges) {
    const DockSettings cfg = dockAt(edge);
    TEST_CHECK(edgeMargin(geometryFor(cfg, /*fractionalScale=*/true), edge) >= 0);
  }

  // Magnification reserves surface space away from the screen edge, so the panel stays where it rests.
  for (const DockEdge edge : kEdges) {
    DockSettings cfg = dockAt(edge);
    cfg.magnification = false;
    const float rest = panelGap(cfg, edge);
    cfg.magnification = true;
    cfg.magnificationScale = 1.45F;
    TEST_CHECK(panelGap(cfg, edge) == rest);
  }

  {
    DockSettings top = dockAt(DockEdge::Top);
    top.magnification = true;
    DockSettings bottom = top;
    bottom.position = DockEdge::Bottom;
    ShadowStyle shadow;
    shadow.direction = ShadowDirection::Center;
    TEST_CHECK(
        shell::dock::computeSurfaceGeometry(top, shadow, kItemCount, false, 1920, 1080).surfaceH
        == shell::dock::computeSurfaceGeometry(bottom, shadow, kItemCount, false, 1920, 1080).surfaceH
    );
  }

  // Overflowing docks stop at the output ends so their item viewport can scroll.
  for (const DockEdge edge : kEdges) {
    const DockSettings cfg = dockAt(edge);
    const ShadowStyle shadow;
    const auto geometry = shell::dock::computeSurfaceGeometry(
        cfg, shadow, 100, false, /*outputLogicalWidth=*/800, /*outputLogicalHeight=*/600
    );
    const std::uint32_t expectedLength = shell::dock::isVerticalEdge(edge) ? 600U : 800U;
    const std::uint32_t actualLength = shell::dock::isVerticalEdge(edge) ? geometry.surfaceH : geometry.surfaceW;
    TEST_CHECK(actualLength == expectedLength);
  }

  // Buffered surface geometry keeps headroom so opening/closing 1-4 unpinned apps causes zero surface resizes,
  // grows once items exceed headroom, shrinks once excess exceeds hysteresis, and centers the pill cleanly.
  for (const DockEdge edge : {DockEdge::Bottom, DockEdge::Left}) {
    const DockSettings cfg = dockAt(edge);
    const ShadowStyle shadow;
    const bool vert = shell::dock::isVerticalEdge(edge);
    auto mainOf = [vert](const shell::dock::DockSurfaceGeometry& g) { return vert ? g.surfaceH : g.surfaceW; };

    const auto initial = shell::dock::dockBufferedSurfaceGeometry(cfg, shadow, 5, 0, false, 1920, 1080);
    const auto exact5 = shell::dock::computeSurfaceGeometry(cfg, shadow, 5, false, 1920, 1080);
    TEST_CHECK(mainOf(initial) > mainOf(exact5));

    // Adding 1..4 items keeps the exact same surface dimension (no resize).
    for (std::size_t items = 5; items <= 9; ++items) {
      const auto next =
          shell::dock::dockBufferedSurfaceGeometry(cfg, shadow, items, mainOf(initial), false, 1920, 1080);
      TEST_CHECK(mainOf(next) == mainOf(initial));
    }

    // Adding a 5th unpinned item grows the surface with fresh headroom.
    const auto grown = shell::dock::dockBufferedSurfaceGeometry(cfg, shadow, 10, mainOf(initial), false, 1920, 1080);
    TEST_CHECK(mainOf(grown) > mainOf(initial));

    // Dropping back to 5 items from 10+4 headroom exceeds shrink hysteresis and shrinks back.
    const auto shrunk = shell::dock::dockBufferedSurfaceGeometry(cfg, shadow, 5, mainOf(grown), false, 1920, 1080);
    TEST_CHECK(mainOf(shrunk) == mainOf(initial));

    // Centered pill inside a larger buffered surface has exact dockContentSize and symmetric margins.
    ShadowStyle centeredShadow;
    centeredShadow.direction = ShadowDirection::Center;
    const auto centeredSurface =
        shell::dock::dockBufferedSurfaceGeometry(cfg, centeredShadow, 5, 0, false, 1920, 1080);
    const auto contentMain = static_cast<float>(shell::dock::dockContentSize(cfg, 5));
    const auto panel = shell::dock::computePanelGeometry(
        cfg, centeredShadow, static_cast<float>(centeredSurface.surfaceW),
        static_cast<float>(centeredSurface.surfaceH), 0, contentMain
    );
    const float actualMain = vert ? panel.panelH : panel.panelW;
    TEST_CHECK(std::abs(actualMain - contentMain) < 0.01F);
    const float startGap = vert ? panel.panelY : panel.panelX;
    const float endGap =
        vert ? static_cast<float>(centeredSurface.surfaceH) - panel.panelY - panel.panelH
             : static_cast<float>(centeredSurface.surfaceW) - panel.panelX - panel.panelW;
    TEST_CHECK(std::abs(startGap - endGap) <= 1.0F);
  }

  return 0;
}
