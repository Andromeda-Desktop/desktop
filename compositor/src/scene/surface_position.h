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

  // The output whose frame callbacks pace `target`, where most of it shows; null while the scene shows none of it.
  inline wlr_output* surfacePacingOutput(wlr_scene* scene, const wlr_surface* target) {
    struct Pacing {
      const wlr_surface* target;
      wlr_output* output;
    } pacing{target, nullptr};

    wlr_scene_node_for_each_buffer(
        &scene->tree.node,
        [](wlr_scene_buffer* buffer, int /*x*/, int /*y*/, void* data) {
          auto* pacing = static_cast<Pacing*>(data);
          if (pacing->output != nullptr || buffer->primary_output == nullptr) {
            return;
          }
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface != nullptr && sceneSurface->surface == pacing->target) {
            pacing->output = buffer->primary_output->output;
          }
        },
        &pacing
    );
    return pacing.output;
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
