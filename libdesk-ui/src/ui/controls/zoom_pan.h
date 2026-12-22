#pragma once

#include "ui/controls/scroll_motion.h"

#include <cstdint>
#include <functional>

class Node;

// A picture in a view, zoomed and panned (rulebook 7.7): a step springs, a pinch and a drag follow the fingers, and a
// release glides on or comes back from past an end. The owner draws the picture in box().
class ZoomPan {
public:
  struct Box {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };
  // What a new owner takes over: the scale and the point of the picture in the view's middle, 0 to 1 on each axis.
  struct Place {
    float scale = 1.0F;
    float x = 0.5F;
    float y = 0.5F;
    bool fits = false;
  };

  // `shown` runs after each change of box(), outside of layout() and setPlace().
  ZoomPan(Node& owner, std::function<void()> shown);
  ZoomPan(const ZoomPan&) = delete;
  ZoomPan& operator=(const ZoomPan&) = delete;

  // The picture at scale 1 and the view, px. The point in the view's middle stays there, and a motion goes on.
  // `fitScale` shows the whole picture; 0 = as large as the view allows.
  void layout(float width, float height, float viewWidth, float viewHeight, float fitScale = 0.0F);
  // A pinch gives past them and springs back.
  void setLimits(float lowest, float highest);

  [[nodiscard]] Box box() const;
  [[nodiscard]] float scale() const noexcept { return m_scale; }
  // Where a running zoom goes; otherwise scale().
  [[nodiscard]] float target() const noexcept { return m_target; }
  [[nodiscard]] float fitScale() const noexcept;
  // At fit, or on its way there.
  [[nodiscard]] bool fits() const noexcept { return m_fits; }
  // The picture is larger than the view.
  [[nodiscard]] bool pannable() const noexcept { return m_x.last() > 0.0F || m_y.last() > 0.0F; }
  [[nodiscard]] Place place() const;
  void setPlace(const Place& place);

  // The point of the picture at (x, y) in the view stays there.
  void zoomTo(float scale, float x, float y);
  // Shows the whole picture, also after the view changes, until the next zoom.
  void fit();
  void pinchBegin();
  void pinch(double factor, float x, float y);
  void pinchEnd(bool cancelled, float x, float y);

  // A drag or a touchpad moves the picture by (dx, dy) px, along the axes on which it is larger than the view.
  void grab();
  void drag(float dx, float dy);
  void release();
  // One touchpad axis stopped; false when no finger moved it.
  bool releaseAxis(std::uint32_t axis);
  // Wheel steps, px; `notches` as in ScrollMotion::step().
  void step(float dx, float dy, float notches);

private:
  void show(float scale, float x, float y);
  void stopZoom();
  static void moveAxis(ScrollMotion& axis, float size, float view, float fraction, float at);

  Node& m_owner;
  std::function<void()> m_shown;
  ScrollMotion m_x;
  ScrollMotion m_y;
  float m_width = 0.0F;
  float m_height = 0.0F;
  float m_viewWidth = 0.0F;
  float m_viewHeight = 0.0F;
  float m_fitScale = 0.0F;
  float m_scale = 1.0F;
  float m_target = 1.0F;
  float m_lowest = 0.0F;
  float m_highest = 1.0F;
  float m_pinchStart = 1.0F;
  float m_anchorX = 0.0F;
  float m_anchorY = 0.0F;
  bool m_fits = false;
  bool m_pinchFits = false;
  Place m_start; // for the first layout
  std::uint32_t m_animation = 0;
};
