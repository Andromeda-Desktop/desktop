#include "ui/controls/zoom_area.h"

#include "core/input/cursor_shape.h"
#include "core/input/input_codes.h"
#include "core/input/pointer_axis.h"
#include "design_tokens.h"

#include <algorithm>
#include <utility>

ZoomArea::ZoomArea(std::function<void(const ZoomPan::Box&)> shown)
    : m_shown(std::move(shown)), m_pan(*this, [this] {
        ZoomPan::Box box = m_pan.box();
        box.x += m_inset;
        box.y += m_inset;
        m_shown(box);
      }), m_wheelStep(Tokens::sizeRow) {
  setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE}));
  setOnEnter([this](const PointerData& data) {
    m_pointer = Point{data.localX, data.localY};
    if (m_onHover) {
      m_onHover(true);
    }
  });
  setOnLeave([this] {
    m_pointer.reset();
    if (m_onHover) {
      m_onHover(false);
    }
  });
  setOnPress([this](const PointerData& data) {
    if (!data.pressed) {
      letGo();
    } else if (m_pan.pannable()) {
      m_drag = Point{data.sceneX, data.sceneY};
      m_pan.grab();
      setCursorShape(::CursorShape::Grabbing);
    }
  });
  setOnCancel([this] { letGo(); });
  setOnMotion([this](const PointerData& data) {
    m_pointer = Point{data.localX, data.localY};
    if (m_drag) {
      m_pan.drag(data.sceneX - m_drag->x, data.sceneY - m_drag->y);
      m_drag = Point{data.sceneX, data.sceneY};
    }
  });
  setOnAxis([this](const PointerData& data) {
    m_pointer = Point{data.localX, data.localY};
    if (m_onScroll && m_onScroll(data)) {
      return;
    }
    const float delta = -data.scrollDelta(m_wheelStep);
    const float dx = data.axis == PointerAxis::Horizontal ? delta : 0.0F;
    const float dy = data.axis == PointerAxis::Vertical ? delta : 0.0F;
    if (data.axisSource == AxisSource::Finger) {
      m_pan.drag(dx, dy);
    } else {
      m_pan.step(dx, dy, data.axisLines);
    }
  });
  setOnAxisStop([this](std::uint32_t axis) { return !m_drag && m_pan.releaseAxis(axis); });
  setOnPinch([this](const PinchData& data) {
    if (data.phase == PinchData::Phase::Begin) {
      m_pinch = Point{data.localX - m_inset, data.localY - m_inset};
      m_pan.pinchBegin();
    } else if (data.phase == PinchData::Phase::Update) {
      m_pan.pinch(data.scale, m_pinch.x, m_pinch.y);
    } else {
      m_pan.pinchEnd(data.cancelled, m_pinch.x, m_pinch.y);
    }
  });
}

void ZoomArea::letGo() {
  if (m_drag) {
    m_drag.reset();
    m_pan.release();
    setCursorShape(::CursorShape::Default);
  }
}

void ZoomArea::layoutPicture(float width, float height, float inset) {
  m_inset = inset;
  m_pan.layout(width, height, std::max(1.0F, this->width() - 2.0F * inset),
               std::max(1.0F, this->height() - 2.0F * inset));
  ZoomPan::Box box = m_pan.box();
  box.x += inset;
  box.y += inset;
  m_shown(box);
}

void ZoomArea::zoomBy(float factor) { zoomTo(m_pan.target() * factor); }

void ZoomArea::zoomTo(float scale) {
  const Point at = m_pointer.value_or(Point{width() / 2.0F, height() / 2.0F});
  m_pan.zoomTo(scale, at.x - m_inset, at.y - m_inset);
}
