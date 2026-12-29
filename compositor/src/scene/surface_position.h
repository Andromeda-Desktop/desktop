#pragma once

#include "wlr.h"

#include <optional>
#include <utility>

namespace andromeda {

  // Where `target`'s top left corner shows in the layout; nothing while the scene does not show it.
  inline std::optional<std::pair<int, int>> surfaceLayoutPosition(wlr_scene* scene, wlr_surface* target) {
    struct SurfacePosition {
      wlr_surface* target;
      std::optional<std::pair<int, int>> at;
    } position{target, std::nullopt};

    wlr_scene_node_for_each_buffer(
        &scene->tree.node,
        [](wlr_scene_buffer* buffer, int x, int y, void* data) {
          auto* position = static_cast<SurfacePosition*>(data);
          if (position->at) {
            return;
          }
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface != nullptr && sceneSurface->surface == position->target) {
            position->at = {x, y};
          }
        },
        &position
    );
    return position.at;
  }

  // `scale` is the surface-local units per layout unit in `target`.
  inline bool surfaceLocalCoordinates(
      wlr_scene* scene, wlr_surface* target, double scale, double lx, double ly, double* sx, double* sy
  ) {
    const std::optional<std::pair<int, int>> at =
        target != nullptr ? surfaceLayoutPosition(scene, target) : std::nullopt;
    if (!at) {
      return false;
    }
    *sx = (lx - at->first) * scale;
    *sy = (ly - at->second) * scale;
    return true;
  }

} // namespace andromeda
