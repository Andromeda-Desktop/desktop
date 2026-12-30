// The auto-hide slide moves the dock panel, with its shadow, off its surface toward the anchored edge, while the
// hidden hover strip stays on that screen edge (docs/architecture-v2.md §7).
#include "bar/hiding_bar_region.h"
#include "config/config_types.h"
#include "dock/dock_geometry.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/shadow_style.h"
#include "wayland/surface.h"

#include <cmath>
#include <cstdint>
#include <string_view>

namespace {

  using shell::dock::DockPanelGeometry;
  using shell::dock::DockSurfaceGeometry;

  struct Rect {
    float x0;
    float y0;
    float x1;
    float y1;
  };

  ShadowDirection shadowToward(DockEdge edge) {
    switch (edge) {
    case DockEdge::Bottom:
      return ShadowDirection::Up;
    case DockEdge::Top:
      return ShadowDirection::Down;
    case DockEdge::Left:
      return ShadowDirection::Right;
    case DockEdge::Right:
      return ShadowDirection::Left;
    }
    return ShadowDirection::Center;
  }

  std::int32_t edgeMargin(const DockSurfaceGeometry& geometry, DockEdge edge) {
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

  // Distance from the rect to the surface side on `edge`; negative once the rect is past that side.
  float gapToEdge(const Rect& r, DockEdge edge, float w, float h) {
    switch (edge) {
    case DockEdge::Bottom:
      return h - r.y1;
    case DockEdge::Top:
      return r.y0;
    case DockEdge::Left:
      return r.x0;
    case DockEdge::Right:
      return w - r.x1;
    }
    return 0.0F;
  }

  bool outsideSurface(const Rect& r, float w, float h) { return r.x1 <= 0.0F || r.y1 <= 0.0F || r.x0 >= w || r.y0 >= h; }

  Rect shifted(const Rect& r, float dx, float dy) { return {r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy}; }

  void checkDock(DockEdge edge, std::int32_t iconSize) {
    DockSettings cfg;
    cfg.position = edge;
    cfg.iconSize = iconSize;
    const std::int32_t marginEdge = shell::dock::dockMarginEdge(cfg);
    cfg.hide = shell::ChromeHiding::Always;
    ShadowStyle shadow;
    shadow.direction = shadowToward(edge);

    const DockSurfaceGeometry surface = shell::dock::computeSurfaceGeometry(cfg, shadow, 5, false, 1920, 1080);
    const auto w = static_cast<float>(surface.surfaceW);
    const auto h = static_cast<float>(surface.surfaceH);
    const DockPanelGeometry panel = shell::dock::computePanelGeometry(cfg, shadow, w, h);
    const Rect shown{panel.panelX, panel.panelY, panel.panelX + panel.panelW, panel.panelY + panel.panelH};

    // An auto-hide dock's surface sits on the screen edge, so its hover strip is reachable; a margin floats the panel.
    TEST_CHECK(edgeMargin(surface, edge) == 0);
    TEST_CHECK(std::abs(gapToEdge(shown, edge, w, h) - static_cast<float>(marginEdge)) < 0.5F);

    const auto [dx, dy] = shell::dock::computeHiddenSlideDelta(cfg, shadow, w, h, panel);
    const bool vertical = shell::dock::isVerticalEdge(edge);
    TEST_CHECK(vertical ? dy == 0.0F : dx == 0.0F);
    const Rect hidden = shifted(shown, dx, dy);
    TEST_CHECK(outsideSurface(hidden, w, h));
    TEST_CHECK(gapToEdge(hidden, edge, w, h) < 0.0F);
    const auto offset = shadowDirectionOffset(shadow.direction);
    const Rect shadowRect = shifted(hidden, static_cast<float>(offset.x), static_cast<float>(offset.y));
    TEST_CHECK(outsideSurface(shadowRect, w, h));

    const auto strip = shell::dock::computeInputRegion(
        cfg, panel, static_cast<int>(surface.surfaceW), static_cast<int>(surface.surfaceH), true, false
    );
    TEST_CHECK(strip.size() == 1);
    const InputRect s = strip.front();
    const Rect stripRect{
        static_cast<float>(s.x), static_cast<float>(s.y), static_cast<float>(s.x + s.width),
        static_cast<float>(s.y + s.height)
    };
    TEST_CHECK(s.width > 0 && s.height > 0);
    TEST_CHECK(stripRect.x0 >= 0.0F && stripRect.y0 >= 0.0F && stripRect.x1 <= w && stripRect.y1 <= h);
    TEST_CHECK(gapToEdge(stripRect, edge, w, h) == 0.0F);
    TEST_CHECK(vertical ? s.height == static_cast<int>(surface.surfaceH) : s.width == static_cast<int>(surface.surfaceW));
    TEST_CHECK(vertical ? s.width < static_cast<int>(panel.panelW) : s.height < static_cast<int>(panel.panelH));

    const auto shownRegion = shell::dock::computeInputRegion(
        cfg, panel, static_cast<int>(surface.surfaceW), static_cast<int>(surface.surfaceH), false, false
    );
    // A shown dock takes the pointer over its pill and in the gap out to the screen edge.
    TEST_CHECK(shownRegion.size() == 1);
    const auto& r = shownRegion.front();
    const auto sw = static_cast<int>(surface.surfaceW);
    const auto sh = static_cast<int>(surface.surfaceH);
    TEST_CHECK(r.x <= std::lround(panel.panelX) && r.y <= std::lround(panel.panelY));
    TEST_CHECK(r.x + r.width >= std::lround(panel.panelX + panel.panelW));
    TEST_CHECK(r.y + r.height >= std::lround(panel.panelY + panel.panelH));
    TEST_CHECK(
        edge == DockEdge::Bottom ? r.y + r.height == sh
        : edge == DockEdge::Top  ? r.y == 0
        : edge == DockEdge::Left ? r.x == 0
                                 : r.x + r.width == sw
    );
  }

  // Beside a bar on its edge that hides too, the dock rests past the bar, and the pointer that is pushed against the
  // screen's edge brings it and finds the bar or the dock at every step from there to the pill.
  void checkDockPastHidingBar(DockEdge edge, std::string_view barEdge) {
    constexpr std::int32_t kBarDepth = 40; // a gap of 8 and an island of 32
    constexpr float kLength = 1920.0F;
    DockSettings cfg;
    cfg.position = edge;
    const ShadowStyle shadow;
    const bool vertical = shell::dock::isVerticalEdge(edge);
    const auto gapOnScreen = [&](std::int32_t depth) {
      DockSurfaceGeometry surface = shell::dock::computeSurfaceGeometry(cfg, shadow, 5, false, 1920, 1080);
      shell::dock::standPastBars(surface, cfg, depth);
      const auto w = static_cast<float>(surface.surfaceW);
      const auto h = static_cast<float>(surface.surfaceH);
      const DockPanelGeometry panel = shell::dock::computePanelGeometry(cfg, shadow, w, h, depth);
      const Rect pill{panel.panelX, panel.panelY, panel.panelX + panel.panelW, panel.panelY + panel.panelH};
      return gapToEdge(pill, edge, w, h) + static_cast<float>(edgeMargin(surface, edge));
    };
    for (const auto hide : {shell::ChromeHiding::Never, shell::ChromeHiding::WhenCovered, shell::ChromeHiding::Always}) {
      cfg.hide = hide;
      TEST_CHECK(std::abs(gapOnScreen(kBarDepth) - gapOnScreen(0) - static_cast<float>(kBarDepth)) < 0.5F);
    }

    DockSurfaceGeometry surface = shell::dock::computeSurfaceGeometry(cfg, shadow, 5, false, 1920, 1080);
    shell::dock::standPastBars(surface, cfg, kBarDepth);
    TEST_CHECK(edgeMargin(surface, edge) == 0);
    const auto w = static_cast<float>(surface.surfaceW);
    const auto h = static_cast<float>(surface.surfaceH);
    const auto strip = shell::dock::computeInputRegion(
        cfg, {}, static_cast<int>(surface.surfaceW), static_cast<int>(surface.surfaceH), true, false
    );
    const InputRect& s = strip.front();
    const Rect stripRect{
        static_cast<float>(s.x), static_cast<float>(s.y), static_cast<float>(s.x + s.width),
        static_cast<float>(s.y + s.height)
    };
    TEST_CHECK(gapToEdge(stripRect, edge, w, h) == 0.0F);

    // The bar's surface is above the dock's and has room for its shadow, 24 here, which is the dock's to take.
    constexpr int kBarSurface = kBarDepth + 24;
    const shell::ChromeRect island = edge == DockEdge::Bottom ? shell::ChromeRect{0, 24, kLength, 32}
        : edge == DockEdge::Top                               ? shell::ChromeRect{0, 8, kLength, 32}
        : edge == DockEdge::Left                              ? shell::ChromeRect{8, 0, 32, kLength}
                                                              : shell::ChromeRect{24, 0, 32, kLength};
    const int surfW = vertical ? kBarSurface : 1920;
    const int surfH = vertical ? 1920 : kBarSurface;
    for (const bool open : {true, false}) {
      const InputRect r = hidingBarPieceRegion(barEdge, island, open, 100, 200, surfW, surfH);
      TEST_CHECK((vertical ? r.y : r.x) == 100 && (vertical ? r.height : r.width) == 200);
      TEST_CHECK((vertical ? r.width : r.height) == (open ? kBarDepth : kHiddenBarStrip));
      TEST_CHECK(
          edge == DockEdge::Bottom ? r.y + r.height == surfH
          : edge == DockEdge::Top  ? r.y == 0
          : edge == DockEdge::Left ? r.x == 0
                                   : r.x + r.width == surfW
      );
    }
  }

} // namespace

TEST_MAIN(dock_slide) {
  checkDockPastHidingBar(DockEdge::Bottom, "bottom");
  checkDockPastHidingBar(DockEdge::Top, "top");
  checkDockPastHidingBar(DockEdge::Left, "left");
  checkDockPastHidingBar(DockEdge::Right, "right");
  constexpr DockEdge kEdges[] = {DockEdge::Bottom, DockEdge::Top, DockEdge::Left, DockEdge::Right};
  for (const DockEdge edge : kEdges) {
    for (const std::int32_t iconSize : {24, 48, 96}) {
      checkDock(edge, iconSize);
    }
  }
  return 0;
}
