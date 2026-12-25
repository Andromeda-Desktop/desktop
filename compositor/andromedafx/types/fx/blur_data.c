#include "andromedafx/types/fx/blur_data.h"

#include <math.h>

struct blur_data blur_data_get_default(void) {
  return (struct blur_data){
      .radius = 5,
      .num_passes = 3,
      .noise = 0.02,
      .brightness = 0.9,
      .contrast = 0.9,
      .saturation = 1.1,
  };
}

bool is_scene_blur_enabled(const struct blur_data* blur_data) { return blur_data->radius > 0 && blur_data->num_passes > 0; }

bool blur_data_should_parameters_blur_effects(const struct blur_data* blur_data) {
  return blur_data->brightness != 1.0f
      || blur_data->saturation != 1.0f
      || blur_data->contrast != 1.0f
      || blur_data->noise > 0.0f;
}

static int blur_data_calc_size(const struct blur_data* blur_data) { return pow(2, blur_data->num_passes + 1) * blur_data->radius; }

static float lerp(float a, float b, float f) { return (a * (1.0 - f)) + (b * f); }

static void adjust_post_effects(struct blur_data* blur_data, float strength) {
  blur_data->brightness = lerp(1.0, blur_data->brightness, strength);
  blur_data->contrast = lerp(1.0, blur_data->contrast, strength);
  blur_data->noise = lerp(0.0, blur_data->noise, strength);
  blur_data->saturation = lerp(1.0, blur_data->saturation, strength);
}

// The radius at which `passes` passes have this sigma (the inverse of blur_data_sigma); 0 when they always have more.
static float blur_data_radius_for_sigma(int passes, float sigma) {
  return sqrtf(fmaxf((sigma * sigma / (powf(4.0f, passes) - 1.0f) - 0.3f) * 18.0f / 5.0f, 0.0f));
}

struct blur_data blur_data_apply_strength(const struct blur_data* ref_blur_data, float strength) {
  struct blur_data blur_data = *ref_blur_data;

  if (strength >= 1.0f) {
    adjust_post_effects(&blur_data, 1.0f);
    return blur_data;
  } else if (strength <= 0.0f) {
    adjust_post_effects(&blur_data, 0.0f);
    blur_data.num_passes = 0;
    blur_data.radius = 0.0f;
    return blur_data;
  }

  // Calculate the new blur strength from the new alpha multiplied blur size
  // Also make sure that the values are never larger than the initial values
  int new_size = blur_data_calc_size(ref_blur_data) * strength;
  blur_data.num_passes = fmax(0, fmin(ref_blur_data->num_passes, ceilf(log2(new_size / ref_blur_data->radius))));
  blur_data.radius = fmax(0, fmin(ref_blur_data->radius, new_size / pow(2, blur_data.num_passes + 1)));

  // Two passes with a small step draw the same sigma closer to a Gaussian than one with a wide step, and glass reads
  // them once per pixel instead of eight times (blur_reads_once). Under 0.8 the steps are too small to smooth.
  if (blur_data.num_passes == 1 && ref_blur_data->num_passes >= 2) {
    const float sigma = blur_data_sigma(&blur_data);
    const float radius = blur_data_radius_for_sigma(2, sigma);
    if (radius >= 0.8f) {
      blur_data.num_passes = 2;
      blur_data.radius = radius;
    }
  }

  adjust_post_effects(&blur_data, strength);

  return blur_data;
}

struct blur_data blur_data_at_scale(const struct blur_data* ref_blur_data, float scale) {
  struct blur_data blur_data = *ref_blur_data;
  if (scale == 1.0f || scale <= 0.0f || !is_scene_blur_enabled(&blur_data)) {
    return blur_data;
  }
  const float size = blur_data_calc_size(ref_blur_data) * scale;
  blur_data.num_passes += (int)fmax(0.0, ceil(log2(scale) - 0.01));
  blur_data.radius = size / pow(2, blur_data.num_passes + 1);
  return blur_data;
}

struct blur_data blur_data_ungraded(const struct blur_data* blur_data) {
  return (struct blur_data){
      .num_passes = blur_data->num_passes,
      .radius = blur_data->radius,
      .noise = 0.0f,
      .brightness = 1.0f,
      .contrast = 1.0f,
      .saturation = 1.0f,
  };
}

struct blur_data blur_data_role_glass_live(const struct blur_data* applied) {
  struct blur_data role = blur_data_ungraded(applied);
  if (!is_scene_blur_enabled(&role)) {
    // A 2 x 2 average: the sharp backdrop would need a full-size copy allocated in the middle of the fade that starts
    // without a blur.
    role.num_passes = 1;
    role.radius = 0.01f;
  }
  return role;
}

float blur_data_sigma(const struct blur_data* blur_data) {
  // The variance the downsample and upsample kernels (blur1.frag, blur2.frag) add over all passes, plus that of their
  // bilinear reads: within 0.35 px of the drawn step response at every size.
  const float levels = powf(4.0f, blur_data->num_passes) - 1.0f;
  return blur_data->radius > 0.0f ? sqrtf(levels * (5.0f / 18.0f * blur_data->radius * blur_data->radius + 0.3f)) : 0.0f;
}

bool blur_data_fits_half_size(const struct blur_data* blur_data) {
  // The last upsample only resamples the half-resolution level (blur_reads_once), and noise has a value per pixel.
  return blur_data->num_passes >= 2 && blur_data->noise == 0.0f;
}

int blur_data_reach(const struct blur_data* blur_data) {
  // Past three sigma (and two pixels, for the smallest radii) the kernels weigh under 1/3600 on each side: black
  // turning white there on all four sides moves an 8-bit value by less than half a step at saturation 1.8.
  const float sigma = blur_data_sigma(blur_data);
  // A half-size blur renders two pixels around the clip, rounded out to its texels, for the bilinear read.
  const int margin = blur_data_fits_half_size(blur_data) ? 6 : 2;
  return sigma > 0.0f ? (int)ceilf(3.0f * sigma) + margin : 0;
}

float blur_data_strength_for_sigma(const struct blur_data* ref_blur_data, float sigma) {
  const int full = blur_data_calc_size(ref_blur_data);
  float best = 0.0f;
  float error = sigma;
  // The size where each pass count comes closest; a count draws the sizes from 2^(count-1) to 2^count radii.
  for (int passes = 1; passes <= ref_blur_data->num_passes && full > 0; passes++) {
    const float radius = blur_data_radius_for_sigma(passes, sigma);
    const int most = passes == ref_blur_data->num_passes ? full : (int)(ref_blur_data->radius * powf(2.0f, passes));
    const int least = (int)(ref_blur_data->radius * powf(2.0f, passes - 1)) + 1;
    const int size = (int)fminf(fmaxf(roundf(radius * powf(2.0f, passes + 1)), (float)least), (float)most);
    // Half a size step keeps blur_data_apply_strength's truncation on this size.
    const float strength = fminf(((float)size + 0.5f) / (float)full, 1.0f);
    const struct blur_data applied = blur_data_apply_strength(ref_blur_data, strength);
    const float miss = fabsf(blur_data_sigma(&applied) - sigma);
    if (miss < error) {
      error = miss;
      best = strength;
    }
  }
  return best;
}
