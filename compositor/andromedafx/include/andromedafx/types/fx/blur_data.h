#ifndef TYPES_FX_BLUR_DATA_H
#define TYPES_FX_BLUR_DATA_H

#include <stdbool.h>
#include <wlr/util/addon.h>

struct blur_data {
  int num_passes;
  float radius;
  float noise;
  float brightness;
  float contrast;
  float saturation;
};

struct blur_data blur_data_get_default(void);

bool is_scene_blur_enabled(const struct blur_data* blur_data);

bool blur_data_should_parameters_blur_effects(const struct blur_data* blur_data);

struct blur_data blur_data_apply_strength(const struct blur_data* blur_data, float strength);

// The blur whose size in buffer px on an output of `scale` matches this one's at scale 1.
struct blur_data blur_data_at_scale(const struct blur_data* blur_data, float scale);

// The same kernel without the colour grade: role glass sets its own colour.
struct blur_data blur_data_ungraded(const struct blur_data* blur_data);

// The blur role glass draws over live content for `applied`, the scene's blur at the glass's strength: without its
// grade, and never less than the lightest pass.
struct blur_data blur_data_role_glass_live(const struct blur_data* applied);

// The Gaussian sigma, in buffer px, that this blur looks like.
float blur_data_sigma(const struct blur_data* blur_data);

// Whether this blur is smooth enough to store at half the width and height and read back with a bilinear filter.
bool blur_data_fits_half_size(const struct blur_data* blur_data);

// How far, in buffer px, a change under this blur can still be seen in it; 0 when it does not blur.
int blur_data_reach(const struct blur_data* blur_data);

// The strength whose blur comes closest to a Gaussian of `sigma` buffer px; 1 when that is past the full blur.
float blur_data_strength_for_sigma(const struct blur_data* ref_blur_data, float sigma);

#endif
