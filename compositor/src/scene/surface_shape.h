#pragma once

#include <pixman.h>

struct wlr_scene_buffer;
struct wlr_scene_node;
struct wlr_surface;

namespace andromeda {

  // Project a surface-local bounding shape through the buffer's current source crop and destination size.
  // NULL removes the mask; an empty region hides the buffer. Surface coordinates remain independent of output scale.
  void applySurfaceShape(wlr_scene_buffer* buffer, wlr_surface* surface, const pixman_region32_t* shape);
  // Applies the shape to copies of this surface in a live or capture subsurface tree, including disabled copies.
  void applySurfaceTreeShape(wlr_scene_node* node, wlr_surface* surface, const pixman_region32_t* shape);
  // Marks where copies of this surface draw (dsk content region), for blur source choice only; NULL = everywhere.
  void applySurfaceTreeContent(wlr_scene_node* node, wlr_surface* surface, const pixman_region32_t* content);
  // False when the scene culls every buffer below `node`: opaque nodes cover them, or they lie off every output.
  [[nodiscard]] bool drawsOnOutput(wlr_scene_node* node);

} // namespace andromeda
