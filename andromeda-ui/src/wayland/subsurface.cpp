#include "wayland/subsurface.h"

#include "core/log.h"
#include "wayland/wayland_connection.h"

#include <cmath>
#include <stdexcept>
#include <wayland-client-protocol.h>

namespace {

  constexpr Logger kLog("wayland");

} // namespace

WaylandSubsurface::WaylandSubsurface(WaylandConnection& connection) : WaylandSurface(connection) {}

WaylandSubsurface::~WaylandSubsurface() {
  m_connection.unregisterSurface(m_surface);
  if (m_subsurface != nullptr) {
    wl_subsurface_destroy(m_subsurface);
    m_subsurface = nullptr;
  }
}

bool WaylandSubsurface::initialize() {
  kLog.warn("subsurface skipped: parent surface is required");
  return false;
}

bool WaylandSubsurface::initialize(const Surface& parent, SubsurfaceConfig config) {
  m_config = config;
  // Its own preferred scale arrives after the first frame, which shows with the parent's.
  setBufferScale(parent.bufferScale());
  setConfiguredScaleNumerator(static_cast<std::uint32_t>(std::lround(parent.effectiveBufferScale() * 120.0F)));
  return initialize(dynamic_cast<const WaylandSurface&>(parent).wlSurface(), nullptr);
}

bool WaylandSubsurface::initialize(wl_surface* parentSurface, wl_output* output) {
  if (m_connection.compositor() == nullptr || m_connection.shm() == nullptr || !m_connection.hasSubcompositor()) {
    kLog.warn("subsurface skipped: missing compositor/shm/subcompositor globals");
    return false;
  }
  if (parentSurface == nullptr) {
    kLog.warn("subsurface skipped: parent surface is null");
    return false;
  }
  if (m_config.width == 0 || m_config.height == 0) {
    kLog.warn("subsurface skipped: invalid size {}x{}", m_config.width, m_config.height);
    return false;
  }

  m_parentSurface = parentSurface;
  m_output = output;

  if (!createWlSurface()) {
    return false;
  }

  std::int32_t scale = bufferScale();
  if (const auto* wlOutput = m_connection.findOutputByWl(output); wlOutput != nullptr) {
    scale = wlOutput->scale;
  }
  m_connection.registerSurfaceOutput(m_surface, output);
  setBufferScale(scale);

  m_subsurface = wl_subcompositor_get_subsurface(m_connection.subcompositor(), m_surface, m_parentSurface);
  if (m_subsurface == nullptr) {
    throw std::runtime_error("failed to create subsurface");
  }

  wl_subsurface_set_position(m_subsurface, m_config.x, m_config.y);
  applyStacking();
  if (m_config.desynchronized) {
    wl_subsurface_set_desync(m_subsurface);
  } else {
    wl_subsurface_set_sync(m_subsurface);
  }

  if (m_config.desynchronized) wl_surface_commit(m_parentSurface);

  setRunning(true);
  onConfigure(m_config.width, m_config.height);

  if (m_config.desynchronized) wl_surface_commit(m_parentSurface);
  return true;
}

void WaylandSubsurface::setPosition(std::int32_t x, std::int32_t y) {
  if (m_config.x == x && m_config.y == y) {
    return;
  }
  m_config.x = x;
  m_config.y = y;
  if (m_subsurface == nullptr || m_parentSurface == nullptr) {
    return;
  }
  wl_subsurface_set_position(m_subsurface, x, y);
  if (m_config.desynchronized) wl_surface_commit(m_parentSurface);
}

void WaylandSubsurface::resize(std::uint32_t width, std::uint32_t height) {
  m_config.width = width;
  m_config.height = height;
  if (isRunning() && width > 0 && height > 0 && (width != this->width() || height != this->height())) {
    onConfigure(width, height);
  }
}

void WaylandSubsurface::setStacking(SubsurfaceStacking stacking) {
  if (m_config.stacking == stacking) {
    return;
  }
  m_config.stacking = stacking;
  applyStacking();
  if (m_parentSurface != nullptr && m_config.desynchronized) {
    wl_surface_commit(m_parentSurface);
  }
}

void WaylandSubsurface::setSynchronized(bool synchronized) {
  const bool desynchronized = !synchronized;
  if (m_config.desynchronized == desynchronized) return;
  m_config.desynchronized = desynchronized;
  if (m_subsurface == nullptr) return;
  if (synchronized) {
    wl_subsurface_set_sync(m_subsurface);
  } else {
    wl_subsurface_set_desync(m_subsurface);
  }
}

void WaylandSubsurface::applyStacking() {
  if (m_subsurface == nullptr || m_parentSurface == nullptr) {
    return;
  }

  if (m_config.stacking == SubsurfaceStacking::BelowParent) {
    wl_subsurface_place_below(m_subsurface, m_parentSurface);
  } else {
    wl_subsurface_place_above(m_subsurface, m_parentSurface);
  }
}
