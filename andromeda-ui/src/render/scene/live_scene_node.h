#pragma once

#include "render/core/wallpaper_types.h"
#include "render/live/live_scene.h"
#include "render/scene/node.h"

#include <algorithm>
#include <memory>
#include <utility>

// Plays a live scene (an animated SVG) over the node's box. It moves only when setSeconds() is called.
class LiveSceneNode final : public Node {
public:
  LiveSceneNode() : Node(NodeType::LiveScene) {}

  void setScene(std::shared_ptr<const live::Scene> scene) {
    if (scene != m_scene) {
      m_scene = std::move(scene);
      markPaintDirty();
    }
  }
  // How the drawing fills the box; Center, Repeat and Span are as Crop.
  void setFillMode(WallpaperFillMode mode) {
    if (mode != m_fillMode) {
      m_fillMode = mode;
      markPaintDirty();
    }
  }
  // Only where something moved is drawn again.
  void setSeconds(double seconds) {
    if (seconds == m_seconds) {
      return;
    }
    const std::optional<DamageRect> before = movingArea();
    m_seconds = seconds;
    const std::optional<DamageRect> after = movingArea();
    if (before.has_value() && after.has_value()) {
      const DamageRect area = uniteRects(*before, *after);
      const DamageRect inside{
          .x0 = std::max(area.x0, 0.0F), .y0 = std::max(area.y0, 0.0F), .x1 = std::min(area.x1, width()),
          .y1 = std::min(area.y1, height())};
      if (!inside.empty()) {
        markPaintDirty(inside);
      }
    }
  }

  [[nodiscard]] const std::shared_ptr<const live::Scene>& scene() const noexcept { return m_scene; }
  [[nodiscard]] double seconds() const noexcept { return m_seconds; }
  // From the drawing's units to the node's.
  [[nodiscard]] Mat3 fit() const {
    if (m_scene == nullptr || m_scene->width <= 0.0F || m_scene->height <= 0.0F) {
      return Mat3::identity();
    }
    float sx = width() / m_scene->width;
    float sy = height() / m_scene->height;
    if (m_fillMode == WallpaperFillMode::Fit) {
      sx = sy = std::min(sx, sy);
    } else if (m_fillMode != WallpaperFillMode::Stretch) {
      sx = sy = std::max(sx, sy);
    }
    return Mat3::translation((width() - m_scene->width * sx) / 2.0F, (height() - m_scene->height * sy) / 2.0F)
        * Mat3::scale(sx, sy);
  }
  // How long the picture can stay as it is now: until something moved by about half a pixel, `scale` buffer px to a
  // logical one. Never shorter than `shortest`.
  [[nodiscard]] double nextFrameIn(float scale, double shortest, double longest = 1.0) const {
    if (m_scene == nullptr) {
      return longest;
    }
    const Mat3 place = fit();
    const float unit = std::max(place.m[0], place.m[4]) * scale;
    const Mat3 back = place.inverse();
    const Vec2 from = back.transformPoint(0.0F, 0.0F);
    const Vec2 to = back.transformPoint(width(), height());
    const float speed = m_scene->speed(
        m_seconds, {.x0 = from.x, .y0 = from.y, .x1 = to.x, .y1 = to.y}, 1.0F / std::max(unit, 1e-6F)
    );
    constexpr double kStep = 0.5;
    return speed > 0.0F ? std::clamp(kStep / static_cast<double>(speed), shortest, std::max(longest, shortest)) : longest;
  }
  // Its first part covers the whole drawing without a gap.
  [[nodiscard]] bool opaque() const noexcept {
    return m_scene != nullptr && !m_scene->parts.empty() && m_scene->parts.front().opaque
        && !m_scene->parts.front().moves() && m_fillMode != WallpaperFillMode::Fit;
  }

private:
  [[nodiscard]] std::optional<DamageRect> movingArea() const {
    const auto units = m_scene != nullptr ? m_scene->movingBounds(m_seconds) : std::nullopt;
    if (!units.has_value()) {
      return std::nullopt;
    }
    const Mat3 place = fit();
    const Vec2 from = place.transformPoint(units->x0, units->y0);
    const Vec2 to = place.transformPoint(units->x1, units->y1);
    return DamageRect{.x0 = from.x - 1.0F, .y0 = from.y - 1.0F, .x1 = to.x + 1.0F, .y1 = to.y + 1.0F};
  }

  std::shared_ptr<const live::Scene> m_scene;
  WallpaperFillMode m_fillMode = WallpaperFillMode::Crop;
  double m_seconds = 0.0;
};
