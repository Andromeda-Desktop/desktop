#pragma once

#include "wayland/drag_and_drop.h"

#include <utility>

struct wl_surface;

// A bar surface's place in drag and drop; the surface stops taking drops when this goes, so it must go first.
class BarDropTarget {
public:
  BarDropTarget(DragAndDrop& dnd, wl_surface* surface, DropTarget target, DragAndDrop::Receiver receiver)
      : m_dnd(dnd), m_surface(surface) {
    m_dnd.setReceiver(m_surface, std::move(receiver));
    m_dnd.setTarget(m_surface, std::move(target));
  }
  ~BarDropTarget() { m_dnd.clearTarget(m_surface); }
  BarDropTarget(const BarDropTarget&) = delete;
  BarDropTarget& operator=(const BarDropTarget&) = delete;

private:
  DragAndDrop& m_dnd;
  wl_surface* m_surface;
};
