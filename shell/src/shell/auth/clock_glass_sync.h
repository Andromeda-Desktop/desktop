#pragma once

#include "render/core/glass_shape.h"
#include "shell/auth/auth_column.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <utility>

// Sends the clock's glass (AuthColumn::clockGlassMask) on its surface's own dsk object when it changes; it applies with
// the surface's next commit. A new surface (an editor opened again) has a new dsk object.
class ClockGlassSync {
public:
  // After the column's layout().
  void sync(WaylandConnection& connection, WaylandSurface& surface, Renderer& renderer, AuthColumn& column) {
    if (&surface != m_surface) {
      *this = {};
      m_surface = &surface;
      column.setClockGlassInk(glass::Ink::White, false);
    }
    GlassCoverage mask = column.clockGlassMask(renderer);
    if (mask != m_sent) {
      DskSurfaceClient* dsk = surface.dsk();
      if (dsk != nullptr) {
        dsk->setOnGlassMaskInk([&column](glass::Ink ink, bool animate) { column.setClockGlassInk(ink, animate); });
      }
      const bool sent = dsk != nullptr && dsk->setGlassMask(connection.shm(), glassShape(mask));
      m_drawn = sent && dsk->shapesGlass() && !mask.alpha.empty();
      m_sent = std::move(mask);
    }
    column.setClockGlassDrawn(m_drawn);
  }

private:
  WaylandSurface* m_surface = nullptr;
  GlassCoverage m_sent;
  bool m_drawn = false;
};
