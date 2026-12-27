// The dock floats off its screen edge, so its surface never overlaps the edge, and hover spread and overflow keep
// the icons inside the output.

#include "config/config_types.h"
#include "shell/dock/dock_geometry.h"
#include "tests/test_check.h"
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
    const ShellConfig::ShadowConfig shadow;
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
    const ShellConfig::ShadowConfig shadow;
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

int main() {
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
    ShellConfig::ShadowConfig shadow;
    shadow.direction = ShadowDirection::Center;
    TEST_CHECK(
        shell::dock::computeSurfaceGeometry(top, shadow, kItemCount, false, 1920, 1080).surfaceH
        == shell::dock::computeSurfaceGeometry(bottom, shadow, kItemCount, false, 1920, 1080).surfaceH
    );
  }

  // Overflowing docks stop at the output ends so their item viewport can scroll.
  for (const DockEdge edge : kEdges) {
    const DockSettings cfg = dockAt(edge);
    const ShellConfig::ShadowConfig shadow;
    const auto geometry = shell::dock::computeSurfaceGeometry(
        cfg, shadow, 100, false, /*outputLogicalWidth=*/800, /*outputLogicalHeight=*/600
    );
    const std::uint32_t expectedLength = shell::dock::isVerticalEdge(edge) ? 600U : 800U;
    const std::uint32_t actualLength = shell::dock::isVerticalEdge(edge) ? geometry.surfaceH : geometry.surfaceW;
    TEST_CHECK(actualLength == expectedLength);
  }

  return 0;
}
