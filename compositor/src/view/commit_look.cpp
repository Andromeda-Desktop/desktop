#include "view/commit_look.h"

#include <utility>

extern "C" {
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_subcompositor.h>
}

namespace andromeda {

  CommitLook::CommitLook() {
    for (Region* region : {&m_opaque, &m_blur, &m_shape}) {
      pixman_region32_init(&region->boxes);
    }
  }

  CommitLook::~CommitLook() {
    for (Region* region : {&m_opaque, &m_blur, &m_shape}) {
      pixman_region32_fini(&region->boxes);
    }
  }

  void CommitLook::addChildren(wlr_surface* surface, std::vector<Child>& out) {
    for (wl_list* list : {&surface->current.subsurfaces_below, &surface->current.subsurfaces_above}) {
      wlr_subsurface* child;
      wl_list_for_each(child, list, current.link) {
        out.push_back({.surface = child->surface, .x = child->current.x, .y = child->current.y});
        addChildren(child->surface, out);
      }
      // Ends each list: a child that moves from below its parent to above it changes the sequence.
      out.push_back({});
    }
  }

  bool CommitLook::replace(Region& held, const pixman_region32_t* next) {
    const bool set = next != nullptr;
    if (held.set == set && (!set || pixman_region32_equal(&held.boxes, next) != 0)) {
      return false;
    }
    held.set = set;
    if (set) {
      pixman_region32_copy(&held.boxes, next);
    } else {
      pixman_region32_clear(&held.boxes);
    }
    return true;
  }

  bool CommitLook::take(wlr_surface* surface, const Role& role) {
    const wlr_surface_state& state = surface->current;
    Size size{
        .width = state.width,
        .height = state.height,
        .bufferWidth = state.buffer_width,
        .bufferHeight = state.buffer_height,
        .scale = state.scale,
        .transform = state.transform,
        .source = {},
    };
    wlr_surface_get_buffer_source_box(surface, &size.source);

    bool changed = std::exchange(m_surface, surface) != surface;
    changed |= size.width != m_size.width
        || size.height != m_size.height
        || size.bufferWidth != m_size.bufferWidth
        || size.bufferHeight != m_size.bufferHeight
        || size.scale != m_size.scale
        || size.transform != m_size.transform
        || !wlr_fbox_equal(&size.source, &m_size.source);
    m_size = size;

    changed |= !wlr_box_equal(&role.geometry, &m_role.geometry)
        || role.hints.minWidth != m_role.hints.minWidth
        || role.hints.minHeight != m_role.hints.minHeight
        || role.hints.maxWidth != m_role.hints.maxWidth
        || role.hints.maxHeight != m_role.hints.maxHeight
        || role.configureSerial != m_role.configureSerial
        || role.mapped != m_role.mapped
        || role.fullscreen != m_role.fullscreen
        || role.maximized != m_role.maximized
        || role.dskSurface != m_role.dskSurface
        || role.shapeGlass != m_role.shapeGlass
        || role.alpha != m_role.alpha;
    m_role = role;
    m_role.blur = nullptr;
    m_role.shape = nullptr;

    changed |= replace(m_opaque, &surface->opaque_region);
    changed |= replace(m_blur, role.blur);
    changed |= replace(m_shape, role.shape);

    m_nextChildren.clear();
    addChildren(surface, m_nextChildren);
    changed |= m_nextChildren != m_children;
    std::swap(m_children, m_nextChildren);
    return changed;
  }

} // namespace andromeda
