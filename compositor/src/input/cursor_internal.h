#pragma once

#include "layer/layer_surface.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/policy_context.h"
#include "server/focus.h"
#include "workspace/workspace.h"

// clang-format off
#include "wlr.h"
// clang-format on

#include <optional>
#include <utility>
#include <vector>

namespace andromeda::cursor_detail {

  // Panels (top/overlay) keep working inside the overview. Background- and bottom-layer surfaces are part of the
  // inert backdrop behind the filmstrip, so their clicks belong to the overview instead.
  inline bool overviewPassthroughLayer(const LayerSurface* layer) {
    if (layer == nullptr) {
      return false;
    }
    const uint32_t which = layer->layerSurface()->current.layer;
    return which == ZWLR_LAYER_SHELL_V1_LAYER_TOP || which == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
  }

  inline std::vector<std::vector<View*>> layoutArrangement(const Layout& layout) {
    std::vector<std::vector<View*>> arrangement;
    arrangement.reserve(layout.columns().size());
    for (const Column& column : layout.columns()) {
      arrangement.push_back(column.views);
    }
    return arrangement;
  }

  inline bool isXdgPopupSurface(wlr_surface* surface) {
    return surface != nullptr && wlr_xdg_popup_try_from_wlr_surface(wlr_surface_get_root_surface(surface)) != nullptr;
  }

  // The tab bar slot under a layout point on that output's active workspace. A bar is compositor-drawn, so the scene
  // hit test never reports it: what the hit test did find wins when it sits above the bar. Windows, their popups, X11
  // menus, and top or overlay panels do; background and bottom layer surfaces, a wallpaper, lie below it.
  inline std::optional<TabHit> tabBarHitAt(
      const PolicyContext& context, double lx, double ly, const wlr_surface* hitSurface, const View* hitView,
      const LayerSurface* hitLayer
  ) {
    const bool covered =
        hitView != nullptr || (hitLayer != nullptr ? overviewPassthroughLayer(hitLayer) : hitSurface != nullptr);
    if (covered) {
      return std::nullopt;
    }
    Output* output = context.model.screens.at(lx, ly);
    WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
    Workspace* workspace = group != nullptr ? group->active() : nullptr;
    return workspace != nullptr ? workspace->tabs().tabAt(lx, ly) : std::nullopt;
  }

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

} // namespace andromeda::cursor_detail
