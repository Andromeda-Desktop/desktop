#include "output/zoom_view.h"

#include <algorithm>
#include <cmath>

namespace andromeda {

  namespace {

    // `start` of a `size` long window kept on a `screen` long axis.
    double onScreen(double start, double size, double screen) { return std::max(0.0, std::min(start, screen - size)); }

    // The start of a `size` long window that holds [start, start + length] with `margin` around it, by the shortest
    // move from `origin`. A longer rectangle shows its start.
    double bring(double origin, double size, double screen, double start, double length, double margin) {
      if (length > size) {
        return onScreen(start, size, screen);
      }
      const double room = std::min(margin, (size - length) / 2.0);
      return onScreen(std::max(std::min(origin, start - room), start + length + room - size), size, screen);
    }

  } // namespace

  void ZoomSettings::step(int direction) {
    // Three decimals survive the settings file unchanged.
    const auto rounded = [](double value) { return std::round(value * 1000.0) / 1000.0; };
    if (direction > 0) {
      level = enabled ? std::min(rounded(level * kStep), kMaxLevel) : kMinLevel;
      enabled = true;
      return;
    }
    if (!enabled) {
      return;
    }
    const double next = rounded(level / kStep);
    if (next < 1.01) {
      enabled = false;
    } else {
      level = std::max(next, kMinLevel);
    }
  }

  void ZoomPlacement::contentAt(double& x, double& y) const {
    if (x < dest.x || y < dest.y || x >= dest.x + dest.width || y >= dest.y + dest.height) {
      return;
    }
    x = source.x + ((x - dest.x) * source.width / dest.width);
    y = source.y + ((y - dest.y) * source.height / dest.height);
  }

  void ZoomView::setScreen(double width, double height) {
    m_x.screen = width;
    m_y.screen = height;
  }

  void ZoomView::setMode(ZoomStyle style, ZoomPointer pointer) {
    if (m_style == style && m_mode == pointer) {
      return;
    }
    m_style = style;
    m_mode = pointer;
    m_x.centre = m_x.pointer;
    m_y.centre = m_y.pointer;
    if (m_followsRect) {
      bringRect();
    } else {
      pushToPointer();
    }
  }

  void ZoomView::setFactor(double factor) {
    if (factor == m_factor) {
      return;
    }
    m_factor = factor;
    if (m_followsRect) {
      bringRect();
    } else {
      pushToPointer();
    }
  }

  void ZoomView::movePointer(double x, double y, bool absolute) {
    if (m_hasPointer && x == m_x.pointer && y == m_y.pointer) {
      return;
    }
    placePointer(x, y);
    m_absolute = absolute;
    m_followsRect = false;
    pushToPointer();
  }

  void ZoomView::warpPointer(double x, double y) {
    placePointer(x, y);
    if (!m_followsRect) {
      pushToPointer();
    }
  }

  void ZoomView::placePointer(double x, double y) {
    if (!m_hasPointer) {
      m_hasPointer = true;
      m_x.centre = x;
      m_y.centre = y;
    }
    m_x.pointer = x;
    m_y.pointer = y;
  }

  void ZoomView::follow(const ZoomRect& rect) {
    const double left = std::clamp(rect.x, 0.0, m_x.screen);
    const double top = std::clamp(rect.y, 0.0, m_y.screen);
    const double right = std::clamp(rect.x + rect.width, 0.0, m_x.screen);
    const double bottom = std::clamp(rect.y + rect.height, 0.0, m_y.screen);
    if (rect.x + rect.width < 0 || rect.y + rect.height < 0 || rect.x > m_x.screen || rect.y > m_y.screen) {
      return;
    }
    // The view starts from what it shows now.
    const ZoomRect shown = place(m_factor).source;
    // A lens beside the pointer that shows the rectangle already stays where it is.
    const auto holds = [this](double origin, double size, double start, double length) {
      const double room = std::min(m_metrics.margin * size, (size - length) / 2.0);
      return length <= size && start >= origin + room && start + length <= origin + size - room;
    };
    if (m_style == ZoomStyle::Lens
        && !m_followsRect
        && holds(shown.x, shown.width, left, right - left)
        && holds(shown.y, shown.height, top, bottom - top)) {
      return;
    }
    m_x.centre = shown.x + (shown.width / 2.0);
    m_y.centre = shown.y + (shown.height / 2.0);
    m_x.start = left;
    m_x.length = right - left;
    m_y.start = top;
    m_y.length = bottom - top;
    m_followsRect = true;
    bringRect();
  }

