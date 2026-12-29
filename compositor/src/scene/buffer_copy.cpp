#include "scene/buffer_copy.h"

#include "surface/dsk_surface.h"
#include "wlr.h"

namespace andromeda {

  std::vector<wlr_scene_buffer*> copyShownBuffers(wlr_scene_tree* from, wlr_scene_tree* into, DskSurfaceManager* dsk) {
    struct Copy {
      wlr_scene_tree* into;
      DskSurfaceManager* dsk;
      int rootX;
      int rootY;
      std::vector<wlr_scene_buffer*> buffers;
    } copy{into, dsk, from->node.x, from->node.y, {}};
    wlr_scene_node_for_each_buffer(
        &from->node,
        [](wlr_scene_buffer* src, int sx, int sy, void* data) {
          auto* c = static_cast<Copy*>(data);
          if (src->buffer == nullptr) {
            return;
          }
          wlr_scene_buffer* buffer = wlr_scene_buffer_create(c->into, src->buffer);
          if (buffer == nullptr) {
            return;
          }
          wlr_scene_node_set_position(&buffer->node, sx - c->rootX, sy - c->rootY);
          if (src->dst_width > 0 && src->dst_height > 0) {
            wlr_scene_buffer_set_dest_size(buffer, src->dst_width, src->dst_height);
          }
          if (src->src_box.width > 0 && src->src_box.height > 0) {
            wlr_scene_buffer_set_source_box(buffer, &src->src_box);
          }
          wlr_scene_buffer_set_fill_box(buffer, &src->fill_box);
          wlr_scene_buffer_set_transform(buffer, src->transform);
          wlr_scene_buffer_set_corner_radii(buffer, src->corners);
          wlr_scene_buffer_set_corner_box(buffer, &src->corner_box);
          wlr_scene_buffer_set_opacity(buffer, src->opacity);
          wlr_scene_node_set_clip_region(&buffer->node, wlr_scene_node_get_clip_region(&src->node));
          wlr_scene_buffer_copy_color(buffer, src);
          buffer->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
          wlr_scene_node_set_capture_excluded(&buffer->node, wlr_scene_node_capture_excluded(&src->node));
          if (c->dsk != nullptr) {
            const wlr_scene_surface* surface = wlr_scene_surface_try_from_buffer(src);
            if (surface != nullptr ? c->dsk->secureTree(surface->surface) : c->dsk->secureCopy(src)) {
              c->dsk->markSecureCopy(buffer);
            }
          }
          c->buffers.push_back(buffer);
        },
        &copy
    );
    return std::move(copy.buffers);
  }

} // namespace andromeda
