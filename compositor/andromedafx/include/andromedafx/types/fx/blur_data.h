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

int blur_data_calc_size(const struct blur_data* blur_data);

struct blur_data blur_data_apply_strength(const struct blur_data* blur_data, float strength);

// The passes blur_data_at_scale adds at this output scale.
int blur_data_scale_passes(float scale);

// The scene's blur is in logical px; an output renders it at its scale with the same radius and log2(scale) more passes.
struct blur_data blur_data_at_scale(const struct blur_data* blur_data, float scale);

#endif