  double ZoomView::windowSize(const Axis& axis) const {
    return m_style == ZoomStyle::Lens ? axis.screen * m_metrics.lens : axis.screen / m_factor;
  }

  double ZoomView::window(const Axis& axis, double size) const {
    // Proportional keeps the pointer at the same place in the window as on the screen; so does pointing at the screen.
    if (m_mode == ZoomPointer::Proportional || m_absolute) {
      return onScreen(axis.pointer * (1.0 - size / axis.screen), size, axis.screen);
    }
    const double centre = m_mode == ZoomPointer::Centred ? axis.pointer : axis.centre;
    return onScreen(centre - (size / 2.0), size, axis.screen);
  }

  void ZoomView::pushToPointer() {
    for (Axis* axis : {&m_x, &m_y}) {
      const double size = windowSize(*axis);
      double origin = window(*axis, size);
      if (m_mode == ZoomPointer::Edge && !m_absolute) {
        origin = bring(origin, size, axis->screen, axis->pointer, 0.0, 0.0);
      }
      axis->centre = origin + (size / 2.0);
    }
  }

  void ZoomView::bringRect() {
    for (Axis* axis : {&m_x, &m_y}) {
      // In a lens the followed part is what the lens shows.
      const double size = m_style == ZoomStyle::Lens ? axis->screen * m_metrics.lens / m_factor : axis->screen / m_factor;
      const double origin = bring(
          onScreen(axis->centre - (size / 2.0), size, axis->screen), size, axis->screen, axis->start, axis->length,
          m_metrics.margin * size
      );
      axis->centre = origin + (size / 2.0);
    }
  }

  ZoomPlacement ZoomView::place(double factor) const {
    if (m_style == ZoomStyle::Lens) {
      return lens(factor);
    }
    ZoomPlacement out;
    out.dest = {.x = 0, .y = 0, .width = m_x.screen, .height = m_y.screen};
    out.source.width = m_x.screen / factor;
    out.source.height = m_y.screen / factor;
    if (m_followsRect) {
      out.source.x = onScreen(m_x.centre - (out.source.width / 2.0), out.source.width, m_x.screen);
      out.source.y = onScreen(m_y.centre - (out.source.height / 2.0), out.source.height, m_y.screen);
    } else {
      out.source.x = window(m_x, out.source.width);
      out.source.y = window(m_y, out.source.height);
    }
    return out;
  }

  ZoomPlacement ZoomView::lens(double factor) const {
    ZoomPlacement out;
    out.dest.width = m_x.screen * m_metrics.lens;
    out.dest.height = m_y.screen * m_metrics.lens;
    out.source.width = out.dest.width / factor;
    out.source.height = out.dest.height / factor;
    if (!m_followsRect) {
      // The content under the pointer shows at the pointer, so a click lands on what it points at.
      out.dest.x = window(m_x, out.dest.width);
      out.dest.y = window(m_y, out.dest.height);
      out.source.x = m_x.pointer - ((m_x.pointer - out.dest.x) / factor);
      out.source.y = m_y.pointer - ((m_y.pointer - out.dest.y) / factor);
      return out;
    }
    out.source.x = onScreen(m_x.centre - (out.source.width / 2.0), out.source.width, m_x.screen);
    out.source.y = onScreen(m_y.centre - (out.source.height / 2.0), out.source.height, m_y.screen);
    out.dest.x = onScreen(out.source.x + ((out.source.width - out.dest.width) / 2.0), out.dest.width, m_x.screen);
    out.dest.y = onScreen(out.source.y + ((out.source.height - out.dest.height) / 2.0), out.dest.height, m_y.screen);
    return out;
  }

  bool ZoomView::pointerDisplaced() const {
    if (m_style != ZoomStyle::Lens || !m_hasPointer) {
      return false;
    }
    const ZoomPlacement shown = lens(m_factor);
    const ZoomRect& source = shown.source;
    if (m_x.pointer < source.x
        || m_x.pointer >= source.x + source.width
        || m_y.pointer < source.y
        || m_y.pointer >= source.y + source.height) {
      return false;
    }
    const double x = shown.dest.x + ((m_x.pointer - source.x) * m_factor);
    const double y = shown.dest.y + ((m_y.pointer - source.y) * m_factor);
    return std::abs(x - m_x.pointer) > 1.0 || std::abs(y - m_y.pointer) > 1.0;
  }

} // namespace andromeda
