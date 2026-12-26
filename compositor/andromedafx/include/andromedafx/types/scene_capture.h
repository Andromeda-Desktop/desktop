#ifndef ANDROMEDAFX_TYPES_SCENE_CAPTURE_H
#define ANDROMEDAFX_TYPES_SCENE_CAPTURE_H

#include <wlr/types/wlr_ext_image_capture_source_v1.h>

/**
 * Set the render scale of a source created with
 * wlr_ext_image_capture_source_v1_create_with_scene_node().
 * The scale must be finite and positive. Active sessions receive updated buffer
 * constraints and a new frame; idle sources do not render until started.
 */
void andromedafx_scene_capture_source_set_scale(struct wlr_ext_image_capture_source_v1* source, float scale);

/**
 * Limit the buffers of a scene node source to max_width x max_height. A node
 * larger than that at the source's scale renders at a reduced scale into the
 * largest buffer that fits and keeps its aspect; a smaller node keeps its
 * native size. Both bounds must be positive.
 */
void andromedafx_scene_capture_source_set_bounds(
    struct wlr_ext_image_capture_source_v1* source, uint32_t max_width, uint32_t max_height
);

/**
 * Move a scene node source to another allocator and renderer. Call it before
 * the ones it was created with are destroyed.
 */
bool andromedafx_scene_capture_source_init_render(
    struct wlr_ext_image_capture_source_v1* source, struct wlr_allocator* allocator, struct wlr_renderer* renderer
);

/**
 * Destroy a source created with
 * wlr_ext_image_capture_source_v1_create_with_scene_node() before its node.
 * The source's destroy signal fires first.
 */
void andromedafx_scene_capture_source_destroy(struct wlr_ext_image_capture_source_v1* source);

/**
 * Draw the node's subtree once, at `scale`, into a new `format` buffer with a
 * transparent ground. `extents` gets the box the buffer shows, relative to the
 * node, in logical px. Returns a locked buffer that carries the draw's fence,
 * or NULL.
 */
struct wlr_buffer* andromedafx_scene_node_render(
    struct wlr_scene_node* node, float scale, uint32_t format, struct wl_event_loop* event_loop,
    struct wlr_allocator* allocator, struct wlr_renderer* renderer, struct wlr_box* extents
);

#endif
