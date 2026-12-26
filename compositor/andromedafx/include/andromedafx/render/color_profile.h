#ifndef ANDROMEDAFX_RENDER_COLOR_PROFILE_H
#define ANDROMEDAFX_RENDER_COLOR_PROFILE_H

#include <stddef.h>
#include <stdint.h>

struct wlr_color_primaries;
struct wlr_color_transform;
struct wlr_render_pass;

#ifdef __cplusplus
extern "C" {
#endif

// The table is a texture dim * dim wide.
#define FX_COLOR_LUT_3D_MAX_DIM 45

/**
 * A color transform of one table over the color cube, `dim` steps along each
 * channel: red varies fastest, then green, then blue, three values a step.
 * It takes and returns encoded color. A render pass with it blends its content
 * as a pass without a transform does.
 */
struct wlr_color_transform* fx_color_transform_init_lut_3d(size_t dim, const uint16_t* lut);

/**
 * The transform from desktop content (sRGB primaries, gamma 2.2) to a display
 * with the given ICC profile, including the calibration curves (vcgt) stored
 * in it. White stays the display's own white. Writes the profile's description
 * to `name`. NULL when the data is no RGB display profile, or without lcms2.
 */
struct wlr_color_transform*
fx_color_transform_init_display_icc(const void* data, size_t size, char* name, size_t name_size);

/**
 * The same for a display known only by its primaries and white, with gamma 2.2.
 */
struct wlr_color_transform* fx_color_transform_init_display_primaries(const struct wlr_color_primaries* primaries);

/**
 * Make later imports of the pass's target read what was drawn, before the
 * pass's color transform (wlr_scene_output_state_options.capture_sdr does it
 * for a scene).
 */
void fx_render_pass_capture_untransformed(struct wlr_render_pass* render_pass);

#ifdef __cplusplus
}
#endif

#endif
