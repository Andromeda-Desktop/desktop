#include "layer/layer_host.h"

#include "wlr.h"

namespace andromeda {

  std::optional<wlr_box> LayerHost::boxToLayout(wlr_surface* surface, const wlr_box& box) {
    const LayerHost* layer = surface != nullptr ? LayerHost::fromSurface(surface) : nullptr;
    if (layer == nullptr || layer->scene() == nullptr || box.width <= 0 || box.height <= 0) {
      return std::nullopt;
    }
    int x = 0;
    int y = 0;
    wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
    return wlr_box{x + box.x, y + box.y, box.width, box.height};
  }

  LayerHost* LayerHost::fromSurface(wlr_surface* surface) {
    wlr_surface* walk = surface;
    while (walk != nullptr) {
      walk = wlr_surface_get_root_surface(walk);
      if (wlr_layer_surface_v1* layer = wlr_layer_surface_v1_try_from_wlr_surface(walk)) {
        return static_cast<LayerHost*>(layer->data);
      }
      if (wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(walk)) {
        walk = popup->parent;
        continue;
      }
      break;
    }
    return nullptr;
  }

} // namespace andromeda
