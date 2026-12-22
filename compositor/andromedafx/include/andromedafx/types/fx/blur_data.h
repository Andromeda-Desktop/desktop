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

bool is_scene_blur_enabled(struct blur_data* blur_data);

bool blur_data_should_parameters_blur_effects(struct blur_data* blur_data);

int blur_data_calc_size(const struct blur_data* blur_data);

struct blur_data blur_data_apply_strength(struct blur_data* blur_data, float strength);

// The same kernel without the colour grade: role glass sets its own colour.
struct blur_data blur_data_ungraded(const struct blur_data* blur_data);

// The Gaussian sigma, in buffer px, that this blur looks like.
float blur_data_sigma(const struct blur_data* blur_data);

// The strength whose blur comes closest to a Gaussian of `sigma` buffer px; 1 when that is past the full blur.
float blur_data_strength_for_sigma(struct blur_data* ref_blur_data, float sigma);

#endif
