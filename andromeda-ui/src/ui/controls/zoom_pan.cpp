#include "ui/controls/zoom_pan.h"

#include "core/input/pointer_axis.h"
#include "design_tokens.h"
#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

ZoomPan::ZoomPan(Node& owner, std::function<void()> shown)
    : m_owner(owner), m_shown(std::move(shown)), m_x(owner, [this](bool) { m_shown(); }),
      m_y(owner, [this](bool) { m_shown(); }) {}

float ZoomPan::fitScale() const noexcept {
  if (m_fitScale > 0.0F) {
    return m_fitScale;
  }
  return m_width > 0.0F && m_height > 0.0F ? std::min(m_viewWidth / m_width, m_viewHeight / m_height) : 1.0F;
}

ZoomPan::Box ZoomPan::box() const {
  const float width = m_width * m_scale;
  const float height = m_height * m_scale;
  // A picture smaller than the view sits in its middle.
  return {
      .x = std::max(0.0F, (m_viewWidth - width) / 2.0F) - m_x.position(),
      .y = std::max(0.0F, (m_viewHeight - height) / 2.0F) - m_y.position(),
      .width = width,
      .height = height,
  };
}

// Puts the point at `fraction` of a picture `size` px long at `at` in the view, as far as the ends allow.
void ZoomPan::moveAxis(ScrollMotion& axis, float size, float view, float fraction, float at) {
  axis.setRange(0.0F, std::max(0.0F, size - view));
  axis.setViewport(view);
  axis.shift(fraction * size - at - axis.position());
  axis.fit();
}

void ZoomPan::setLimits(float lowest, float highest) {
  m_lowest = lowest;
  m_highest = std::max(lowest, highest);
}

ZoomPan::Place ZoomPan::place() const {
  if (m_width <= 0.0F || m_height <= 0.0F || m_scale <= 0.0F) {
    return m_start;
  }
  const Box shown = box();
  return {
      .scale = m_scale,
      .x = (m_viewWidth / 2.0F - shown.x) / shown.width,
      .y = (m_viewHeight / 2.0F - shown.y) / shown.height,
      .fits = m_fits,
  };
}

void ZoomPan::setPlace(const Place& place) {
  stopZoom();
  m_x.stop();
  m_y.stop();
  m_start = place;
  m_fits = place.fits;
  m_scale = m_target = place.fits ? fitScale() : place.scale;
  moveAxis(m_x, m_width * m_scale, m_viewWidth, place.x, m_viewWidth / 2.0F);
  moveAxis(m_y, m_height * m_scale, m_viewHeight, place.y, m_viewHeight / 2.0F);
}

void ZoomPan::layout(float width, float height, float viewWidth, float viewHeight, float fit) {
  if (width == m_width && height == m_height && viewWidth == m_viewWidth && viewHeight == m_viewHeight &&
      fit == m_fitScale) {
    return;
  }
  const Place kept = place();
  m_fitScale = fit;
  m_width = width;
  m_height = height;
  m_viewWidth = viewWidth;
  m_viewHeight = viewHeight;
  if (m_fits) {
    m_target = fitScale();
    if (m_animation == 0 || !m_owner.animationManager()->retarget(m_animation, std::log(m_target))) {
      m_animation = 0;
      m_scale = m_target;
    }
  }
  moveAxis(m_x, m_width * m_scale, m_viewWidth, kept.x, m_viewWidth / 2.0F);
  moveAxis(m_y, m_height * m_scale, m_viewHeight, kept.y, m_viewHeight / 2.0F);
}

void ZoomPan::show(float scale, float x, float y) {
  const Box before = box();
  if (before.width <= 0.0F || before.height <= 0.0F) {
    return;
  }
  m_scale = scale;
  moveAxis(m_x, m_width * scale, m_viewWidth, (x - before.x) / before.width, x);
  moveAxis(m_y, m_height * scale, m_viewHeight, (y - before.y) / before.height, y);
  m_shown();
}

void ZoomPan::stopZoom() {
  if (m_animation != 0 && m_owner.animationManager() != nullptr) {
    m_owner.animationManager()->cancel(m_animation);
  }
  m_animation = 0;
  m_target = m_scale;
}

void ZoomPan::zoomTo(float scale, float x, float y) {
  m_fits = false;
  m_anchorX = x;
  m_anchorY = y;
  const float target = std::clamp(scale, m_lowest, m_highest);
  if (target == m_target) {
    return;
  }
  AnimationManager* const animations = m_owner.animationManager();
  if (animations == nullptr) {
    m_target = target;
    show(target, x, y);
    return;
  }
  m_target = target;
  // The scale runs as its logarithm, so a step in and a step out look the same. It rests within half a pixel.
  Threshold threshold;
  threshold.value = 0.5F / std::max({1.0F, m_width * std::max(m_scale, target), m_height * std::max(m_scale, target)});
  m_animation = animations->drive(
      m_animation, std::log(m_scale), std::log(target), Style::spring(Tokens::springMove),
      [this](float value) {
        show(value == std::log(m_target) ? m_target : std::exp(value), m_anchorX, m_anchorY);
      },
      [this] { m_animation = 0; }, &m_owner, 0.0F, threshold, true
  );
  m_owner.markPaintDirty();
}

void ZoomPan::fit() {
  zoomTo(fitScale(), m_viewWidth / 2.0F, m_viewHeight / 2.0F);
  m_fits = true;
}

void ZoomPan::pinchBegin() {
  stopZoom();
  m_x.stop();
  m_y.stop();
  m_pinchStart = m_scale;
  m_pinchFits = m_fits;
}

void ZoomPan::pinch(double factor, float x, float y) {
  const float raw = m_pinchStart * static_cast<float>(factor);
  const float within = std::clamp(raw, m_lowest, m_highest);
  if (within <= 0.0F) {
    return;
  }
  m_fits = false;
  // Past a limit the picture gives as an end of a scroll does, a doubling as the length it approaches.
  const double past = std::log2(raw / within);
  const double given = std::copysign(desk::motion::rubberBand(std::abs(past), 1.0, Tokens::motionRubberBand), past);
  m_target = within * static_cast<float>(std::exp2(given));
  show(m_target, x, y);
}

void ZoomPan::pinchEnd(bool cancelled, float x, float y) {
  if (cancelled && m_pinchFits) {
    fit();
  } else {
    zoomTo(cancelled ? m_pinchStart : m_scale, x, y);
  }
}

void ZoomPan::grab() {
  m_x.fingerDown();
  m_y.fingerDown();
}

void ZoomPan::drag(float dx, float dy) {
  if (dx != 0.0F && m_x.last() > 0.0F) {
    m_x.fingerMove(-dx);
  }
  if (dy != 0.0F && m_y.last() > 0.0F) {
    m_y.fingerMove(-dy);
  }
}

void ZoomPan::release() {
  (void)m_x.fingerUp();
  (void)m_y.fingerUp();
}

bool ZoomPan::releaseAxis(std::uint32_t axis) { return (axis == PointerAxis::Vertical ? m_y : m_x).fingerUp(); }

void ZoomPan::step(float dx, float dy, float notches) {
  m_x.step(-dx, notches);
  m_y.step(-dy, notches);
}
