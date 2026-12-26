#pragma once

#include "render/scene/input_area.h"
#include "ui/controls/zoom_pan.h"

#include <functional>
#include <optional>

// The view of one picture: a drag, a touchpad and a wheel pan it, a pinch zooms it. The owner draws the picture as a
// child in the box it is told.
class ZoomArea final : public InputArea {
public:
  // `shown` gets each new box of the picture, in this area.
  explicit ZoomArea(std::function<void(const ZoomPan::Box&)> shown);

  // The picture at scale 1 and the free space around the view; call again after this area changed size.
  void layoutPicture(float width, float height, float inset);
  // At the pointer when it is over the area, else in the middle.
  void zoomBy(float factor);
  void zoomTo(float scale);

  [[nodiscard]] ZoomPan& pan() noexcept { return m_pan; }
  void setWheelStep(float px) { m_wheelStep = px; }
  // The pointer came in or left.
  void setOnHover(std::function<void(bool inside)> callback) { m_onHover = std::move(callback); }
  // Takes a scroll before it pans; false passes it on.
  void setOnScroll(AxisCallback callback) { m_onScroll = std::move(callback); }

private:
  struct Point {
    float x = 0.0F;
    float y = 0.0F;
  };
  void letGo();

  std::function<void(const ZoomPan::Box&)> m_shown;
  std::function<void(bool)> m_onHover;
  AxisCallback m_onScroll;
  ZoomPan m_pan;
  float m_wheelStep;
  float m_inset = 0.0F;
  std::optional<Point> m_pointer;
  std::optional<Point> m_drag; // the pointer at the last event of a drag, in the scene
  Point m_pinch;
};
