#ifndef FX_RENDER_PASS_H
#define FX_RENDER_PASS_H

#include <stdbool.h>
#include <andromedafx/render/pass.h>
#include <wlr/render/interface.h>
#include <wlr/render/pass.h>
#include <wlr/util/box.h>

struct fx_render_texture_options fx_render_texture_options_default(const struct wlr_render_texture_options* base);

struct fx_render_perspective_texture_options
fx_render_perspective_texture_options_default(const struct wlr_render_texture_options* base);

// The bounds the perspective texture and shadow passes draw for a homography, in its target space; false when the
// card is degenerate or reaches the eye plane.
bool fx_perspective_texture_bounds(
    const float homography[9], float card_width, float card_height, float border_width, struct wlr_box* box
);
bool fx_perspective_shadow_bounds(
    const float homography[9], float card_width, float card_height, float offset_x, float offset_y, float blur_sigma,
    struct wlr_box* box
);
// The upright box in the homography's target space that a card covers in full, clear of its corners and antialiased
// edges; false when it has none.
bool fx_perspective_solid_box(
    const float homography[9], float card_width, float card_height, float corner_radius, struct wlr_box* box
);

struct fx_render_rect_options fx_render_rect_options_default(const struct wlr_render_rect_options* base);

struct fx_gles_render_pass* fx_begin_buffer_pass(
    struct fx_framebuffer* buffer, struct wlr_egl_context* prev_ctx, struct fx_render_timer* timer,
    struct wlr_drm_syncobj_timeline* signal_timeline, uint64_t signal_point,
    struct wlr_color_transform* color_transform, struct fx_offscreen_buffers* output_buffers,
    enum wlr_color_transfer_function pq_sdr_transfer
);

#endif
