#pragma once

#include "render/core/glass_shape.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/clock_depth.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <utility>

// Sends the clock's glass (AuthColumn::clockGlassMask) on its surface's own dsk object when it changes, with what of the
// wallpaper stands in front of it; both apply with the surface's next commit. A new surface (an editor opened again) has
// a new dsk object.
class ClockGlassSync {
public:
  // `front` null: nothing ever stands in front.
  explicit ClockGlassSync(ClockFront* front = nullptr) : m_depth(front) {}

  // `front` has something new: the next sync() asks it again.
  void depthChanged() { m_depthChanged = true; }

  // After the column's layout().
  void sync(
      WaylandConnection& connection, WaylandSurface& surface, Renderer& renderer, AuthColumn& column,
      const ClockBackdrop& backdrop = {}
  ) {
    if (&surface != m_surface) {
      m_surface = &surface;
      m_sent = {};
      m_front.clear();
      m_frontBackdrop = {};
      m_backdrop = {};
      m_drawn = false;
      column.setClockGlassInk(glass::Ink::White, false);
    }
    GlassCoverage mask = column.clockGlassMask(renderer);
    const bool maskChanged = mask != m_sent;
    DskSurfaceClient* dsk = surface.dsk();
    // Only shaped glass has a front.
    const ClockBackdrop over = m_depth != nullptr && dsk != nullptr && dsk->shapesGlass() ? backdrop : ClockBackdrop{};
    if (!maskChanged && over == m_backdrop && !m_depthChanged) {
      column.setClockGlassDrawn(m_drawn);
      return;
    }
    std::optional<std::vector<std::uint8_t>> front = std::vector<std::uint8_t>{};
    if (m_depth != nullptr) {
      front = m_depth->front(over, mask, maskChanged);
    }
    // The shown front fits the glass shown now: both stay until the cut for the new box is there.
    if (!front && !m_front.empty() && over == m_frontBackdrop) {
      column.setClockGlassDrawn(m_drawn);
      return;
    }
    m_depthChanged = false;
    m_backdrop = over;
    const bool moved = mask.x != m_sent.x
        || mask.y != m_sent.y
        || mask.width != m_sent.width
        || mask.height != m_sent.height;
    if (maskChanged) {
      if (dsk != nullptr) {
        dsk->setOnGlassMaskInk([&column](glass::Ink ink, bool animate) { column.setClockGlassInk(ink, animate); });
      }
      const bool sent = dsk != nullptr && dsk->setGlassMask(connection.shm(), glassShape(mask));
      m_drawn = sent && dsk->shapesGlass() && !mask.alpha.empty();
      m_sent = std::move(mask);
      // The compositor drops the front with the mask.
      if (m_sent.alpha.empty()) {
        m_front.clear();
      }
    }
    std::vector<std::uint8_t> next = std::move(front).value_or(std::vector<std::uint8_t>{});
    if ((next != m_front || (moved && !next.empty()))
        && dsk != nullptr
        && dsk->setGlassMaskFront(connection.shm(), next, m_sent.pixelWidth, m_sent.pixelHeight)) {
      m_front = std::move(next);
      m_frontBackdrop = over;
    }
    column.setClockGlassDrawn(m_drawn);
  }

private:
  ClockFront* m_depth = nullptr;
  WaylandSurface* m_surface = nullptr;
  GlassCoverage m_sent;
  std::vector<std::uint8_t> m_front;
  // What m_front was cut from, and what the last sync stood over.
  ClockBackdrop m_frontBackdrop;
  ClockBackdrop m_backdrop;
  bool m_depthChanged = false;
  bool m_drawn = false;
};
