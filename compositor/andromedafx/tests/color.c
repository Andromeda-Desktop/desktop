#define _GNU_SOURCE
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_render_thread.h"
#include "render_fixture.h"
#include "types/format_view.h"
#include "util/time.h"

#include <andromedafx/render/color_profile.h>
#include <andromedafx/render/frame_stats.h>

#include <drm/vgem_drm.h>
#include <fcntl.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/gles2.h>
#include <xf86drm.h>

static bool submit_solid_frame(struct wlr_render_pass* pass, int width, int height, float red) {
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = width, .height = height},
          .color = {.r = red, .g = 0.25f, .b = 0.5f, .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  return wlr_render_pass_submit(pass);
}

static float linear_to_pq(float value);
static float srgb_to_linear(float value);
static uint8_t to_u8(float value);
static bool codes_close(const uint8_t actual[static 4], const uint8_t expected[static 4], int tolerance);

// Unset scene colorimetry renders, explicit SDR metadata changes its PQ
// interpretation, and unsetting it restores the output's default curve.
static bool test_scene_unset_primaries(struct fixture* fixture) {
  bool ok = true;
  struct wlr_scene* scene = NULL;
  struct wlr_buffer* source = NULL;

  struct wlr_output_state enable_state;
  wlr_output_state_init(&enable_state);
  wlr_output_state_set_enabled(&enable_state, true);
  wlr_output_state_set_custom_mode(&enable_state, TEST_WIDTH, TEST_HEIGHT, 0);
  bool enabled = wlr_output_commit_state(fixture->output, &enable_state);
  wlr_output_state_finish(&enable_state);
  if (!check(enabled, "enable scene output")) {
    return false;
  }

  source = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(source != NULL, "allocate scene source buffer")) {
    return false;
  }

  const float grey[4] = {16.0f / 255.0f, 16.0f / 255.0f, 16.0f / 255.0f, 1.0f};
  struct wlr_render_pass* source_pass = wlr_renderer_begin_buffer_pass(fixture->renderer, source, NULL);
  if (!check(source_pass != NULL, "begin scene source pass")) {
    ok = false;
    goto out;
  }
  wlr_render_pass_add_rect(
      source_pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TEST_WIDTH, .height = TEST_HEIGHT},
          .color = {.r = grey[0], .g = grey[1], .b = grey[2], .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  if (!check(wlr_render_pass_submit(source_pass), "submit scene source pass")) {
    ok = false;
    goto out;
  }

  scene = wlr_scene_create();
  if (!check(scene != NULL, "create scene")) {
    ok = false;
    goto out;
  }
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  if (!check(scene_output != NULL, "create scene output")) {
    ok = false;
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(scene_output, false);

  struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_create(&scene->tree, source);
  if (!check(scene_buffer != NULL, "create scene buffer")) {
    ok = false;
    goto out;
  }
  ok = check(scene_buffer->primaries == 0, "new scene buffer leaves primaries unset") && ok;

  struct wlr_output_state render_state;
  wlr_output_state_init(&render_state);
  bool built = wlr_scene_output_build_state(scene_output, &render_state, NULL);
  ok = check(built, "render scene buffer with unset primaries") && ok;
  ok = check(
           built && (render_state.committed & WLR_OUTPUT_STATE_BUFFER) != 0 && render_state.buffer != NULL,
           "scene render produced an output buffer"
       )
      && ok;
  wlr_output_state_finish(&render_state);

  wlr_scene_output_set_sdr_white_level(scene_output, 203.0f);
  const struct {
    const char* name;
    enum wlr_color_transfer_function transfer_function;
  } metadata[] = {
      {"untagged scene buffer", 0},
      {"explicit sRGB scene buffer", WLR_COLOR_TRANSFER_FUNCTION_SRGB},
      {"scene buffer after unsetting sRGB", 0},
      {"explicit gamma 2.2 scene buffer", WLR_COLOR_TRANSFER_FUNCTION_GAMMA22},
  };
  for (size_t i = 0; i < sizeof(metadata) / sizeof(metadata[0]); i++) {
    wlr_scene_buffer_set_transfer_function(scene_buffer, metadata[i].transfer_function);
    wlr_output_state_init(&render_state);
    wlr_output_state_set_image_description(
        &render_state,
        &(struct wlr_output_image_description){
            .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
            .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
        }
    );
    uint8_t shown[4] = {0};
    built = wlr_scene_output_build_state(scene_output, &render_state, NULL)
        && render_state.buffer != NULL
        && fixture_read_display_pixel(fixture, render_state.buffer, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown);
    wlr_output_state_finish(&render_state);
    const float linear = metadata[i].transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB ? srgb_to_linear(grey[0])
                                                                                           : powf(grey[0], 2.2f);
    const int expected = to_u8(linear_to_pq(linear * 203.0f / 10000.0f));
    if (!check(built, metadata[i].name)) {
      ok = false;
    } else if (abs((int)shown[2] - expected) > 1) {
      fprintf(stderr, "%s on PQ: shows %u, expected %d\n", metadata[i].name, shown[2], expected);
      ok = false;
    }
  }

  // On a PQ output, the transform the scene builds from the image description
  // must reach the renderer as PQ, so a 16/255 rect decodes with gamma 2.2.
  // The opaque rect covers the buffer; it checks the transform, not the buffer.
  if (!check(wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, grey) != NULL, "create PQ scene rect")) {
    ok = false;
    goto out;
  }
  wlr_output_state_init(&render_state);
  wlr_output_state_set_image_description(
      &render_state,
      &(struct wlr_output_image_description){
          .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
          .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
      }
  );
  uint8_t shown[4] = {0};
  built = wlr_scene_output_build_state(scene_output, &render_state, NULL)
      && render_state.buffer != NULL
      && fixture_read_display_pixel(fixture, render_state.buffer, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown);
  wlr_output_state_finish(&render_state);
  const int expected = to_u8(linear_to_pq(powf(16.0f / 255.0f, 2.2f) * 203.0f / 10000.0f));
  if (!check(built, "render scene on a PQ output")) {
    ok = false;
  } else if (abs((int)shown[2] - expected) > 1) {
    fprintf(stderr, "scene rect on PQ: shows %u, gamma 2.2 expects %d\n", shown[2], expected);
    ok = false;
  }

out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  return ok;
}

static size_t output_lut_count(struct fixture* fixture) {
  size_t count = 0;
  struct fx_output_lut* lut;
  wl_list_for_each(lut, &fx_get_renderer(fixture->renderer)->output_luts, link) { count++; }
  return count;
}

static bool render_texture(
    struct fixture* fixture, int width, int height, uint32_t output_format, uint32_t input_format,
    uint32_t input_stride, const void* input_data, enum wlr_color_transfer_function input_tf,
    const struct wlr_color_primaries* input_primaries, const float* luminance_multiplier,
    struct wlr_color_transform* output_transform, struct blur_data* blur_data, bool save_restore, uint32_t read_format,
    uint32_t read_stride, void* read_data
) {
  struct wlr_texture* texture =
      wlr_texture_from_pixels(fixture->renderer, input_format, input_stride, 1, 1, input_data);
  if (!check(texture != NULL, "create input texture")) {
    return false;
  }
  struct wlr_buffer* output = create_output_buffer(fixture, output_format, width, height);
  if (!check(output != NULL, "allocate output buffer")) {
    wlr_texture_destroy(texture);
    return false;
  }

  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(
      fixture->renderer, output,
      &(struct wlr_buffer_pass_options){
          .color_transform = output_transform,
      }
  );
  if (!check(pass != NULL, "begin render pass")) {
    wlr_buffer_drop(output);
    wlr_texture_destroy(texture);
    return false;
  }

  struct wlr_box box = {.width = width, .height = height};
  pixman_region32_t region;
  pixman_region32_init_rect(&region, 0, 0, width, height);
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = box,
          .color = {.a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  wlr_render_pass_add_texture(
      pass,
      &(struct wlr_render_texture_options){
          .texture = texture,
          .dst_box = box,
          .clip = &region,
          .transform = WL_OUTPUT_TRANSFORM_NORMAL,
          .filter_mode = WLR_SCALE_FILTER_NEAREST,
          .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
          .transfer_function = input_tf,
          .primaries = input_primaries,
          .luminance_multiplier = luminance_multiplier,
      }
  );

  bool ok = true;
  if (blur_data != NULL) {
    ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "initialize FP16 effect buffers");
    if (ok) {
      const float opacity = 1.0f;
      struct fx_render_blur_pass_options blur_options = {
          .tex_options =
              {
                  .base =
                      {
                          .dst_box = box,
                          .clip = &region,
                          .transform = WL_OUTPUT_TRANSFORM_NORMAL,
                          .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                          .alpha = &opacity,
                      },
                  .clip_box = &box,
              },
          .blur_data = blur_data,
          .blur_strength = 1.0f,
      };
      fx_render_pass_add_blur(fx_get_render_pass(pass), &blur_options);
    }
  }
  if (ok && save_restore) {
    // Mirror the blur-artifact compensation in wlr_scene_output_build_state:
    // the padding pixels are copied out of the pass target before the scene
    // renders and copied back afterwards.
    struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
    ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "initialize save/restore buffers");
    struct fx_framebuffer* saved = NULL;
    if (ok) {
      saved = fx_render_pass_blur_saved_pixels_buffer(fx_pass);
      ok = check(saved != NULL, "allocate save/restore buffer");
    }
    if (ok) {
      fx_render_pass_read_to_buffer(fx_pass, &region, saved, fx_pass->buffer);
      fx_render_pass_read_to_buffer(fx_pass, &region, fx_pass->buffer, saved);
    }
  }
  pixman_region32_fini(&region);
  ok = wlr_render_pass_submit(pass) && ok;
  wlr_texture_destroy(texture);
  if (ok) {
    ok = check(read_buffer(fixture, output, read_format, read_stride, read_data), "read output buffer");
  }
  wlr_buffer_drop(output);
  return ok;
}

static float srgb_to_linear(float value) {
  return value <= 0.04045f ? value / 12.92f : powf((value + 0.055f) / 1.055f, 2.4f);
}

static float linear_to_srgb(float value) {
  return value <= 0.0031308f ? value * 12.92f : 1.055f * powf(value, 1.0f / 2.4f) - 0.055f;
}

static float linear_to_pq(float value) {
  const float c1 = 0.8359375f;
  const float c2 = 18.8515625f;
  const float c3 = 18.6875f;
  const float m = 78.84375f;
  const float n = 0.1593017578125f;
  float powered = powf(fminf(fmaxf(value, 0.0f), 1.0f), n);
  return powf((c1 + c2 * powered) / (1.0f + c3 * powered), m);
}

static uint8_t to_u8(float value) { return lroundf(fminf(fmaxf(value, 0.0f), 1.0f) * 255.0f); }

static uint16_t float_to_half(float value) {
  union {
    float value;
    uint32_t bits;
  } input = {.value = value};
  uint32_t sign = (input.bits >> 16) & 0x8000;
  int exponent = ((input.bits >> 23) & 0xFF) - 127 + 15;
  uint32_t mantissa = input.bits & 0x7FFFFF;
  if (exponent <= 0) {
    return sign;
  }
  if (exponent >= 31) {
    return sign | 0x7C00;
  }
  return sign | (exponent << 10) | (mantissa >> 13);
}

static void apply_matrix(float out[static 3], const float matrix[static 9], const float in[static 3]) {
  for (size_t row = 0; row < 3; row++) {
    out[row] = matrix[row * 3] * in[0] + matrix[row * 3 + 1] * in[1] + matrix[row * 3 + 2] * in[2];
  }
}

static bool check_matrix_near(const float actual[static 9], const float expected[static 9], const char* label) {
  for (size_t i = 0; i < 9; i++) {
    if (!isfinite(actual[i]) || fabsf(actual[i] - expected[i]) > 0.0003f) {
      fprintf(stderr, "FAIL: %s coefficient %zu expected %.6f, got %.6f\n", label, i, expected[i], actual[i]);
      return false;
    }
  }
  return true;
}

struct format_buffer {
  struct wlr_buffer base;
  uint32_t format;
};

static void format_buffer_destroy(struct wlr_buffer* base) {
  struct format_buffer* buffer = wl_container_of(base, buffer, base);
  free(buffer);
}

static bool format_buffer_get_dmabuf(struct wlr_buffer* base, struct wlr_dmabuf_attributes* attribs) {
  struct format_buffer* buffer = wl_container_of(base, buffer, base);
  *attribs = (struct wlr_dmabuf_attributes){
      .width = base->width, .height = base->height, .format = buffer->format, .n_planes = 1, .fd = {-1, -1, -1, -1},
  };
  return true;
}

static const struct wlr_buffer_impl format_buffer_impl = {
    .destroy = format_buffer_destroy,
    .get_dmabuf = format_buffer_get_dmabuf,
};

// A video frame in any YCbCr layout hides what lies under it, unless the layout carries alpha.
static bool test_yuv_opaque(void) {
  static const struct {
    const char* name;
    uint32_t format;
    bool opaque;
  } cases[] = {
      {"YUYV", DRM_FORMAT_YUYV, true}, {"UYVY", DRM_FORMAT_UYVY, true},  {"NV12", DRM_FORMAT_NV12, true},
      {"NV16", DRM_FORMAT_NV16, true}, {"P012", DRM_FORMAT_P012, true},  {"AYUV", DRM_FORMAT_AYUV, false},
      {"Y410", DRM_FORMAT_Y410, false}, {"ARGB8888", DRM_FORMAT_ARGB8888, false},
  };
  bool ok = true;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    struct format_buffer* buffer = calloc(1, sizeof(*buffer));
    if (buffer == NULL) {
      return false;
    }
    wlr_buffer_init(&buffer->base, &format_buffer_impl, 16, 16);
    buffer->format = cases[i].format;
    if (wlr_buffer_is_opaque(&buffer->base) != cases[i].opaque) {
      fprintf(stderr, "FAIL: %s is %s\n", cases[i].name, cases[i].opaque ? "not opaque" : "opaque");
      ok = false;
    }
    wlr_buffer_drop(&buffer->base);
  }
  return ok;
}

// These calculations need no renderer. In particular, a uniform dimming ramp
// must retain its brightness instead of normalizing the adapted white to Y=1.
static bool test_hdr_white_point_math(void) {
  const float neutral[3] = {1.0f, 1.0f, 1.0f};
  const float identity[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  float matrix[9];
  color_transform_sdr_white_point_matrix(matrix, neutral);
  bool ok = check_matrix_near(matrix, identity, "neutral HDR white");

  const float warm[3] = {1.0f, 0.8f, 0.5f};
  // Bradford adaptation in linear sRGB from D65 to this warm white. The
  // off-diagonal coefficients distinguish adaptation from RGB channel gains.
  const float expected[9] = {
      0.78192648f, 0.19335100f,  0.02472252f,  -0.00933757f, 0.60599629f,
      0.00716862f, -0.01052950f, -0.03506980f, 0.25964044f,
  };
  color_transform_sdr_white_point_matrix(matrix, warm);
  ok = check_matrix_near(matrix, expected, "warm Bradford adaptation") && ok;
  const float reference[3] = {1.0f, 1.0f, 1.0f};
  const float highlight[3] = {8.0f, 8.0f, 8.0f};
  float adapted_reference[3], adapted_highlight[3];
  apply_matrix(adapted_reference, matrix, reference);
  apply_matrix(adapted_highlight, matrix, highlight);
  for (size_t channel = 0; channel < 3; channel++) {
    ok = check(
             fabsf(adapted_reference[channel] - srgb_to_linear(warm[channel])) < 0.0003f,
             "adapted reference white decodes the SDR endpoint in linear light"
         )
        && ok;
    ok = check(
             fabsf(adapted_highlight[channel] - 8.0f * adapted_reference[channel]) < 0.0003f,
             "HDR highlights retain their ratio to reference white"
         )
        && ok;
  }
  ok = check(adapted_highlight[0] > 1.0f, "HDR white adaptation retains highlight headroom") && ok;

  const float dim[3] = {0.5f, 0.5f, 0.5f};
  const float dim_level = srgb_to_linear(0.5f);
  const float dim_matrix[9] = {dim_level, 0.0f, 0.0f, 0.0f, dim_level, 0.0f, 0.0f, 0.0f, dim_level};
  color_transform_sdr_white_point_matrix(matrix, dim);
  ok = check_matrix_near(matrix, dim_matrix, "uniform SDR dimming endpoint") && ok;

  const float black[3] = {0.0f, 0.0f, 0.0f};
  const float zero[9] = {0};
  color_transform_sdr_white_point_matrix(matrix, black);
  return check_matrix_near(matrix, zero, "black SDR endpoint") && ok;
}

static float pq_to_linear(float value) {
  const float c1 = 0.8359375f;
  const float c2 = 18.8515625f;
  const float c3 = 18.6875f;
  const float m = 78.84375f;
  const float n = 0.1593017578125f;
  const float powered = powf(value, 1.0f / m);
  return powf(fmaxf(powered - c1, 0.0f) / (c2 - c3 * powered), 1.0f / n);
}

static bool render_white_point_scene(
    struct fixture* fixture, struct wlr_scene_output* scene_output, bool hdr, uint8_t display[static 2][4],
    uint8_t capture[static 2][4]
) {
  const int cursor_locks = fixture->output->software_cursor_locks;
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  const struct wlr_output_image_description description = {
      .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
      .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
  };
  bool ok = check(wlr_output_state_set_image_description(&state, hdr ? &description : NULL), "stage test output mode");
  const struct wlr_scene_output_state_options options = {.capture_sdr = true};
  ok = ok && check(wlr_scene_output_build_state(scene_output, &state, &options), "render white-point scene");
  ok = check(fixture->output->software_cursor_locks == cursor_locks, "pending HDR frame restores live cursor policy")
      && ok;
  if (ok) {
    ok = check(state.buffer != NULL, "white-point render produces a buffer");
  }
  for (size_t sample = 0; ok && sample < 2; sample++) {
    const int x = sample == 0 ? TEST_WIDTH / 4 : TEST_WIDTH * 3 / 4;
    ok = fixture_read_display_pixel(fixture, state.buffer, x, TEST_HEIGHT / 2, display[sample])
        && fixture_read_pixel(fixture, state.buffer, x, TEST_HEIGHT / 2, capture[sample]);
  }
  if (ok) {
    // Headless outputs do not advertise HDR. Present the rendered buffer while
    // leaving the test description pending, as in test_scene_unset_primaries.
    // This consumes the frame's damage so the next setter must schedule it.
    struct wlr_output_state present = state;
    present.committed &= ~WLR_OUTPUT_STATE_IMAGE_DESCRIPTION;
    ok = check(wlr_output_commit_state(fixture->output, &present), "present white-point test buffer");
  }
  wlr_output_state_finish(&state);
  return ok;
}

static bool check_white_point_pixels(
    const uint8_t display[static 2][4], const float white[static 3], const uint8_t source_codes[static 2]
) {
  // Linear sRGB to BT.2020, independently rounded from the standard primary
  // conversion. A neutral source becomes this target white before PQ encoding.
  const float to_bt2020[9] = {
      0.627404f, 0.329283f, 0.043313f, 0.069097f, 0.919540f, 0.011362f, 0.016392f, 0.088013f, 0.895595f,
  };
  const float linear_white[3] = {
      srgb_to_linear(white[0]),
      srgb_to_linear(white[1]),
      srgb_to_linear(white[2]),
  };
  float target_white[3];
  apply_matrix(target_white, to_bt2020, linear_white);
  bool ok = true;
  for (size_t sample = 0; sample < 2; sample++) {
    const float absolute_light = pq_to_linear(source_codes[sample] / 255.0f);
    for (size_t channel = 0; channel < 3; channel++) {
      const int expected = to_u8(linear_to_pq(target_white[channel] * absolute_light));
      const int actual = display[sample][2 - channel];
      if (abs(actual - expected) > 2) {
        fprintf(
            stderr, "FAIL: PQ sample %zu channel %zu expected %d from linear adaptation, got %d\n", sample, channel,
            expected, actual
        );
        ok = false;
      }
    }
  }
  return ok;
}

// Exercise the scene's output transform with tagged PQ content, unchanged
// capture values, and white-point changes while the source stays still.
static bool test_hdr_white_point(struct fixture* fixture) {
  bool ok = true;
  struct wlr_scene* scene = NULL;
  struct wlr_buffer* source = NULL;
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  const bool enabled = wlr_output_commit_state(fixture->output, &enable);
  wlr_output_state_finish(&enable);
  if (!check(enabled, "enable white-point scene output")) {
    return false;
  }

  source = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(source != NULL, "allocate tagged PQ scene source")) {
    return false;
  }
  const uint8_t source_codes[2] = {to_u8(linear_to_pq(203.0f / 10000.0f)), to_u8(linear_to_pq(1000.0f / 10000.0f))};
  struct wlr_render_pass* paint = wlr_renderer_begin_buffer_pass(fixture->renderer, source, NULL);
  if (!check(paint != NULL, "begin tagged PQ source paint")) {
    ok = false;
    goto out;
  }
  for (size_t sample = 0; sample < 2; sample++) {
    const float code = source_codes[sample] / 255.0f;
    wlr_render_pass_add_rect(
        paint,
        &(struct wlr_render_rect_options){
            .box = {.x = sample * (TEST_WIDTH / 2), .width = TEST_WIDTH / 2, .height = TEST_HEIGHT},
            .color = {.r = code, .g = code, .b = code, .a = 1.0f},
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
        }
    );
  }
  if (!check(wlr_render_pass_submit(paint), "paint PQ reference white and highlight")) {
    ok = false;
    goto out;
  }

  scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  struct wlr_scene_buffer* content = scene != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  if (!check(scene_output != NULL && content != NULL, "create tagged PQ scene")) {
    ok = false;
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(scene_output, false);
  wlr_scene_output_set_sdr_white_level(scene_output, 203.0f);
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ);
  wlr_scene_buffer_set_primaries(content, WLR_COLOR_NAMED_PRIMARIES_BT2020);
  uint8_t baseline[2][4], baseline_capture[2][4], shown[2][4], captured[2][4], initial_sdr[2][4];
  const float neutral[3] = {1.0f, 1.0f, 1.0f};
  // Allocate the headless output's swapchain in its supported SDR mode before
  // rendering pending HDR descriptions through that same swapchain.
  if (!render_white_point_scene(fixture, scene_output, false, initial_sdr, captured)) {
    ok = false;
    goto out;
  }
  if (!render_white_point_scene(fixture, scene_output, true, baseline, baseline_capture)) {
    ok = false;
    goto out;
  }
  ok = check_white_point_pixels(baseline, neutral, source_codes) && ok;
  ok = check(!wlr_scene_output_needs_frame(scene_output), "presented static scene has no pending frame") && ok;

  const float warm[3] = {1.0f, 0.8f, 0.5f};
  wlr_scene_output_set_hdr_white_point(scene_output, warm);
  ok = check(wlr_scene_output_needs_frame(scene_output), "warming a static scene schedules a new frame") && ok;
  // Reject the target format after the pending HDR cursor policy is selected.
  // A failed transition must leave the running SDR output's lock count intact.
  const int cursor_locks = fixture->output->software_cursor_locks;
  struct wlr_output_state rejected;
  wlr_output_state_init(&rejected);
  const struct wlr_output_image_description hdr_description = {
      .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
      .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
  };
  wlr_output_state_set_image_description(&rejected, &hdr_description);
  wlr_output_state_set_render_format(&rejected, DRM_FORMAT_INVALID);
  ok = check(!wlr_scene_output_build_state(scene_output, &rejected, NULL), "invalid target rejects an HDR frame") && ok;
  ok = check(
           fixture->output->software_cursor_locks == cursor_locks,
           "failed HDR frame restores the running output's cursor locks"
       )
      && ok;
  wlr_output_state_finish(&rejected);
  if (!render_white_point_scene(fixture, scene_output, true, shown, captured)) {
    ok = false;
    goto out;
  }
  ok = check_white_point_pixels(shown, warm, source_codes) && ok;
  for (size_t sample = 0; sample < 2; sample++) {
    ok = check(codes_close(captured[sample], baseline_capture[sample], 1), "warming leaves SDR capture neutral") && ok;
  }
  ok = check(shown[1][2] > shown[0][2] + 20, "warm HDR highlight remains brighter than reference white") && ok;

  const float warmer[3] = {1.0f, 0.65f, 0.3f};
  wlr_scene_output_set_hdr_white_point(scene_output, warmer);
  if (!render_white_point_scene(fixture, scene_output, true, shown, captured)) {
    ok = false;
    goto out;
  }
  ok = check_white_point_pixels(shown, warmer, source_codes) && ok;

  wlr_scene_output_set_hdr_white_point(scene_output, neutral);
  ok = check(wlr_scene_output_needs_frame(scene_output), "resetting warmth schedules a new frame") && ok;
  if (!render_white_point_scene(fixture, scene_output, true, shown, captured)) {
    ok = false;
    goto out;
  }
  for (size_t sample = 0; sample < 2; sample++) {
    ok = check(codes_close(shown[sample], baseline[sample], 1), "reset restores the original HDR display values") && ok;
  }

  if (!render_white_point_scene(fixture, scene_output, false, baseline, baseline_capture)) {
    ok = false;
    goto out;
  }
  for (size_t sample = 0; sample < 2; sample++) {
    ok = check(
             codes_close(baseline[sample], initial_sdr[sample], 1),
             "returning from HDR restores the original SDR highlight mapping"
         )
        && ok;
  }
  for (size_t channel = 0; channel < 3; channel++) {
    ok = check(
             baseline[0][channel] < baseline[1][channel] && baseline[1][channel] < 255,
             "returning from HDR preserves distinct SDR highlights without clipping"
         )
        && ok;
  }
  wlr_scene_output_set_hdr_white_point(scene_output, warm);
  if (!render_white_point_scene(fixture, scene_output, false, shown, captured)) {
    ok = false;
    goto out;
  }
  for (size_t sample = 0; sample < 2; sample++) {
    ok = check(codes_close(shown[sample], baseline[sample], 1), "HDR white point leaves SDR rendering unchanged") && ok;
  }

out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  return ok;
}

static bool render_sdr_alpha_scene(
    struct fixture* fixture, struct wlr_scene_output* scene_output, int expected, const char* label
) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  bool ok = check(wlr_scene_output_build_state(scene_output, &state, NULL), "render SDR alpha scene");
  ok = check(state.buffer != NULL, "SDR alpha render produces a buffer") && ok;
  uint8_t shown[4] = {0};
  if (ok) {
    ok = fixture_read_display_pixel(fixture, state.buffer, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown);
  }
  if (ok) {
    ok = check(wlr_output_commit_state(fixture->output, &state), "present SDR alpha scene");
    for (size_t channel = 0; channel < 3; channel++) {
      if (abs((int)shown[channel] - expected) > 1) {
        fprintf(stderr, "FAIL: %s channel %zu expected %d, got %u\n", label, channel, expected, shown[channel]);
        ok = false;
      }
    }
  }
  wlr_output_state_finish(&state);
  return ok;
}

// HDR white-point state must not switch an SDR desktop to linear blending.
// Exercise actual translucent scene pixels before and after setting warmth,
// then ensure a real shader gamma ramp can be applied and removed independently.
static bool test_sdr_white_point_alpha(struct fixture* fixture) {
  bool ok = true;
  struct wlr_scene* scene = NULL;
  struct wlr_buffer* source = NULL;
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  const bool enabled = wlr_output_commit_state(fixture->output, &enable);
  wlr_output_state_finish(&enable);
  if (!check(enabled, "enable SDR alpha output")) {
    return false;
  }
  if (!check(wlr_output_get_gamma_size(fixture->output) == 0, "headless output uses shader gamma ramps")) {
    return false;
  }

  source = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(source != NULL, "allocate translucent SDR source")) {
    return false;
  }
  struct wlr_render_pass* paint = wlr_renderer_begin_buffer_pass(fixture->renderer, source, NULL);
  if (!check(paint != NULL, "begin translucent SDR source paint")) {
    ok = false;
    goto out;
  }
  const float alpha = 247.0f / 255.0f;
  wlr_render_pass_add_rect(
      paint,
      &(struct wlr_render_rect_options){
          .box = {.width = TEST_WIDTH, .height = TEST_HEIGHT},
          .color = {.a = alpha},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  if (!check(wlr_render_pass_submit(paint), "paint translucent SDR source")) {
    ok = false;
    goto out;
  }

  scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  struct wlr_scene_rect* backdrop =
      scene != NULL ? wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white) : NULL;
  struct wlr_scene_buffer* content = scene != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  if (!check(scene_output != NULL && backdrop != NULL && content != NULL, "create translucent SDR scene")) {
    ok = false;
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(scene_output, false);
  const int encoded = to_u8(1.0f - alpha);
  ok = render_sdr_alpha_scene(fixture, scene_output, encoded, "initial encoded SDR blending") && ok;
  ok = check(!wlr_scene_output_needs_frame(scene_output), "static SDR alpha scene is idle") && ok;

  const float warm[3] = {1.0f, 0.8f, 0.5f};
  wlr_scene_output_set_hdr_white_point(scene_output, warm);
  ok = check(wlr_scene_output_needs_frame(scene_output), "white-point change schedules the SDR test frame") && ok;
  ok = render_sdr_alpha_scene(fixture, scene_output, encoded, "HDR warmth leaves SDR alpha unchanged") && ok;
  wlr_scene_output_set_hdr_white_point(scene_output, white);
  ok = render_sdr_alpha_scene(fixture, scene_output, encoded, "resetting HDR warmth preserves SDR alpha") && ok;

  const uint16_t ramp[2] = {0, 32768};
  scene_output->gamma_lut_color_transform = wlr_color_transform_init_lut_3x1d(2, ramp, ramp, ramp);
  if (!check(scene_output->gamma_lut_color_transform != NULL, "create shader gamma dimming ramp")) {
    ok = false;
    goto out;
  }
  const int dimmed_linear = to_u8(linear_to_srgb(1.0f - alpha) * 0.5f);
  ok = render_sdr_alpha_scene(fixture, scene_output, dimmed_linear, "shader gamma ramp remains effective") && ok;
  wlr_color_transform_unref(scene_output->gamma_lut_color_transform);
  scene_output->gamma_lut_color_transform = NULL;
  ok = render_sdr_alpha_scene(fixture, scene_output, encoded, "removing shader gamma restores encoded SDR alpha") && ok;
  ok = check(!wlr_scene_output_needs_frame(scene_output), "restored SDR alpha scene is idle") && ok;

out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  return ok;
}

static struct wlr_color_transform*
create_output_transform(enum wlr_color_named_primaries primaries, enum wlr_color_transfer_function tf, float scale) {
  struct wlr_color_primaries srgb;
  struct wlr_color_primaries target;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  wlr_color_primaries_from_named(&target, primaries);
  float matrix[9];
  wlr_color_primaries_transform_absolute_colorimetric(&srgb, &target, matrix);
  for (size_t i = 0; i < 9; i++) {
    matrix[i] *= scale;
  }
  struct wlr_color_transform* matrix_transform = wlr_color_transform_init_matrix(matrix);
  struct wlr_color_transform* eotf_transform = wlr_color_transform_init_linear_to_inverse_eotf(tf);
  if (matrix_transform == NULL || eotf_transform == NULL) {
    wlr_color_transform_unref(matrix_transform);
    wlr_color_transform_unref(eotf_transform);
    return NULL;
  }
  struct wlr_color_transform* parts[] = {
      matrix_transform,
      eotf_transform,
  };
  struct wlr_color_transform* pipeline = wlr_color_transform_init_pipeline(parts, 2);
  wlr_color_transform_unref(matrix_transform);
  wlr_color_transform_unref(eotf_transform);
  return pipeline;
}

static bool codes_close(const uint8_t actual[static 4], const uint8_t expected[static 4], int tolerance) {
  for (size_t i = 0; i < 4; i++) {
    if (abs((int)actual[i] - expected[i]) > tolerance) {
      fprintf(stderr, "FAIL: channel %zu expected %u, got %u\n", i, expected[i], actual[i]);
      return false;
    }
  }
  return true;
}

// Renders an SDR texture tagged `texture_tf` (0 for untagged) over the left
// half and a rect of the same color over the right half of an output pass
// encoding `tf` (PQ in BT.2020 at 203 cd/m² SDR white, otherwise sRGB
// primaries), with an SDR capture pending.
static bool render_sdr_on(
    struct fixture* fixture, struct wlr_buffer* target, struct wlr_texture* fill, const struct wlr_render_color* color,
    enum wlr_color_transfer_function texture_tf, enum wlr_color_transfer_function tf, bool effect_capture
) {
  const bool pq = tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
  struct wlr_color_transform* transform = create_output_transform(
      pq ? WLR_COLOR_NAMED_PRIMARIES_BT2020 : WLR_COLOR_NAMED_PRIMARIES_SRGB, tf, pq ? 203.0f / 10000.0f : 1.0f
  );
  if (transform == NULL) {
    return false;
  }
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(
      fixture->output, target, &(struct wlr_buffer_pass_options){.color_transform = transform}
  );
  wlr_color_transform_unref(transform);
  if (pass == NULL) {
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  fx_pass->output_buffer->capture_sdr = true;
  wlr_render_pass_add_texture(
      pass,
      &(struct wlr_render_texture_options){
          .texture = fill,
          .dst_box = {.width = TEST_WIDTH / 2, .height = TEST_HEIGHT},
          .filter_mode = WLR_SCALE_FILTER_NEAREST,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          .transfer_function = texture_tf,
      }
  );
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.x = TEST_WIDTH / 2, .width = TEST_WIDTH - TEST_WIDTH / 2, .height = TEST_HEIGHT},
          .color = *color,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  bool saved = !effect_capture || fx_render_pass_save_effect_capture(fx_pass);
  return wlr_render_pass_submit(pass) && saved;
}

// Untagged SDR and compositor colors use the output's gamma 2.2 policy on PQ
// and gamma 2.2 outputs. Explicit SDR metadata keeps its own decoding curve.
// Both SDR capture paths encode the resulting linear values with gamma 2.2.
static bool test_sdr_curve_consistency(struct fixture* fixture) {
  bool ok = true;
  const uint8_t level = 16;
  const uint8_t grey[4] = {level, level, level, 255};
  const struct wlr_render_color color = {.r = level / 255.0f, .g = level / 255.0f, .b = level / 255.0f, .a = 1.0f};
  struct wlr_texture* fill = wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, 4, 1, 1, grey);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(fill != NULL && target != NULL, "allocate SDR curve target")) {
    ok = false;
    goto out;
  }

  const float gamma_linear = powf(level / 255.0f, 2.2f);
  const float srgb_linear = srgb_to_linear(level / 255.0f);
  const int pq_shown = to_u8(linear_to_pq(gamma_linear * 203.0f / 10000.0f));
  const int pq_piecewise = to_u8(linear_to_pq(srgb_linear * 203.0f / 10000.0f));
  const int srgb_captured = to_u8(powf(srgb_linear, 1.0f / 2.2f));
  ok = check(pq_piecewise - pq_shown >= 3, "test level separates gamma 2.2 from piecewise sRGB on PQ") && ok;
  ok = check(srgb_captured - level >= 3, "capture separates explicit sRGB from inherited gamma 2.2") && ok;
  const enum wlr_color_transfer_function pq = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
  const enum wlr_color_transfer_function gamma22 = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
  const struct {
    const char* name;
    enum wlr_color_transfer_function texture_tf, output_tf;
    bool effect_capture;
  } cases[] = {
      {"SDR capture on PQ", 0, pq, false},
      {"effect capture on PQ", 0, pq, true},
      {"SDR capture of sRGB-tagged content on PQ", WLR_COLOR_TRANSFER_FUNCTION_SRGB, pq, false},
      {"effect capture of sRGB-tagged content on PQ", WLR_COLOR_TRANSFER_FUNCTION_SRGB, pq, true},
      {"SDR capture after unsetting sRGB on PQ", 0, pq, false},
      {"effect capture after unsetting sRGB on PQ", 0, pq, true},
      {"SDR capture of gamma 2.2 content on PQ", gamma22, pq, false},
      {"effect capture of gamma 2.2 content on PQ", gamma22, pq, true},
      {"SDR capture on gamma 2.2", 0, gamma22, false},
      {"effect capture on gamma 2.2", 0, gamma22, true},
      {"SDR capture of sRGB-tagged content on gamma 2.2", WLR_COLOR_TRANSFER_FUNCTION_SRGB, gamma22, false},
      {"effect capture of sRGB-tagged content on gamma 2.2", WLR_COLOR_TRANSFER_FUNCTION_SRGB, gamma22, true},
      {"SDR capture of gamma 2.2 content on gamma 2.2", gamma22, gamma22, false},
      {"effect capture of gamma 2.2 content on gamma 2.2", gamma22, gamma22, true},
  };
  const char* sides[] = {"texture", "rect"};
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char message[128];
    snprintf(message, sizeof(message), "render SDR for %s", cases[i].name);
    if (!check(
            render_sdr_on(
                fixture, target, fill, &color, cases[i].texture_tf, cases[i].output_tf, cases[i].effect_capture
            ),
            message
        )) {
      ok = false;
      continue;
    }
    // A capture read falls back to the SDR view when no effect capture is
    // valid, which encodes the same way, so make sure the intended one is read.
    struct fx_framebuffer* framebuffer = fx_framebuffer_get_or_create(fx_get_renderer(fixture->renderer), target);
    snprintf(message, sizeof(message), "%s reads the intended capture", cases[i].name);
    if (!check(framebuffer != NULL && framebuffer->effect_capture_valid == cases[i].effect_capture, message)) {
      ok = false;
      continue;
    }
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
    snprintf(message, sizeof(message), "read %s", cases[i].name);
    if (!check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, pixels), message)) {
      ok = false;
      continue;
    }
    for (size_t side = 0; side < 2; side++) {
      const int x = side == 0 ? TEST_WIDTH / 4 : TEST_WIDTH * 3 / 4, y = TEST_HEIGHT / 2;
      uint8_t shown[4];
      if (!fixture_read_display_pixel(fixture, target, x, y, shown)) {
        ok = false;
        continue;
      }
      const bool explicit_srgb = side == 0 && cases[i].texture_tf == WLR_COLOR_TRANSFER_FUNCTION_SRGB;
      const int expected_capture = explicit_srgb ? srgb_captured : level;
      const int expected = cases[i].output_tf == pq ? (explicit_srgb ? pq_piecewise : pq_shown) : expected_capture;
      if (abs((int)shown[2] - expected) > 1) {
        fprintf(stderr, "%s for %s: shows %u, expected %d\n", sides[side], cases[i].name, shown[2], expected);
        ok = false;
      }
      const uint8_t captured = pixels[(y * TEST_WIDTH + x) * 4];
      if (abs((int)captured - expected_capture) > 1) {
        fprintf(
            stderr, "%s for %s: captured %u, expected %d\n", sides[side], cases[i].name, captured, expected_capture
        );
        ok = false;
      }
    }
  }

out:
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  if (fill != NULL) {
    wlr_texture_destroy(fill);
  }
  return ok;
}

struct client_view_buffer {
  struct wlr_buffer base;
  struct wlr_buffer* source;
};

static void client_view_destroy(struct wlr_buffer* base) {
  struct client_view_buffer* buffer = wl_container_of(base, buffer, base);
  free(buffer);
}

static bool client_view_get_dmabuf(struct wlr_buffer* base, struct wlr_dmabuf_attributes* attribs) {
  struct client_view_buffer* buffer = wl_container_of(base, buffer, base);
  return wlr_buffer_get_dmabuf(buffer->source, attribs);
}

static const struct wlr_buffer_impl client_view_impl = {
    .destroy = client_view_destroy,
    .get_dmabuf = client_view_get_dmabuf,
};

static bool fill_color(struct fixture* fixture, struct wlr_buffer* target, struct wlr_render_color color) {
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (pass == NULL) {
    return false;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TEST_WIDTH, .height = TEST_HEIGHT},
          .color = color,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  return wlr_render_pass_submit(pass);
}

static bool fill_red(struct fixture* fixture, struct wlr_buffer* target) {
  return fill_color(fixture, target, (struct wlr_render_color){.r = 1.0f, .a = 1.0f});
}

static bool draw_texture(struct fixture* fixture, struct wlr_texture* texture, struct wlr_buffer* output, uint8_t* pixels) {
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, output, NULL);
  if (!check(pass != NULL, "begin render pass")) {
    return false;
  }
  wlr_render_pass_add_texture(
      pass,
      &(struct wlr_render_texture_options){
          .texture = texture,
          .dst_box = {.width = TEST_WIDTH, .height = TEST_HEIGHT},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  return check(wlr_render_pass_submit(pass), "draw the texture")
      && check(read_buffer(fixture, output, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, pixels), "read output");
}

// A sampled-only dma-buf whose import was dropped while idle draws its content again on the next use.
#define SLOT_TEST_SIZE 512

struct shm_test_buffer {
  struct wlr_buffer base;
  uint32_t format; // 0: XRGB8888
  bool unreadable; // its client took the memory away
  uint32_t pixels[SLOT_TEST_SIZE * SLOT_TEST_SIZE];
};

static void shm_test_buffer_destroy(struct wlr_buffer* base) {
  struct shm_test_buffer* buffer = wl_container_of(base, buffer, base);
  free(buffer);
}

static bool
shm_test_buffer_begin_access(struct wlr_buffer* base, uint32_t flags, void** data, uint32_t* format, size_t* stride) {
  if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) {
    return false;
  }
  struct shm_test_buffer* buffer = wl_container_of(base, buffer, base);
  if (buffer->unreadable) {
    return false;
  }
  *data = buffer->pixels;
  *format = buffer->format != 0 ? buffer->format : DRM_FORMAT_XRGB8888;
  *stride = SLOT_TEST_SIZE * 4;
  return true;
}

static void shm_test_buffer_end_access(struct wlr_buffer* base) { (void)base; }

static const struct wlr_buffer_impl shm_test_buffer_impl = {
    .destroy = shm_test_buffer_destroy,
    .begin_data_ptr_access = shm_test_buffer_begin_access,
    .end_data_ptr_access = shm_test_buffer_end_access,
};

static int open_vgem(void) {
  for (int minor = 128; minor < 136; ++minor) {
    char path[32];
    snprintf(path, sizeof(path), "/dev/dri/renderD%d", minor);
    const int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
      continue;
    }
    drmVersionPtr version = drmGetVersion(fd);
    const bool vgem = version != NULL && strcmp(version->name, "vgem") == 0;
    drmFreeVersion(version);
    if (vgem) {
      return fd;
    }
    close(fd);
  }
  return -1;
}

// A client commit while every staging slot is still in GPU use must not wait for the GPU on the main thread.
static int test_shm_slot_busy(struct fixture* fixture) {
  const int vgem = open_vgem();
  if (vgem < 0) {
    fprintf(stderr, "SKIP: no vgem render node (modprobe vgem)\n");
    return 77;
  }
  struct shm_test_buffer* client = calloc(1, sizeof(*client));
  wlr_buffer_init(&client->base, &shm_test_buffer_impl, SLOT_TEST_SIZE, SLOT_TEST_SIZE);
  struct wlr_texture* texture = wlr_texture_from_buffer(fixture->renderer, &client->base);
  struct fx_texture* fx = texture != NULL ? wl_container_of(texture, fx, wlr_texture) : NULL;
  if (fx == NULL || fx->slots[0] == NULL) {
    fprintf(stderr, "SKIP: the renderer does not stage shm buffers in slots\n");
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    wlr_buffer_drop(&client->base);
    close(vgem);
    return 77;
  }
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, 0, 0, SLOT_TEST_SIZE, SLOT_TEST_SIZE);
  bool ok = true;
  for (int i = 1; ok && i < FX_SHM_SLOTS; ++i) {
    // A locked slot is scanned out, so the update must add a slot.
    wlr_buffer_lock(fx->slots[i - 1]);
    ok = check(wlr_texture_update_from_buffer(texture, &client->base, &damage), "update into a new slot")
        && check(fx->slots[i] != NULL, "the update adds a slot");
  }
  uint32_t fences[FX_SHM_SLOTS] = {0};
  for (int i = 0; ok && i < FX_SHM_SLOTS; ++i) {
    if (i < FX_SHM_SLOTS - 1) {
      wlr_buffer_unlock(fx->slots[i]);
    }
    struct wlr_dmabuf_attributes dmabuf;
    uint32_t handle = 0;
    ok = check(wlr_buffer_get_dmabuf(fx->slots[i], &dmabuf), "slot dmabuf")
        && check(drmPrimeFDToHandle(vgem, dmabuf.fd[0], &handle) == 0, "import the slot into vgem");
    struct drm_vgem_fence_attach attach = {.handle = handle, .flags = VGEM_FENCE_WRITE};
    ok = ok && check(drmIoctl(vgem, DRM_IOCTL_VGEM_FENCE_ATTACH, &attach) == 0, "attach a GPU fence to the slot");
    fences[i] = attach.out_fence;
  }
  if (ok) {
    const int64_t start = get_current_time_msec();
    wlr_texture_update_from_buffer(texture, &client->base, &damage);
    const int64_t waited = get_current_time_msec() - start;
    fprintf(stderr, "update with every slot busy took %lld ms\n", (long long)waited);
    ok = check(waited < 50, "the update does not wait for the GPU");
  }
  for (int i = 0; i < FX_SHM_SLOTS; ++i) {
    if (fences[i] != 0) {
      struct drm_vgem_fence_signal signal = {.fence = fences[i]};
      drmIoctl(vgem, DRM_IOCTL_VGEM_FENCE_SIGNAL, &signal);
    }
  }
  pixman_region32_fini(&damage);
  wlr_texture_destroy(texture);
  wlr_buffer_drop(&client->base);
  close(vgem);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// An idle shm texture still draws its own pixels after the idle client-import trim.
static int test_shm_slot_trim(struct fixture* fixture) {
  struct shm_test_buffer* client = calloc(1, sizeof(*client));
  for (size_t i = 0; i < SLOT_TEST_SIZE * SLOT_TEST_SIZE; ++i) {
    client->pixels[i] = 0x00ff0000;
  }
  wlr_buffer_init(&client->base, &shm_test_buffer_impl, SLOT_TEST_SIZE, SLOT_TEST_SIZE);
  struct wlr_texture* texture = wlr_texture_from_buffer(fixture->renderer, &client->base);
  struct fx_texture* fx = texture != NULL ? wl_container_of(texture, fx, wlr_texture) : NULL;
  if (fx == NULL || fx->slots[0] == NULL) {
    fprintf(stderr, "SKIP: the renderer does not stage shm buffers in slots\n");
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    wlr_buffer_drop(&client->base);
    return 77;
  }
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
  fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
  fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
  // Textures made after the trim take any GL names it freed.
  struct wlr_buffer* decoy = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* output = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  bool ok = check(decoy != NULL && output != NULL, "allocate buffers")
      && check(fill_color(fixture, decoy, (struct wlr_render_color){.g = 1.0f, .a = 1.0f}), "fill the decoy");
  struct wlr_texture* decoy_texture = ok ? wlr_texture_from_buffer(fixture->renderer, decoy) : NULL;
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  ok = ok && check(decoy_texture != NULL, "import the decoy") && draw_texture(fixture, texture, output, pixels);
  const uint8_t red[4] = {255, 0, 0, 255};
  const int center = (TEST_HEIGHT / 2 * TEST_WIDTH + TEST_WIDTH / 2) * 4;
  ok = ok && check(codes_close(&pixels[center], red, 1), "an idle shm texture keeps its own pixels");
  if (decoy_texture != NULL) {
    wlr_texture_destroy(decoy_texture);
  }
  if (decoy != NULL) {
    wlr_buffer_drop(decoy);
  }
  if (output != NULL) {
    wlr_buffer_drop(output);
  }
  wlr_texture_destroy(texture);
  wlr_buffer_drop(&client->base);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Damage of any width, at any pixel, of a window narrower than its stride arrives in a staging slot unchanged.
static int shm_slot_pixels(struct fixture* fixture, uint32_t format) {
  enum { WIDTH = SLOT_TEST_SIZE - 12 };
  const uint32_t mask = format == DRM_FORMAT_ARGB8888 ? 0xffffffff : 0xffffff;
  struct shm_test_buffer* client = calloc(1, sizeof(*client));
  client->format = format;
  uint32_t state = 1;
  for (size_t i = 0; i < SLOT_TEST_SIZE * SLOT_TEST_SIZE; ++i) {
    client->pixels[i] = state = state * 1664525 + 1013904223;
  }
  wlr_buffer_init(&client->base, &shm_test_buffer_impl, WIDTH, SLOT_TEST_SIZE);
  struct wlr_texture* texture = wlr_texture_from_buffer(fixture->renderer, &client->base);
  struct fx_texture* fx = texture != NULL ? wl_container_of(texture, fx, wlr_texture) : NULL;
  if (fx == NULL || fx->slots[0] == NULL) {
    fprintf(stderr, "SKIP: the renderer does not stage shm buffers in slots\n");
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    wlr_buffer_drop(&client->base);
    return 77;
  }
  bool ok = true;
  static uint32_t shown[SLOT_TEST_SIZE][WIDTH];
  for (int round = 0; ok && round < 24; ++round) {
    const int x = round * 7 % 61, y = round * 5, width = round % 4 == 0 ? WIDTH - x : 1 + round * 11 % 83;
    for (int row = y; row < SLOT_TEST_SIZE; ++row) {
      for (int column = x; column < x + width; ++column) {
        client->pixels[row * SLOT_TEST_SIZE + column] = state = state * 1664525 + 1013904223;
      }
    }
    pixman_region32_t damage;
    pixman_region32_init_rect(&damage, x, y, width, SLOT_TEST_SIZE - y);
    ok = check(wlr_texture_update_from_buffer(texture, &client->base, &damage), "update the texture");
    pixman_region32_fini(&damage);
    struct wlr_texture_read_pixels_options read = {.data = shown, .format = format, .stride = sizeof(shown[0])};
    ok = ok && check(wlr_texture_read_pixels(texture, &read), "read the texture");
    for (int row = 0; ok && row < SLOT_TEST_SIZE; ++row) {
      for (int column = 0; ok && column < WIDTH; ++column) {
        const uint32_t expected = client->pixels[row * SLOT_TEST_SIZE + column];
        if ((shown[row][column] & mask) != (expected & mask)) {
          fprintf(
              stderr, "round %d, pixel %d,%d: %08x, expected %08x\n", round, column, row, shown[row][column] & mask,
              expected & mask
          );
          ok = check(false, "the slot holds the client's pixels");
        }
      }
    }
  }
  wlr_texture_destroy(texture);
  wlr_buffer_drop(&client->base);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Both ways to copy, whatever this machine's cache size would choose.
static int test_shm_slot_pixels(struct fixture* fixture) {
  static const size_t stream_from[2] = {1, SIZE_MAX};
  static const uint32_t formats[2] = {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888};
  int result = EXIT_SUCCESS;
  for (int i = 0; i < 4 && result == EXIT_SUCCESS; ++i) {
    fx_get_renderer(fixture->renderer)->shm_stream_min_bytes = stream_from[i / 2];
    result = shm_slot_pixels(fixture, formats[i % 2]);
    if (result == EXIT_FAILURE) {
      fprintf(stderr, "  format %d, %s\n", i % 2, i / 2 == 0 ? "past the cache" : "through the cache");
    }
  }
  return result;
}

static long minor_faults(void) {
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  return usage.ru_minflt;
}

static void deferred_job_done(void* data, bool ok) {
  (void)ok;
  *(bool*)data = true;
}

// A client that commits frames of noise to one slot texture while the render thread can hold the context.
struct deferred_test {
  struct fixture* fixture;
  struct fx_renderer* renderer;
  struct wl_event_loop* loop;
  struct shm_test_buffer* frames[3];
  struct wlr_texture* texture;
  struct fx_texture* fx;
  uint32_t noise;
  bool job_done;
};

enum { DEFERRED_RECT = 24 };

// Frame `to` becomes frame `from` with new noise in a DEFERRED_RECT square at x, y, committed with that damage.
static bool deferred_commit(struct deferred_test* test, int to, int from, int x, int y) {
  struct shm_test_buffer* frame = test->frames[to];
  if (to != from) {
    memcpy(frame->pixels, test->frames[from]->pixels, sizeof(frame->pixels));
  }
  for (int row = y; row < y + DEFERRED_RECT; ++row) {
    for (int column = x; column < x + DEFERRED_RECT; ++column) {
      frame->pixels[row * SLOT_TEST_SIZE + column] = test->noise = test->noise * 1664525 + 1013904223;
    }
  }
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, x, y, DEFERRED_RECT, DEFERRED_RECT);
  const bool taken = wlr_texture_update_from_buffer(test->texture, &frame->base, &damage);
  pixman_region32_fini(&damage);
  return taken;
}

// 77 where the renderer does not stage shm buffers in slots; else the texture ends with every slot it is going to use.
static int deferred_test_start(struct deferred_test* test, struct fixture* fixture) {
  *test = (struct deferred_test){.fixture = fixture, .renderer = fx_get_renderer(fixture->renderer), .noise = 7};
  test->loop = wl_event_loop_create();
  for (int i = 0; i < 3; ++i) {
    test->frames[i] = calloc(1, sizeof(*test->frames[i]));
    wlr_buffer_init(&test->frames[i]->base, &shm_test_buffer_impl, SLOT_TEST_SIZE, SLOT_TEST_SIZE);
  }
  for (size_t i = 0; i < SLOT_TEST_SIZE * SLOT_TEST_SIZE; ++i) {
    test->frames[0]->pixels[i] = test->noise = test->noise * 1664525 + 1013904223;
  }
  test->texture = wlr_texture_from_buffer(fixture->renderer, &test->frames[0]->base);
  test->fx = test->texture != NULL ? wl_container_of(test->texture, test->fx, wlr_texture) : NULL;
  if (test->loop == NULL || test->fx == NULL || test->fx->slots[0] == NULL) {
    fprintf(stderr, "SKIP: the renderer does not stage shm buffers in slots\n");
    return 77;
  }
  bool ok = true;
  for (int round = 0; ok && round < 4; ++round) {
    ok = check(deferred_commit(test, (round + 1) % 2, round % 2, 8 + round * 40, 300), "update with the context home");
  }
  ok = ok && check(fx_renderer_start_render_thread(fixture->renderer, test->loop), "start the render thread");
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool deferred_lent(struct deferred_test* test) {
  return fx_render_thread_location(test->renderer->render_thread) == FX_CONTEXT_AWAY;
}

// The render thread takes the context and keeps it for 300 ms.
static bool deferred_lend(struct deferred_test* test) {
  test->job_done = false;
  fx_renderer_inject_submit_stall(test->fixture->renderer, 300);
  fx_render_thread_queue(test->renderer->render_thread, &(struct fx_submit_op){.kind = FX_SUBMIT_FLUSH});
  fx_render_thread_kick(test->renderer->render_thread, deferred_job_done, &test->job_done);
  return check(deferred_lent(test), "the render thread has the context");
}

static void deferred_return(struct deferred_test* test) {
  while (!test->job_done || deferred_lent(test)) {
    wl_event_loop_dispatch(test->loop, -1);
  }
}

// Whether every pixel of the texture is that of frame `index`.
static bool deferred_shows(struct deferred_test* test, int index, const char* message) {
  static uint32_t shown[SLOT_TEST_SIZE][SLOT_TEST_SIZE];
  struct wlr_texture_read_pixels_options read = {.data = shown, .format = DRM_FORMAT_XRGB8888, .stride = sizeof(shown[0])};
  if (!check(wlr_texture_read_pixels(test->texture, &read), "read the texture")) {
    return false;
  }
  for (int i = 0; i < SLOT_TEST_SIZE * SLOT_TEST_SIZE; ++i) {
    const uint32_t got = shown[i / SLOT_TEST_SIZE][i % SLOT_TEST_SIZE] & 0xffffff;
    const uint32_t expected = test->frames[index]->pixels[i] & 0xffffff;
    if (got != expected) {
      fprintf(stderr, "pixel %d,%d: %06x, expected %06x\n", i % SLOT_TEST_SIZE, i / SLOT_TEST_SIZE, got, expected);
      return check(false, message);
    }
  }
  return true;
}

static void deferred_test_finish(struct deferred_test* test) {
  if (test->texture != NULL) {
    wlr_texture_destroy(test->texture);
  }
  if (test->renderer->render_thread != NULL) {
    fx_render_thread_destroy(test->renderer->render_thread);
    test->renderer->render_thread = NULL;
  }
  if (test->loop != NULL) {
    wl_event_loop_destroy(test->loop);
  }
  for (int i = 0; i < 3; ++i) {
    wlr_buffer_drop(&test->frames[i]->base);
  }
}

// Frames that arrive while the context is lent are all taken, copied by their damage, shown, and given back.
static int test_shm_slot_deferred(struct fixture* fixture) {
  struct deferred_test test;
  const int started = deferred_test_start(&test, fixture);
  if (started != EXIT_SUCCESS) {
    deferred_test_finish(&test);
    return started;
  }
  struct shm_test_buffer** frames = test.frames;
  (void)fx_frame_stats_take();
  bool ok = deferred_lend(&test);
  ok = ok && check(deferred_commit(&test, 1, 0, 40, 40), "a frame is taken while the context is lent")
      && check(frames[1]->base.n_locks == 1, "the frame stays with the texture");
  ok = ok && check(deferred_commit(&test, 2, 1, 200, 120), "a second frame is taken")
      && check(frames[1]->base.n_locks == 0, "the first frame went back");
  // The client draws over the frame it got back.
  memset(frames[1]->pixels, 0x5a, sizeof(frames[1]->pixels));
  ok = ok && check(deferred_commit(&test, 0, 2, 52, 52), "a third frame, over the first one's pixels, is taken")
      && check(frames[2]->base.n_locks == 0 && frames[0]->base.n_locks == 1, "only the newest frame is kept")
      && check(deferred_lent(&test), "all of it while lent");
  if (ok) {
    deferred_return(&test);
    const uint64_t copied = fx_frame_stats_take().shm_copy_px;
    fprintf(stderr, "copied %llu pixels for 3 squares of %d, the frame has %d\n", (unsigned long long)copied,
            DEFERRED_RECT * DEFERRED_RECT, SLOT_TEST_SIZE * SLOT_TEST_SIZE);
    ok = check(frames[0]->base.n_locks == 0, "the client gets the last frame back")
        && check(copied > 0 && copied * 8 < SLOT_TEST_SIZE * SLOT_TEST_SIZE, "the copy is about the changed pixels")
        && deferred_shows(&test, 0, "the texture shows the last frame");
  }
  // The slot that was not written missed all three frames.
  ok = ok && check(deferred_commit(&test, 1, 0, 300, 40), "a frame at home is taken")
      && deferred_shows(&test, 1, "the other slot catches up with every frame it missed");
  deferred_test_finish(&test);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// While a frame waits: the display scans the current slot out, the client's memory goes away, the texture dies.
static int test_shm_slot_deferred_edges(struct fixture* fixture) {
  struct deferred_test test;
  const int started = deferred_test_start(&test, fixture);
  if (started != EXIT_SUCCESS) {
    deferred_test_finish(&test);
    return started;
  }
  struct shm_test_buffer** frames = test.frames;
  const int scanned = test.fx->slot;
  struct wlr_buffer* scanout = wlr_buffer_lock(test.fx->slots[scanned]);
  bool ok = deferred_lend(&test) && check(deferred_commit(&test, 1, 0, 40, 40), "a frame is taken while lent");
  if (ok) {
    deferred_return(&test);
    ok = check(test.fx->slot != scanned, "the slot on the display is not written")
        && deferred_shows(&test, 1, "the texture shows the frame from another slot");
  }
  wlr_buffer_unlock(scanout);

  ok = ok && deferred_lend(&test) && check(deferred_commit(&test, 2, 1, 200, 120), "a frame is taken while lent");
  if (ok) {
    frames[2]->unreadable = true;
    deferred_return(&test);
    ok = check(frames[2]->base.n_locks == 0, "a frame that cannot be read goes back to its client")
        && deferred_shows(&test, 1, "the picture before stays");
    frames[2]->unreadable = false;
  }
  ok = ok && check(deferred_commit(&test, 0, 2, 60, 300), "the next frame is taken")
      && deferred_shows(&test, 0, "the next frame brings the pixels of the lost one");

  ok = ok && deferred_lend(&test) && check(deferred_commit(&test, 1, 0, 90, 90), "a frame is taken while lent")
      && check(frames[1]->base.n_locks == 1, "the frame stays with the texture");
  if (ok) {
    wlr_texture_destroy(test.texture);
    test.texture = NULL;
    ok = check(frames[1]->base.n_locks == 0, "a destroyed texture gives its frame back");
    deferred_return(&test);
  }
  deferred_test_finish(&test);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Every slot is still read by the GPU when the context returns: the texture becomes a new one for the frame.
static int test_shm_slot_deferred_busy(struct fixture* fixture) {
  const int vgem = open_vgem();
  if (vgem < 0) {
    fprintf(stderr, "SKIP: no vgem render node (modprobe vgem)\n");
    return 77;
  }
  struct deferred_test test;
  const int started = deferred_test_start(&test, fixture);
  if (started != EXIT_SUCCESS) {
    deferred_test_finish(&test);
    close(vgem);
    return started;
  }
  bool ok = true;
  int last = 0;
  // A locked slot is scanned out, so an update adds a slot until the texture has them all.
  for (int round = 0; ok && round < FX_SHM_SLOTS && test.fx->slots[FX_SHM_SLOTS - 1] == NULL; ++round) {
    int count = 0;
    while (test.fx->slots[count] != NULL) {
      wlr_buffer_lock(test.fx->slots[count++]);
    }
    ok = check(deferred_commit(&test, !last, last, 8 + round * 30, 400), "update into a new slot");
    last = !last;
    for (int i = 0; i < count; ++i) {
      wlr_buffer_unlock(test.fx->slots[i]);
    }
  }
  ok = ok && check(test.fx->slots[FX_SHM_SLOTS - 1] != NULL, "the texture has every slot");
  uint32_t fences[FX_SHM_SLOTS] = {0};
  for (int i = 0; ok && i < FX_SHM_SLOTS; ++i) {
    struct wlr_dmabuf_attributes dmabuf;
    uint32_t handle = 0;
    ok = check(wlr_buffer_get_dmabuf(test.fx->slots[i], &dmabuf), "slot dmabuf")
        && check(drmPrimeFDToHandle(vgem, dmabuf.fd[0], &handle) == 0, "import the slot into vgem");
    struct drm_vgem_fence_attach attach = {.handle = handle, .flags = VGEM_FENCE_WRITE};
    ok = ok && check(drmIoctl(vgem, DRM_IOCTL_VGEM_FENCE_ATTACH, &attach) == 0, "attach a GPU fence to the slot");
    fences[i] = attach.out_fence;
  }
  struct wlr_buffer* old_slot = ok ? test.fx->slots[test.fx->slot] : NULL;
  ok = ok && deferred_lend(&test) && check(deferred_commit(&test, 2, last, 200, 120), "a frame is taken while lent");
  if (ok) {
    deferred_return(&test);
    ok = check(test.frames[2]->base.n_locks == 0, "the client gets the frame back")
        && check(test.fx->slots[0] != old_slot && test.fx->slots[1] == NULL, "the texture has one fresh slot")
        && deferred_shows(&test, 2, "the texture shows the frame");
  }
  for (int i = 0; i < FX_SHM_SLOTS; ++i) {
    if (fences[i] != 0) {
      struct drm_vgem_fence_signal signal = {.fence = fences[i]};
      drmIoctl(vgem, DRM_IOCTL_VGEM_FENCE_SIGNAL, &signal);
    }
  }
  deferred_test_finish(&test);
  close(vgem);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// A new shm texture of a size just freed stages into warm memory, so its first copy faults no fresh pages, and it
// still draws its own pixels, not those of the texture that held the memory before.
static int test_shm_slot_pool(struct fixture* fixture) {
  struct shm_test_buffer* first = calloc(1, sizeof(*first));
  struct shm_test_buffer* second = calloc(1, sizeof(*second));
  for (size_t i = 0; i < SLOT_TEST_SIZE * SLOT_TEST_SIZE; ++i) {
    first->pixels[i] = 0x00ff0000;
    second->pixels[i] = 0x000000ff;
  }
  wlr_buffer_init(&first->base, &shm_test_buffer_impl, SLOT_TEST_SIZE, SLOT_TEST_SIZE);
  wlr_buffer_init(&second->base, &shm_test_buffer_impl, SLOT_TEST_SIZE, SLOT_TEST_SIZE);
  struct wlr_texture* texture = wlr_texture_from_buffer(fixture->renderer, &first->base);
  struct fx_texture* fx = texture != NULL ? wl_container_of(texture, fx, wlr_texture) : NULL;
  if (fx == NULL || fx->slots[0] == NULL) {
    fprintf(stderr, "SKIP: the renderer does not stage shm buffers in slots\n");
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    wlr_buffer_drop(&first->base);
    wlr_buffer_drop(&second->base);
    return 77;
  }
  wlr_texture_destroy(texture);
  const long faults_before = minor_faults();
  texture = wlr_texture_from_buffer(fixture->renderer, &second->base);
  const long faults = minor_faults() - faults_before;
  const long pages = SLOT_TEST_SIZE * SLOT_TEST_SIZE * 4 / 4096;
  fprintf(stderr, "second texture: %ld minor faults, a fresh slot has %ld pages\n", faults, pages);
  bool ok = check(texture != NULL, "import the second buffer")
      && check(faults < pages / 4, "the second texture stages into warm memory");
  struct wlr_buffer* output = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  ok = ok && check(output != NULL, "allocate the output") && draw_texture(fixture, texture, output, pixels);
  const uint8_t blue[4] = {0, 0, 255, 255};
  const int center = (TEST_HEIGHT / 2 * TEST_WIDTH + TEST_WIDTH / 2) * 4;
  ok = ok && check(codes_close(&pixels[center], blue, 1), "the second texture draws its own pixels");
  if (output != NULL) {
    wlr_buffer_drop(output);
  }
  if (texture != NULL) {
    wlr_texture_destroy(texture);
  }
  wlr_buffer_drop(&first->base);
  wlr_buffer_drop(&second->base);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

#define YUV_PATCHES 8
#define YUV_PATCH 16
#define YUV_STRIDE 256

struct yuv_test_buffer {
  struct wlr_buffer base;
  struct wlr_dmabuf_attributes dmabuf;
};

static void yuv_test_buffer_destroy(struct wlr_buffer* base) {
  struct yuv_test_buffer* buffer = wl_container_of(base, buffer, base);
  close(buffer->dmabuf.fd[0]);
  free(buffer);
}

static bool yuv_test_buffer_get_dmabuf(struct wlr_buffer* base, struct wlr_dmabuf_attributes* attribs) {
  struct yuv_test_buffer* buffer = wl_container_of(base, buffer, base);
  *attribs = buffer->dmabuf;
  return true;
}

static const struct wlr_buffer_impl yuv_test_buffer_impl = {
    .destroy = yuv_test_buffer_destroy,
    .get_dmabuf = yuv_test_buffer_get_dmabuf,
};

// A row of flat NV12 patches in system memory; NULL without /dev/udmabuf.
static struct wlr_buffer* create_nv12_patches(const uint8_t codes[static YUV_PATCHES][3]) {
  const size_t size = 4 * 4096;
  const int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  const int memfd = memfd_create("nv12-patches", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  int fd = -1;
  if (dev >= 0 && memfd >= 0 && ftruncate(memfd, size) == 0 && fcntl(memfd, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
    uint8_t* map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    if (map != MAP_FAILED) {
      for (int y = 0; y < YUV_PATCH; y++) {
        for (int x = 0; x < YUV_PATCHES * YUV_PATCH; x++) {
          map[y * YUV_STRIDE + x] = codes[x / YUV_PATCH][0];
          map[(YUV_PATCH + y / 2) * YUV_STRIDE + x] = codes[x / YUV_PATCH][1 + x % 2];
        }
      }
      munmap(map, size);
      struct udmabuf_create create = {.memfd = memfd, .flags = UDMABUF_FLAGS_CLOEXEC, .size = size};
      fd = ioctl(dev, UDMABUF_CREATE, &create);
    }
  }
  if (memfd >= 0) {
    close(memfd);
  }
  if (dev >= 0) {
    close(dev);
  }
  struct yuv_test_buffer* buffer = fd >= 0 ? calloc(1, sizeof(*buffer)) : NULL;
  if (buffer == NULL) {
    return NULL;
  }
  wlr_buffer_init(&buffer->base, &yuv_test_buffer_impl, YUV_PATCHES * YUV_PATCH, YUV_PATCH);
  buffer->dmabuf = (struct wlr_dmabuf_attributes){
      .width = YUV_PATCHES * YUV_PATCH,
      .height = YUV_PATCH,
      .format = DRM_FORMAT_NV12,
      .modifier = DRM_FORMAT_MOD_LINEAR,
      .n_planes = 2,
      .offset = {0, YUV_PATCH * YUV_STRIDE},
      .stride = {YUV_STRIDE, YUV_STRIDE},
      .fd = {fd, fd, -1, -1},
  };
  return &buffer->base;
}

// A video frame becomes RGB with the matrix and range its client names, BT.709 and limited without a word, also when
// the same buffer comes back with another one.
static int test_yuv_matrices(struct fixture* fixture) {
  static const uint8_t codes[YUV_PATCHES][3] = {{70, 110, 190}, {150, 80, 70},  {60, 200, 120},  {180, 60, 140},
                                                {160, 150, 60}, {95, 180, 190}, {126, 128, 128}, {160, 105, 160}};
  static const struct {
    const char* name;
    enum wlr_color_encoding encoding;
    enum wlr_color_range range;
    float kr, kb;
  } cases[] = {
      {"no word", WLR_COLOR_ENCODING_NONE, WLR_COLOR_RANGE_NONE, 0.2126f, 0.0722f},
      {"BT.601", WLR_COLOR_ENCODING_BT601, WLR_COLOR_RANGE_LIMITED, 0.299f, 0.114f},
      {"BT.2020", WLR_COLOR_ENCODING_BT2020, WLR_COLOR_RANGE_LIMITED, 0.2627f, 0.0593f},
      {"BT.709 full", WLR_COLOR_ENCODING_BT709, WLR_COLOR_RANGE_FULL, 0.2126f, 0.0722f},
      {"BT.601 full", WLR_COLOR_ENCODING_BT601, WLR_COLOR_RANGE_FULL, 0.299f, 0.114f},
      {"BT.2020 full", WLR_COLOR_ENCODING_BT2020, WLR_COLOR_RANGE_FULL, 0.2627f, 0.0593f},
      {"BT.709", WLR_COLOR_ENCODING_BT709, WLR_COLOR_RANGE_LIMITED, 0.2126f, 0.0722f},
  };
  const struct wlr_drm_format_set* formats = wlr_renderer_get_texture_formats(fixture->renderer, WLR_BUFFER_CAP_DMABUF);
  struct wlr_buffer* video = formats != NULL && wlr_drm_format_set_has(formats, DRM_FORMAT_NV12, DRM_FORMAT_MOD_LINEAR)
      ? create_nv12_patches(codes)
      : NULL;
  struct wlr_texture* texture = video != NULL ? wlr_texture_from_buffer(fixture->renderer, video) : NULL;
  if (texture == NULL) {
    fprintf(stderr, "SKIP: no linear NV12 import\n");
    if (video != NULL) {
      wlr_buffer_drop(video);
    }
    return 77;
  }
  struct wlr_buffer* output = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, YUV_PATCHES * YUV_PATCH, YUV_PATCH);
  bool ok = check(output != NULL, "allocate the output");
  for (size_t i = 0; ok && i < sizeof(cases) / sizeof(cases[0]); i++) {
    struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, output, NULL);
    ok = check(pass != NULL, "begin render pass");
    if (!ok) {
      break;
    }
    wlr_render_pass_add_texture(
        pass,
        &(struct wlr_render_texture_options){
            .texture = texture,
            .dst_box = {.width = YUV_PATCHES * YUV_PATCH, .height = YUV_PATCH},
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
            .color_encoding = cases[i].encoding,
            .color_range = cases[i].range,
        }
    );
    static uint8_t pixels[YUV_PATCH][YUV_PATCHES * YUV_PATCH][4];
    ok = check(wlr_render_pass_submit(pass), "draw the frame")
        && check(read_buffer(fixture, output, DRM_FORMAT_ABGR8888, sizeof(pixels[0]), pixels), "read the frame");
    const bool full = cases[i].range == WLR_COLOR_RANGE_FULL;
    const float kr = cases[i].kr, kb = cases[i].kb, kg = 1.0f - kr - kb;
    for (int p = 0; ok && p < YUV_PATCHES; p++) {
      const float y = full ? codes[p][0] / 255.0f : (codes[p][0] - 16.0f) / 219.0f;
      const float cb = (codes[p][1] - 128.0f) / (full ? 255.0f : 224.0f);
      const float cr = (codes[p][2] - 128.0f) / (full ? 255.0f : 224.0f);
      const float r = y + 2.0f * (1.0f - kr) * cr, b = y + 2.0f * (1.0f - kb) * cb;
      const uint8_t expected[4] = {to_u8(r), to_u8((y - kr * r - kb * b) / kg), to_u8(b), 255};
      if (!codes_close(pixels[YUV_PATCH / 2][p * YUV_PATCH + YUV_PATCH / 2], expected, 2)) {
        fprintf(stderr, "  %s, patch %d\n", cases[i].name, p);
        ok = false;
      }
    }
  }
  // Tagged BT.1886, the frame is shown in the screen's sRGB.
  struct wlr_render_pass* pass = ok ? wlr_renderer_begin_buffer_pass(fixture->renderer, output, NULL) : NULL;
  ok = ok && check(pass != NULL, "begin render pass");
  if (ok) {
    wlr_render_pass_add_texture(
        pass,
        &(struct wlr_render_texture_options){
            .texture = texture,
            .dst_box = {.width = YUV_PATCHES * YUV_PATCH, .height = YUV_PATCH},
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
            .color_encoding = WLR_COLOR_ENCODING_BT709,
            .color_range = WLR_COLOR_RANGE_LIMITED,
            .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_BT1886,
        }
    );
    static uint8_t pixels[YUV_PATCH][YUV_PATCHES * YUV_PATCH][4];
    ok = check(wlr_render_pass_submit(pass), "draw the frame")
        && check(read_buffer(fixture, output, DRM_FORMAT_ABGR8888, sizeof(pixels[0]), pixels), "read the frame");
    const float kr = 0.2126f, kb = 0.0722f, kg = 1.0f - kr - kb;
    const float black = powf(0.01f, 1.0f / 2.4f), white = powf(100.0f, 1.0f / 2.4f);
    for (int p = 0; ok && p < YUV_PATCHES; p++) {
      const float y = (codes[p][0] - 16.0f) / 219.0f;
      const float cb = (codes[p][1] - 128.0f) / 224.0f, cr = (codes[p][2] - 128.0f) / 224.0f;
      const float r = y + 2.0f * (1.0f - kr) * cr, b = y + 2.0f * (1.0f - kb) * cb;
      const float encoded[3] = {r, (y - kr * r - kb * b) / kg, b};
      uint8_t expected[4] = {0, 0, 0, 255};
      for (int channel = 0; channel < 3; channel++) {
        const float code = fminf(fmaxf(encoded[channel], 0.0f), 1.0f);
        const float nits = powf(white - black, 2.4f) * powf(code + black / (white - black), 2.4f);
        expected[channel] = to_u8(linear_to_srgb(fmaxf((nits - 0.01f) / (100.0f - 0.01f), 0.0f)));
      }
      if (!codes_close(pixels[YUV_PATCH / 2][p * YUV_PATCH + YUV_PATCH / 2], expected, 2)) {
        fprintf(stderr, "  BT.1886, patch %d\n", p);
        ok = false;
      }
    }
  }
  wlr_texture_destroy(texture);
  wlr_buffer_drop(video);
  if (output != NULL) {
    wlr_buffer_drop(output);
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// wlroots draws the frames of a screen on a second GPU with its own renderer, whose calls to the EGL functions land in
// this library's.
static int test_wlroots_renderer_import(struct fixture* fixture) {
  struct wlr_renderer* second = wlr_gles2_renderer_create_with_drm_fd(fixture->drm_fd);
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_texture* texture = NULL;
  bool ok = check(second != NULL, "start wlroots' renderer")
      && check(source != NULL, "allocate the frame")
      && check(fill_color(fixture, source, (struct wlr_render_color){.g = 1.0f, .a = 1.0f}), "fill the frame");
  if (ok) {
    texture = wlr_texture_from_buffer(second, source);
    ok = check(texture != NULL, "wlroots' renderer imports the frame");
  }
  if (ok) {
    static uint8_t pixels[TEST_HEIGHT][TEST_WIDTH * 4];
    const uint8_t green[4] = {0, 255, 0, 255};
    ok = check(
             wlr_texture_read_pixels(
                 texture,
                 &(struct wlr_texture_read_pixels_options){
                     .data = pixels, .format = DRM_FORMAT_ABGR8888, .stride = sizeof(pixels[0])
                 }
             ),
             "read the frame"
         )
        && check(codes_close(&pixels[TEST_HEIGHT / 2][TEST_WIDTH / 2 * 4], green, 1), "the frame keeps its colour");
  }
  if (texture != NULL) {
    wlr_texture_destroy(texture);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  if (second != NULL) {
    wlr_renderer_destroy(second);
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool test_client_import_trim(struct fixture* fixture) {
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* output = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct client_view_buffer* client = calloc(1, sizeof(*client));
  bool ok = check(source != NULL && output != NULL && client != NULL, "allocate buffers")
      && check(fill_red(fixture, source), "fill the client buffer");
  struct wlr_texture* texture = NULL;
  if (ok) {
    client->source = source;
    wlr_buffer_init(&client->base, &client_view_impl, TEST_WIDTH, TEST_HEIGHT);
    texture = wlr_texture_from_buffer(fixture->renderer, &client->base);
    ok = check(texture != NULL, "import the client buffer");
  }
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct fx_framebuffer* framebuffer = ok ? fx_framebuffer_get_or_create(renderer, &client->base) : NULL;
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  const uint8_t red[4] = {255, 0, 0, 255};
  const int center = (TEST_HEIGHT / 2 * TEST_WIDTH + TEST_WIDTH / 2) * 4;
  // Where a submit locks only what it draws, the import goes without a copy and the next draw makes it again.
  if (ok) {
    renderer->submits_lock_imports = false;
    const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = check(framebuffer->image == EGL_NO_IMAGE_KHR && renderer->shadow_bytes == 0, "an idle import goes without a copy")
        && draw_texture(fixture, texture, output, pixels)
        && check(codes_close(&pixels[center], red, 1), "the next draw shows the client content");
    renderer->submits_lock_imports = true;
  }
  if (ok) {
    const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = check(framebuffer->import_mode == FX_IMPORT_COPYING && framebuffer->image != EGL_NO_IMAGE_KHR,
             "an idle import is kept while its shadow copy is in flight");
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = ok
        && check(
             framebuffer->image == EGL_NO_IMAGE_KHR && renderer->shadow_bytes > 0,
             "the next trim drops the import and keeps the shadow"
        )
        && check(client->base.n_locks == 0, "the client gets its buffer back once the shadow shows it");
  }
  memset(pixels, 0, sizeof(pixels));
  ok = ok && draw_texture(fixture, texture, output, pixels);
  ok = ok && check(codes_close(&pixels[center], red, 1), "the shadow shows the client content")
      && check(framebuffer->image == EGL_NO_IMAGE_KHR, "drawing a shadowed buffer does not import it again");
  // The client reuses the buffer: it draws new content and commits it again.
  struct wlr_texture* recommit = NULL;
  if (ok) {
    ok = check(fill_color(fixture, source, (struct wlr_render_color){.g = 1.0f, .a = 1.0f}), "redraw the client buffer");
    recommit = ok ? wlr_texture_from_buffer(fixture->renderer, &client->base) : NULL;
    ok = ok && check(recommit != NULL, "import the recommitted buffer") && draw_texture(fixture, recommit, output, pixels);
  }
  const uint8_t green[4] = {0, 255, 0, 255};
  ok = ok && check(codes_close(&pixels[center], green, 1), "a recommitted buffer shows its new content")
      && check(framebuffer->import_mode == FX_IMPORT_LIVE && framebuffer->shadow_tex == 0,
               "a recommit drops the shadow");
  if (ok) {
    const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = check(renderer->shadow_bytes > 0, "a buffer on screen gets a shadow again");
  }
  // Two textures show one buffer: they share its shadow and the client does not get it back.
  struct wlr_texture* pair[2] = {NULL, NULL};
  for (int i = 0; ok && i < 2; ++i) {
    pair[i] = wlr_texture_from_buffer(fixture->renderer, &client->base);
    ok = check(pair[i] != NULL, "import the shared buffer");
  }
  if (ok) {
    const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = check(
             framebuffer->import_mode == FX_IMPORT_SHADOW && framebuffer->shadow_tex != 0,
             "a shared buffer keeps its shadow"
         )
        && draw_texture(fixture, pair[1], output, pixels)
        && check(codes_close(&pixels[center], green, 1), "a shared shadow shows the client content");
  }
  for (int i = 0; i < 2; ++i) {
    if (pair[i] != NULL) {
      wlr_texture_destroy(pair[i]);
    }
  }
  if (recommit != NULL) {
    wlr_texture_destroy(recommit);
  }
  if (texture != NULL) {
    wlr_texture_destroy(texture);
  }
  ok = ok && check(renderer->shadow_bytes == 0, "the shadow goes with the last texture of its buffer");
  // The client got this buffer back: it has nothing to show.
  struct wlr_texture* released = ok ? wlr_texture_from_buffer(fixture->renderer, &client->base) : NULL;
  if (released != NULL) {
    wlr_texture_destroy(released);
    const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = check(
        renderer->shadow_bytes == 0 && framebuffer->image == EGL_NO_IMAGE_KHR,
        "a released buffer loses its import without a shadow"
    );
    struct wlr_texture* again = wlr_texture_from_buffer(fixture->renderer, &client->base);
    ok = ok
        && check(again != NULL, "import the released buffer again")
        && draw_texture(fixture, again, output, pixels)
        && check(codes_close(&pixels[center], green, 1), "a released buffer draws after its next commit");
    if (again != NULL) {
      wlr_texture_destroy(again);
    }
  }
  if (client != NULL && client->source != NULL) {
    wlr_buffer_drop(&client->base);
  } else {
    free(client);
  }
  if (output != NULL) {
    wlr_buffer_drop(output);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  return ok;
}

// wlroots exports it but declares it in a private header.
struct wlr_client_buffer* wlr_client_buffer_create(struct wlr_buffer* buffer, struct wlr_renderer* renderer);

static bool scanout_or_red(
    struct fixture* fixture, struct wlr_scene_output* scene_output, bool direct, struct wlr_buffer* expected
) {
  wlr_scene_output_set_direct_scanout_enabled(scene_output, direct);
  wlr_damage_ring_add_whole(&scene_output->damage_ring);
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  uint8_t shown[4] = {0};
  const uint8_t red[4] = {0, 0, 255, 255}; // B G R A
  bool ok = check(wlr_scene_output_build_state(scene_output, &state, NULL) && state.buffer != NULL, "build a frame");
  if (ok && expected != NULL) {
    ok = check(state.buffer == expected, "the display shows the client's own buffer");
  } else if (ok) {
    ok = check(fixture_read_pixel(fixture, state.buffer, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown), "read the frame")
        && check(codes_close(shown, red, 1), "the frame shows what the client committed");
  }
  wlr_output_state_finish(&state);
  return ok;
}

// A display plane shows the client's buffer only while the client may not draw in it.
static bool test_scanout_released_buffer(struct fixture* fixture) {
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  bool ok = check(wlr_output_commit_state(fixture->output, &enable), "enable the output");
  wlr_output_state_finish(&enable);
  struct wlr_buffer* memory = create_output_buffer(fixture, DRM_FORMAT_XRGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct client_view_buffer* view = calloc(1, sizeof(*view));
  struct wlr_buffer* source = &view->base;
  view->source = memory;
  wlr_buffer_init(source, &client_view_impl, TEST_WIDTH, TEST_HEIGHT);
  ok = ok && check(memory != NULL && fill_red(fixture, memory), "draw the client buffer");
  struct wlr_client_buffer* client = ok ? wlr_client_buffer_create(source, fixture->renderer) : NULL;
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  ok = ok && check(client != NULL && scene_output != NULL, "create the scene");
  if (ok) {
    wlr_scene_buffer_create(&scene->tree, &client->base);
    wlr_buffer_unlock(&client->base);
    struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
    const int64_t idle = get_current_time_msec() + 100 * FX_CLIENT_IMPORT_IDLE_MS;
    ok = scanout_or_red(fixture, scene_output, true, source);
    // The display holds the buffer it shows.
    wlr_buffer_lock(source);
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = ok
        && check(renderer->shadow_bytes == 0, "a buffer on a display plane gets no copy")
        && scanout_or_red(fixture, scene_output, true, source);
    wlr_buffer_unlock(source);
    ok = ok && scanout_or_red(fixture, scene_output, false, NULL);
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
    ok = ok
        && check(source->n_locks == 0, "the client gets an idle buffer back")
        && check(fill_color(fixture, memory, (struct wlr_render_color){.g = 1.0f, .a = 1.0f}), "draw the next picture")
        && scanout_or_red(fixture, scene_output, true, NULL);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_buffer_drop(source);
  if (memory != NULL) {
    wlr_buffer_drop(memory);
  }
  return ok;
}

// A look at the last frame after the display let it go takes no lock from whoever else holds the client's buffer.
static bool test_format_view_late_look(struct fixture* fixture) {
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_XRGB8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(source != NULL && fill_red(fixture, source), "draw the client buffer")) {
    return false;
  }
  wlr_buffer_lock(source);
  struct wlr_buffer* view = format_view_lock(source, true);
  bool ok = check(view != NULL && view != source && source->n_locks == 2, "a shown view holds its source");
  if (view != NULL) {
    wlr_buffer_unlock(view);
    ok = ok && check(source->n_locks == 1, "a view nobody shows gives its source back");
    struct wlr_texture* texture = fx_texture_from_buffer_as_shown(fixture->renderer, view);
    ok = ok && check(texture != NULL, "look at the last frame");
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    ok = ok && check(source->n_locks == 1, "the look leaves the other holder's lock");
  }
  if (source->n_locks > 0) {
    wlr_buffer_unlock(source);
  }
  wlr_buffer_drop(source);
  return ok;
}

// A client's commit of `memory`: a buffer of its own over the same dmabuf, shown by `node`.
static struct client_view_buffer*
commit_client_buffer(struct fixture* fixture, struct wlr_scene_buffer* node, struct wlr_buffer* memory) {
  struct client_view_buffer* view = calloc(1, sizeof(*view));
  if (view == NULL) {
    return NULL;
  }
  view->source = memory;
  wlr_buffer_init(&view->base, &client_view_impl, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_client_buffer* client = wlr_client_buffer_create(&view->base, fixture->renderer);
  if (client == NULL) {
    wlr_buffer_drop(&view->base);
    return NULL;
  }
  wlr_scene_buffer_set_buffer(node, &client->base);
  wlr_buffer_unlock(&client->base);
  return view;
}

// A covering window with alpha keeps changing over an opaque one whose buffer the client got back while it was idle.
static bool test_scanout_released_under_video(struct fixture* fixture) {
  enum { CHANGING_FRAMES = 3, RELEASED_FRAMES = 2 };
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  bool ok = check(wlr_output_commit_state(fixture->output, &enable), "enable the output");
  wlr_output_state_finish(&enable);
  struct wlr_buffer* memory = create_output_buffer(fixture, DRM_FORMAT_XRGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* video[2] = {
      create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT),
      create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT),
  };
  struct client_view_buffer* views[1 + 2 * (CHANGING_FRAMES + RELEASED_FRAMES)] = {0};
  size_t commits = 0;
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  ok = ok
      && check(memory != NULL && video[0] != NULL && video[1] != NULL && scene_output != NULL, "create the scene")
      && check(fill_red(fixture, memory), "draw the window")
      && check(fill_color(fixture, video[0], (struct wlr_render_color){.g = 0.5f, .a = 0.5f}), "draw a video frame")
      && check(fill_color(fixture, video[1], (struct wlr_render_color){.b = 0.5f, .a = 0.5f}), "draw a video frame");
  struct wlr_scene_buffer* window = ok ? wlr_scene_buffer_create(&scene->tree, NULL) : NULL;
  struct wlr_scene_buffer* cover = ok ? wlr_scene_buffer_create(&scene->tree, NULL) : NULL;
  if (ok) {
    wlr_scene_output_set_planes_for_test(scene_output, true);
    wlr_scene_output_set_overlay_planes_enabled(scene_output, true);
    views[commits] = commit_client_buffer(fixture, window, memory);
    ok = check(views[commits++] != NULL, "commit the window");
  }

  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  for (int frame = 0; ok && frame < CHANGING_FRAMES + RELEASED_FRAMES; frame++) {
    const bool released = frame >= CHANGING_FRAMES;
    if (frame == CHANGING_FRAMES) {
      const int64_t idle = get_current_time_msec() + 100 * FX_CLIENT_IMPORT_IDLE_MS;
      fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
      fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
      ok = check(views[0]->base.n_locks == 0, "the client gets the covered buffer back")
          && check(fill_color(fixture, memory, (struct wlr_render_color){.r = 1, .g = 1, .b = 1, .a = 1}),
                   "draw the next picture");
    }
    // Two commits back to back: the cover counts as a window that keeps changing.
    for (int commit = 0; ok && commit < 2; commit++) {
      views[commits] = commit_client_buffer(fixture, cover, video[(frame + commit) % 2]);
      ok = check(views[commits++] != NULL, "commit a video frame");
    }
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    ok = ok && check(wlr_scene_output_build_state(scene_output, &state, NULL) && state.buffer != NULL, "build a frame");
    if (ok && !released) {
      ok = check(strcmp(scene_output->overlay_refusal, "active, video layer") == 0, "the cover takes the video layer");
    } else if (ok) {
      // Half green and half blue, each over the red the client committed.
      const uint8_t expected[2][4] = {{0, 128, 128, 255}, {128, 0, 128, 255}}; // B G R A
      uint8_t shown[4] = {0};
      ok = check(!wlr_scene_output_planes_active(scene_output), "a window without a buffer to show takes no plane")
          && check(strcmp(scene_output->overlay_refusal, "no dmabuf") == 0, "the frame composites")
          && check(fixture_read_pixel(fixture, state.buffer, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown), "read the frame")
          && check(codes_close(shown, expected[(frame + 1) % 2], 2), "the frame shows what both committed");
    }
    ok = ok && check(wlr_output_commit_state(fixture->output, &state), "commit a frame");
    wlr_output_state_finish(&state);
  }

  wlr_scene_node_destroy(&scene->tree.node);
  for (size_t i = 0; i < commits; i++) {
    if (views[i] != NULL) {
      wlr_buffer_drop(&views[i]->base);
    }
  }
  for (size_t i = 0; i < 2; i++) {
    if (video[i] != NULL) {
      wlr_buffer_drop(video[i]);
    }
  }
  if (memory != NULL) {
    wlr_buffer_drop(memory);
  }
  return ok;
}

// BT.1886 luminances of the curve cache tests, one set per index; index 0 is what a buffer that states none takes.
static struct wlr_color_luminances curve_inputs(int index) {
  return (struct wlr_color_luminances){.min = 0.01f + 0.01f * index, .max = 100.0f + 10.0f * index};
}

// One frame that draws the video once per input set from `first` on, each into its own column, and checks each column.
static bool draw_curve_inputs(
    struct fixture* fixture, struct wlr_texture* video, const uint8_t codes[static 4], struct wlr_buffer* output,
    int first, int count
) {
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, output, NULL);
  if (!check(pass != NULL, "begin render pass")) {
    return false;
  }
  for (int i = 0; i < count; i++) {
    const struct wlr_color_luminances luminances = curve_inputs(first + i);
    fx_render_pass_add_texture(
        fx_get_render_pass(pass),
        &(struct fx_render_texture_options){
            .base = {
                .texture = video,
                .dst_box = {.x = i, .width = 1, .height = TEST_HEIGHT},
                .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_BT1886,
            },
            .luminances = &luminances,
        }
    );
  }
  uint8_t drawn[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  bool ok = check(wlr_render_pass_submit(pass), "draw the video")
      && check(read_buffer(fixture, output, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, drawn), "read output");
  for (int i = 0; ok && i < count; i++) {
    const struct wlr_color_luminances luminances = curve_inputs(first + i);
    const float black = powf(luminances.min, 1.0f / 2.4f), white = powf(luminances.max, 1.0f / 2.4f);
    uint8_t expected[4] = {0, 0, 0, 255};
    for (size_t channel = 0; channel < 3; channel++) {
      const float nits =
          powf(white - black, 2.4f) * powf((float)codes[channel] / 255.0f + black / (white - black), 2.4f);
      const float linear = fmaxf((nits - luminances.min) / (luminances.max - luminances.min), 0.0f);
      expected[channel] = to_u8(linear_to_srgb(linear));
    }
    ok = check(
        codes_close(&drawn[(TEST_HEIGHT / 2 * TEST_WIDTH + i) * 4], expected, 1),
        "a video is right with and without its curve"
    );
  }
  return ok;
}

// The slot that holds input set `index`, NULL when none does.
static const struct fx_color_curve* curve_slot(const struct fx_renderer* renderer, int index) {
  const struct wlr_color_luminances luminances = curve_inputs(index);
  for (size_t i = 0; i < sizeof(renderer->color_curves) / sizeof(renderer->color_curves[0]); i++) {
    const struct fx_color_curve* slot = &renderer->color_curves[i];
    if (slot->used && slot->min_luminance == luminances.min && slot->max_luminance == luminances.max) {
      return slot;
    }
  }
  return NULL;
}

static int fitted_curves(const struct fx_renderer* renderer) {
  int fitted = 0;
  for (size_t i = 0; i < sizeof(renderer->color_curves) / sizeof(renderer->color_curves[0]); i++) {
    fitted += renderer->color_curves[i].used && renderer->color_curves[i].valid;
  }
  return fitted;
}

// The render thread's loop takes the curve fits off the draws.
static bool check_curve_cache(struct fixture* fixture, struct wl_event_loop* loop, struct wlr_buffer* output) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  const uint8_t codes[4] = {64, 16, 128, 255};
  struct wlr_texture* video = wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, 4, 1, 1, codes);
  bool ok = check(video != NULL, "create the video texture")
      && draw_curve_inputs(fixture, video, codes, output, 0, 1)
      && check(
          renderer->color_curve_idle == NULL && fitted_curves(renderer) == 1,
          "a video that states no luminances has its curve from the start"
      );

  // Five new input sets in one frame: one fit per idle.
  for (int round = 0; ok && round < 5; round++) {
    ok = draw_curve_inputs(fixture, video, codes, output, 1, 5);
    wl_event_loop_dispatch(loop, 0);
    ok = ok && check(fitted_curves(renderer) == 2 + round, "each idle fits one waiting curve");
  }

  // Nine input sets on eight slots: those held stay, and the ninth converts in full.
  struct fx_color_curve held[sizeof(renderer->color_curves) / sizeof(renderer->color_curves[0])];
  for (int round = 0; ok && round < 60; round++) {
    ok = draw_curve_inputs(fixture, video, codes, output, 0, 9);
    wl_event_loop_dispatch(loop, 0);
    if (round == 8) {
      memcpy(held, renderer->color_curves, sizeof(held));
    }
    for (size_t i = 0; ok && round >= 8 && i < sizeof(held) / sizeof(held[0]); i++) {
      const struct fx_color_curve* slot = &renderer->color_curves[i];
      ok = check(
          slot->used && slot->valid && slot->min_luminance == held[i].min_luminance
              && slot->max_luminance == held[i].max_luminance,
          "inputs in use keep their slots"
      );
    }
  }
  ok = ok && check(curve_slot(renderer, 8) == NULL, "the ninth input set finds no room");

  if (video != NULL) {
    wlr_texture_destroy(video);
  }
  return ok;
}

// A machine short of memory can hold the copy's allocation for seconds, so only the render thread makes it.
static bool test_client_import_thread(struct fixture* fixture) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct wl_event_loop* loop = wl_event_loop_create();
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* output = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_texture* texture = NULL;
  bool ok = check(loop != NULL && source != NULL && output != NULL, "allocate buffers")
      && check(fill_red(fixture, source), "fill the client buffer");
  if (ok) {
    struct client_view_buffer* client = calloc(1, sizeof(*client));
    client->source = source;
    wlr_buffer_init(&client->base, &client_view_impl, TEST_WIDTH, TEST_HEIGHT);
    texture = wlr_texture_from_buffer(fixture->renderer, &client->base);
    struct fx_framebuffer* framebuffer = fx_framebuffer_get_or_create(renderer, &client->base);
    ok = check(texture != NULL && framebuffer != NULL, "import the client buffer")
        && check(fx_renderer_start_render_thread(fixture->renderer, loop), "start the render thread");
    for (int recommit = 0; ok && recommit < 2; ++recommit) {
      const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
      fx_renderer_inject_submit_stall(fixture->renderer, 300);
      const int64_t before = get_current_time_msec();
      fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
      ok = check(get_current_time_msec() - before < 150, "the main thread does not wait for the copy")
          && check(
               fx_render_thread_location(renderer->render_thread) == FX_CONTEXT_AWAY && framebuffer->shadow_tex == 0,
               "the render thread makes the copy"
          );
      if (recommit == 0) {
        fx_framebuffer_drop_shadow(framebuffer);
      }
      while (ok && fx_render_thread_location(renderer->render_thread) == FX_CONTEXT_AWAY) {
        wl_event_loop_dispatch(loop, -1);
      }
      ok = ok
          && (recommit == 0 ? check(
                                  framebuffer->shadow_tex == 0 && renderer->shadow_bytes == 0,
                                  "a buffer committed again during the copy drops it"
                              )
                            : check(framebuffer->shadow_tex != 0, "the buffer takes the finished copy"));
    }
    if (ok) {
      const int64_t idle = get_current_time_msec() + 2 * FX_CLIENT_IMPORT_IDLE_MS;
      fx_renderer_trim_client_imports(renderer, idle, FX_CLIENT_IMPORT_IDLE_MS);
      ok = check(client->base.n_locks == 0, "the client gets its buffer back");
    }
    ok = ok && check_curve_cache(fixture, loop, output);
    fx_render_thread_destroy(renderer->render_thread);
    renderer->render_thread = NULL;
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
    const uint8_t red[4] = {255, 0, 0, 255};
    const int center = (TEST_HEIGHT / 2 * TEST_WIDTH + TEST_WIDTH / 2) * 4;
    ok = ok
        && draw_texture(fixture, texture, output, pixels)
        && check(codes_close(&pixels[center], red, 1), "the copy shows the client content");
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    wlr_buffer_drop(&client->base);
  }
  if (output != NULL) {
    wlr_buffer_drop(output);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  if (loop != NULL) {
    fx_renderer_set_event_loop(fixture->renderer, NULL);
    wl_event_loop_destroy(loop);
  }
  return ok;
}

static bool test_implicit_srgb_target(struct fixture* fixture) {
  const uint8_t input[4] = {17, 17, 45, 255};
  uint8_t implicit_output[4] = {0};
  uint8_t explicit_output[4] = {0};
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
  bool ok = check(transform != NULL, "create sRGB output transform")
      && render_texture(
                fixture, 1, 1, DRM_FORMAT_ABGR8888, DRM_FORMAT_ABGR8888, 4, input, WLR_COLOR_TRANSFER_FUNCTION_SRGB,
                &srgb, NULL, NULL, NULL, false, DRM_FORMAT_ABGR8888, 4, implicit_output
      )
      && codes_close(implicit_output, input, 0)
      && render_texture(
                fixture, 1, 1, DRM_FORMAT_ABGR8888, DRM_FORMAT_ABGR8888, 4, input, WLR_COLOR_TRANSFER_FUNCTION_SRGB,
                &srgb, NULL, transform, NULL, false, DRM_FORMAT_ABGR8888, 4, explicit_output
      )
      && codes_close(explicit_output, implicit_output, 1);
  wlr_color_transform_unref(transform);
  return ok;
}

static bool test_gamma22_to_srgb(struct fixture* fixture) {
  const uint8_t dark_input[4] = {24, 24, 49, 255};
  const uint8_t dark_expected[4] = {17, 17, 45, 255};
  uint8_t dark_output[4] = {0};
  const uint8_t yellow_input[4] = {255, 245, 154, 255};
  const uint8_t yellow_expected[4] = {255, 245, 155, 255};
  uint8_t yellow_output[4] = {0};
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  return render_texture(
             fixture, 1, 1, DRM_FORMAT_ABGR8888, DRM_FORMAT_ABGR8888, 4, dark_input,
             WLR_COLOR_TRANSFER_FUNCTION_GAMMA22, &srgb, NULL, NULL, NULL, false, DRM_FORMAT_ABGR8888, 4, dark_output
         )
      && codes_close(dark_output, dark_expected, 1)
      && render_texture(
             fixture, 1, 1, DRM_FORMAT_ABGR8888, DRM_FORMAT_ABGR8888, 4, yellow_input,
             WLR_COLOR_TRANSFER_FUNCTION_GAMMA22, &srgb, NULL, NULL, NULL, false, DRM_FORMAT_ABGR8888, 4, yellow_output
      )
      && codes_close(yellow_output, yellow_expected, 1);
}

static bool test_pq_roundtrip(struct fixture* fixture) {
  const uint8_t input[4] = {96, 144, 208, 255};
  uint8_t output[4] = {0};
  struct wlr_color_primaries bt2020;
  wlr_color_primaries_from_named(&bt2020, WLR_COLOR_NAMED_PRIMARIES_BT2020);
  const float input_luminance = 10000.0f / 203.0f;
  struct wlr_color_transform* transform = create_output_transform(
      WLR_COLOR_NAMED_PRIMARIES_BT2020, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, 203.0f / 10000.0f
  );
  bool ok =
      check(transform != NULL, "create PQ output transform")
      && render_texture(
          fixture, 1, 1, DRM_FORMAT_ABGR8888, DRM_FORMAT_ABGR8888, 4, input, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
          &bt2020, &input_luminance, transform, NULL, false, DRM_FORMAT_ABGR8888, 4, output
      )
      && codes_close(output, input, 1);
  wlr_color_transform_unref(transform);
  return ok;
}

static bool test_bt2020_to_srgb(struct fixture* fixture) {
  const uint8_t input[4] = {156, 132, 104, 255};
  uint8_t output[4] = {0};
  struct wlr_color_primaries srgb;
  struct wlr_color_primaries bt2020;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  wlr_color_primaries_from_named(&bt2020, WLR_COLOR_NAMED_PRIMARIES_BT2020);
  float matrix[9];
  wlr_color_primaries_transform_absolute_colorimetric(&bt2020, &srgb, matrix);
  float linear[3] = {
      srgb_to_linear((float)input[0] / 255.0f),
      srgb_to_linear((float)input[1] / 255.0f),
      srgb_to_linear((float)input[2] / 255.0f),
  };
  uint8_t expected[4] = {0};
  for (size_t row = 0; row < 3; row++) {
    float value = matrix[row * 3] * linear[0] + matrix[row * 3 + 1] * linear[1] + matrix[row * 3 + 2] * linear[2];
    expected[row] = to_u8(linear_to_srgb(fmaxf(value, 0.0f)));
  }
  expected[3] = 255;
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
  bool ok = check(transform != NULL, "create sRGB output transform")
      && render_texture(
                fixture, 1, 1, DRM_FORMAT_ABGR8888, DRM_FORMAT_ABGR8888, 4, input, WLR_COLOR_TRANSFER_FUNCTION_SRGB,
                &bt2020, NULL, transform, NULL, false, DRM_FORMAT_ABGR8888, 4, output
      )
      && codes_close(output, expected, 1);
  wlr_color_transform_unref(transform);
  return ok;
}

static uint32_t select_10bit_format(struct fixture* fixture) {
  if (get_render_format(fixture, DRM_FORMAT_ABGR2101010) != NULL) {
    return DRM_FORMAT_ABGR2101010;
  }
  if (get_render_format(fixture, DRM_FORMAT_XBGR2101010) != NULL) {
    return DRM_FORMAT_XBGR2101010;
  }
  return DRM_FORMAT_INVALID;
}

// A real pixel buffer imported by the renderer, without first painting its
// extended-range values through another compositor render pass.
struct linear_test_buffer {
  struct wlr_buffer base;
  uint16_t pixels[2][4];
};

static void linear_buffer_destroy(struct wlr_buffer* base) {
  struct linear_test_buffer* buffer = wl_container_of(base, buffer, base);
  free(buffer);
}

static bool
linear_buffer_begin_access(struct wlr_buffer* base, uint32_t flags, void** data, uint32_t* format, size_t* stride) {
  if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) {
    return false;
  }
  struct linear_test_buffer* buffer = wl_container_of(base, buffer, base);
  *data = buffer->pixels;
  *format = DRM_FORMAT_ABGR16161616F;
  *stride = base->width * sizeof(buffer->pixels[0]);
  return true;
}

static void linear_buffer_end_access(struct wlr_buffer* base) { (void)base; }

static const struct wlr_buffer_impl linear_buffer_impl = {
    .destroy = linear_buffer_destroy,
    .begin_data_ptr_access = linear_buffer_begin_access,
    .end_data_ptr_access = linear_buffer_end_access,
};

static struct wlr_buffer* create_linear_buffer(const float pixels[static 2][4]) {
  struct linear_test_buffer* buffer = calloc(1, sizeof(*buffer));
  if (buffer == NULL) {
    return NULL;
  }
  for (size_t sample = 0; sample < 2; sample++) {
    for (size_t channel = 0; channel < 4; channel++) {
      buffer->pixels[sample][channel] = float_to_half(pixels[sample][channel]);
    }
  }
  wlr_buffer_init(&buffer->base, &linear_buffer_impl, 2, 1);
  return &buffer->base;
}

static bool enable_color_scene_output(struct fixture* fixture) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, true);
  wlr_output_state_set_custom_mode(&state, TEST_WIDTH, TEST_HEIGHT, 0);
  bool ok = wlr_output_commit_state(fixture->output, &state);
  wlr_output_state_finish(&state);
  return check(ok, "enable color scene output");
}

// Builds the scene's frame and shows it; the buffer comes back locked.
static struct wlr_buffer* show_scene_frame(
    struct fixture* fixture, struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options
) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  struct wlr_buffer* buffer = NULL;
  if (wlr_scene_output_build_state(scene_output, &state, options)
      && state.buffer != NULL
      && wlr_output_commit_state(fixture->output, &state)) {
    buffer = wlr_buffer_lock(state.buffer);
  }
  wlr_output_state_finish(&state);
  return buffer;
}

// A frame in which nothing changed (the pointer's plane moved, a client asked for a frame) shows the picture that is on
// screen, without drawing. Everything that needs a new picture gets one.
static bool test_scene_picture_stays(struct fixture* fixture) {
  if (!enable_color_scene_output(fixture)) {
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  const float red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
  const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
  struct wlr_scene_rect* rect =
      scene_output != NULL ? wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, red) : NULL;
  if (!check(rect != NULL, "create the scene")) {
    return false;
  }

  struct wlr_buffer* first = show_scene_frame(fixture, scene_output, NULL);
  struct wlr_buffer* still = show_scene_frame(fixture, scene_output, NULL);
  bool ok = check(first != NULL && still == first, "a frame without a change shows the same picture");

  wlr_scene_rect_set_color(rect, green);
  struct wlr_buffer* changed = show_scene_frame(fixture, scene_output, NULL);
  uint8_t shown[4] = {0};
  ok = check(changed != NULL && changed != first, "a change draws a new picture")
      && check(
           fixture_read_display_pixel(fixture, changed, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown)
               && shown[1] == 255
               && shown[2] == 0,
           "the new picture shows the change"
      )
      && ok;

  struct wlr_buffer* captured =
      show_scene_frame(fixture, scene_output, &(struct wlr_scene_output_state_options){.capture_sdr = true});
  ok = check(captured != NULL && captured != changed, "a capture that needs its own pass draws") && ok;

  // Another picture took the screen (the zoomed one): the scene's own must be drawn again, not `captured`.
  struct wlr_output_state other;
  wlr_output_state_init(&other);
  wlr_output_state_set_buffer(&other, first);
  ok = check(wlr_output_commit_state(fixture->output, &other), "show another picture") && ok;
  wlr_output_state_finish(&other);
  struct wlr_buffer* back = show_scene_frame(fixture, scene_output, NULL);
  ok = check(back != NULL && back != first && back != captured, "a picture that left the screen is not shown again")
      && ok;

  wlr_buffer_unlock(first);
  wlr_buffer_unlock(still);
  wlr_buffer_unlock(changed);
  wlr_buffer_unlock(captured);
  wlr_buffer_unlock(back);

  // The picture on screen shows a node that captures leave out: a capture gets a frame of its own.
  wlr_scene_node_set_capture_excluded(&rect->node, true);
  struct wlr_buffer* with_node = show_scene_frame(fixture, scene_output, NULL);
  struct wlr_buffer* without_node =
      show_scene_frame(fixture, scene_output, &(struct wlr_scene_output_state_options){.hide_capture_excluded = true});
  ok = check(
           with_node != NULL
               && without_node != NULL
               && without_node != with_node
               && wlr_scene_output_capture_exclusion(scene_output) == WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN,
           "a capture that leaves a node out does not read the picture that shows it"
       )
      && ok;
  wlr_buffer_unlock(with_node);
  wlr_buffer_unlock(without_node);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Present each frame to consume damage. Metadata setters must then damage a
// static scene themselves instead of relying on source-buffer repaint damage.
static bool render_metadata_scene(
    struct fixture* fixture, struct wlr_scene_output* scene_output, bool hdr, uint8_t pixels[static 2][4]
) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  const struct wlr_output_image_description description = {
      .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
      .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
  };
  bool ok = wlr_output_state_set_image_description(&state, hdr ? &description : NULL)
      && check(wlr_scene_output_build_state(scene_output, &state, NULL), "render color metadata scene")
      && check(state.buffer != NULL, "color metadata scene produced a buffer");
  for (size_t sample = 0; ok && sample < 2; sample++) {
    ok = fixture_read_display_pixel(
        fixture, state.buffer, (2 * sample + 1) * TEST_WIDTH / 4, TEST_HEIGHT / 2, pixels[sample]
    );
  }
  if (ok) {
    // The headless backend supports SDR presentation; exercise pending HDR
    // rendering without asking it to validate a physical HDR output mode.
    struct wlr_output_state present = state;
    present.committed &= ~WLR_OUTPUT_STATE_IMAGE_DESCRIPTION;
    ok = check(wlr_output_commit_state(fixture->output, &present), "present color metadata scene");
  }
  wlr_output_state_finish(&state);
  return ok;
}

static bool check_pq_scene_pixel(const uint8_t pixel[static 4], const float nits[static 3], const char* label) {
  bool ok = true;
  for (size_t channel = 0; channel < 3; channel++) {
    int expected = to_u8(linear_to_pq(nits[channel] / 10000.0f));
    int actual = pixel[2 - channel];
    if (abs(actual - expected) > 2) {
      fprintf(stderr, "FAIL: %s channel %zu: PQ code %d, expected %d\n", label, channel, actual, expected);
      ok = false;
    }
  }
  return ok;
}

static bool test_scene_custom_color(struct fixture* fixture) {
  if (!enable_color_scene_output(fixture)) {
    return false;
  }
  const float source_pixels[2][4] = {{0.25f, 0.5f, 0.125f, 1.0f}, {0.25f, 0.5f, 0.125f, 1.0f}};
  struct wlr_buffer* source = create_linear_buffer(source_pixels);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  struct wlr_scene_buffer* original = scene != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  struct wlr_scene_buffer* copy = scene != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  bool ok = check(source != NULL && output != NULL && original != NULL && copy != NULL, "create custom color scene");
  if (!ok) {
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(output, false);
  wlr_scene_output_set_sdr_white_level(output, 203.0f);
  wlr_scene_buffer_set_dest_size(original, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_dest_size(copy, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_filter_mode(original, WLR_SCALE_FILTER_NEAREST);
  wlr_scene_buffer_set_filter_mode(copy, WLR_SCALE_FILTER_NEAREST);
  wlr_scene_node_set_enabled(&copy->node, false);
  wlr_scene_buffer_set_transfer_function(original, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR);
  wlr_scene_buffer_set_primaries(original, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  uint8_t shown[2][4] = {0};
  // Initialize the backend's SDR swapchain before using pending HDR states.
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  // Independently rounded sRGB to BT.2020 primary conversion.
  const float baseline[3] = {
      (0.627404f * 0.25f + 0.329283f * 0.5f + 0.043313f * 0.125f) * 203.0f,
      (0.069097f * 0.25f + 0.919540f * 0.5f + 0.011362f * 0.125f) * 203.0f,
      (0.016392f * 0.25f + 0.088013f * 0.5f + 0.895595f * 0.125f) * 203.0f,
  };
  ok = check_pq_scene_pixel(shown[0], baseline, "named sRGB baseline") && ok;
  ok = check(!wlr_scene_output_needs_frame(output), "presented color scene has no pending frame") && ok;

  struct wlr_color_primaries bt2020;
  wlr_color_primaries_from_named(&bt2020, WLR_COLOR_NAMED_PRIMARIES_BT2020);
  wlr_scene_buffer_set_custom_primaries(original, &bt2020);
  ok = check(wlr_scene_output_needs_frame(output), "custom primary change damages a static scene") && ok;
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  const float custom_primaries_light[3] = {0.25f * 203.0f, 0.5f * 203.0f, 0.125f * 203.0f};
  ok = check_pq_scene_pixel(shown[0], custom_primaries_light, "custom BT.2020 overrides named sRGB") && ok;
  const struct wlr_color_luminances luminances = {.min = 0.0f, .max = 1000.0f, .reference = 203.0f};
  wlr_scene_buffer_set_luminances(original, &luminances, true);
  ok = check(wlr_scene_output_needs_frame(output), "custom luminance change damages a static scene") && ok;
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  const float custom_light[3] = {250.0f, 500.0f, 125.0f};
  ok = check_pq_scene_pixel(shown[0], custom_light, "custom luminances change light output") && ok;

  wlr_scene_buffer_set_luminance_multiplier(original, 0.75f);
  wlr_scene_buffer_copy_color(copy, original);
  wlr_scene_node_set_enabled(&original->node, false);
  wlr_scene_node_set_enabled(&copy->node, true);
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  const float copied_light[3] = {187.5f, 375.0f, 93.75f};
  ok = check_pq_scene_pixel(shown[0], copied_light, "copied primary, transfer, luminance and multiplier state") && ok;

  // A copied preview/snapshot owns its metadata independently of the source.
  wlr_scene_buffer_set_custom_primaries(original, NULL);
  wlr_scene_buffer_set_luminances(original, NULL, false);
  wlr_scene_buffer_set_luminance_multiplier(original, 1.0f);
  wlr_scene_output_set_sdr_white_level(output, 500.0f);
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  ok = check_pq_scene_pixel(shown[0], copied_light, "copy retains independent absolute luminance state") && ok;

  wlr_scene_node_set_enabled(&original->node, true);
  wlr_scene_node_set_enabled(&copy->node, false);
  wlr_scene_output_set_sdr_white_level(output, 203.0f);
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  ok = check_pq_scene_pixel(shown[0], baseline, "unsetting custom metadata restores named defaults") && ok;
  wlr_scene_buffer_copy_color(copy, original);
  wlr_scene_node_set_enabled(&original->node, false);
  wlr_scene_node_set_enabled(&copy->node, true);
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  ok = check_pq_scene_pixel(shown[0], baseline, "copying default state clears previous custom metadata") && ok;
out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  return ok;
}

static bool test_scene_scrgb_absolute_luminance(struct fixture* fixture) {
  if (!enable_color_scene_output(fixture)) {
    return false;
  }
  const float source_pixels[2][4] = {{1.0f, 1.0f, 1.0f, 1.0f}, {10.0f, 10.0f, 10.0f, 1.0f}};
  struct wlr_buffer* source = create_linear_buffer(source_pixels);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  struct wlr_scene_buffer* content = scene != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  bool ok = check(source != NULL && output != NULL && content != NULL, "create absolute scRGB scene");
  if (!ok) {
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(output, false);
  wlr_scene_buffer_set_dest_size(content, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_filter_mode(content, WLR_SCALE_FILTER_NEAREST);
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR);
  wlr_scene_buffer_set_primaries(content, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  wlr_scene_buffer_set_luminance_multiplier(content, 80.0f / 203.0f);
  wlr_scene_buffer_set_luminances(content, NULL, true);
  uint8_t shown[2][4] = {0};
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  const float white_levels[] = {203.0f, 500.0f, 203.0f};
  for (size_t round = 0; round < sizeof(white_levels) / sizeof(white_levels[0]); round++) {
    wlr_scene_output_set_sdr_white_level(output, white_levels[round]);
    ok = render_metadata_scene(fixture, output, true, shown) && ok;
    const float reference[3] = {80.0f, 80.0f, 80.0f};
    const float highlight[3] = {800.0f, 800.0f, 800.0f};
    ok = check_pq_scene_pixel(shown[0], reference, "scRGB 1.0 remains 80 nits across output white transitions") && ok;
    ok = check_pq_scene_pixel(shown[1], highlight, "scRGB highlight remains 800 nits across output white transitions")
        && ok;
  }
out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  return ok;
}

static bool test_scene_hdr_sdr_fallback(struct fixture* fixture) {
  if (!enable_color_scene_output(fixture)) {
    return false;
  }
  const float scrgb_pixels[2][4] = {{4.0f, 4.0f, 4.0f, 1.0f}, {16.0f, 16.0f, 16.0f, 1.0f}};
  const float sdr_pixels[2][4] = {{1.0f, 1.0f, 1.0f, 1.0f}, {0.5f, 0.5f, 0.5f, 1.0f}};
  const float pq_pixels[2][4] = {
      {linear_to_pq(320.0f / 10000.0f), linear_to_pq(320.0f / 10000.0f), linear_to_pq(320.0f / 10000.0f), 1.0f},
      {linear_to_pq(1280.0f / 10000.0f), linear_to_pq(1280.0f / 10000.0f), linear_to_pq(1280.0f / 10000.0f), 1.0f},
  };
  const float alpha_pixels[2][4] = {{2.0f, 1.0f, 0.5f, 0.5f}, {4.0f, 2.0f, 1.0f, 1.0f}};
  struct wlr_buffer* sources[] = {
      create_linear_buffer(scrgb_pixels),
      create_linear_buffer(sdr_pixels),
      create_linear_buffer(pq_pixels),
      create_linear_buffer(alpha_pixels),
  };
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  struct wlr_scene_rect* background =
      scene != NULL ? wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black) : NULL;
  struct wlr_scene_buffer* content =
      scene != NULL && sources[0] != NULL ? wlr_scene_buffer_create(&scene->tree, sources[0]) : NULL;
  bool ok = check(
      output != NULL
          && background != NULL
          && content != NULL
          && sources[1] != NULL
          && sources[2] != NULL
          && sources[3] != NULL,
      "create HDR to SDR fallback scene"
  );
  if (!ok) {
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(output, false);
  wlr_scene_output_set_sdr_white_level(output, 203.0f);
  wlr_scene_buffer_set_dest_size(content, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_filter_mode(content, WLR_SCALE_FILTER_NEAREST);
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR);
  wlr_scene_buffer_set_primaries(content, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  wlr_scene_buffer_set_luminance_multiplier(content, 80.0f / 203.0f);
  wlr_scene_buffer_set_luminances(content, NULL, true);

  uint8_t fallback[2][4] = {0};
  ok = render_metadata_scene(fixture, output, false, fallback) && ok;
  for (size_t channel = 0; channel < 3; channel++) {
    ok = check(
             fallback[0][channel] >= 220 && fallback[0][channel] < fallback[1][channel] && fallback[1][channel] < 255,
             "SDR fallback retains distinct scRGB highlights instead of clipping both to white"
         )
        && ok;
  }

  // A pending HDR output state must bypass the SDR shoulder immediately, then
  // returning to SDR must restore the same mapping without a source repaint.
  uint8_t shown[2][4] = {0};
  ok = render_metadata_scene(fixture, output, true, shown) && ok;
  const float moderate[3] = {320.0f, 320.0f, 320.0f};
  const float brighter[3] = {1280.0f, 1280.0f, 1280.0f};
  ok = check_pq_scene_pixel(shown[0], moderate, "scRGB SDR to HDR transition retains absolute brightness") && ok;
  ok = check_pq_scene_pixel(shown[1], brighter, "HDR highlights bypass SDR compression") && ok;
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  ok = check(
           codes_close(shown[0], fallback[0], 1) && codes_close(shown[1], fallback[1], 1),
           "returning from HDR restores SDR highlight mapping"
       )
      && ok;

  // Explicit linear SDR remains unchanged, including peak white. Ordinary SDR
  // is not passed through an HDR shoulder merely because it uses linear data.
  wlr_scene_buffer_set_buffer(content, sources[1]);
  wlr_scene_buffer_set_luminance_multiplier(content, 1.0f);
  wlr_scene_buffer_set_luminances(content, NULL, false);
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  const uint8_t white[4] = {255, 255, 255, 255};
  const uint8_t grey[4] = {188, 188, 188, 255};
  ok = check(
           codes_close(shown[0], white, 1) && codes_close(shown[1], grey, 1),
           "linear SDR peak white and midtones are unchanged"
       )
      && ok;

  const struct wlr_color_luminances hdr_gamma = {.min = 0.0f, .max = 160.0f, .reference = 80.0f};
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
  wlr_scene_buffer_set_luminances(content, &hdr_gamma, false);
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  ok = check(
           shown[0][0] > 235 && shown[0][0] < 255 && abs((int)shown[1][0] - 177) <= 1,
           "custom gamma HDR compresses highlights while preserving midtones below the knee"
       )
      && ok;

  wlr_scene_buffer_set_buffer(content, sources[2]);
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ);
  wlr_scene_buffer_set_luminances(content, NULL, false);
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  ok = check(
           codes_close(shown[0], fallback[0], 1) && codes_close(shown[1], fallback[1], 1),
           "equivalent PQ and scRGB light receives the same SDR mapping"
       )
      && ok;

  wlr_scene_buffer_set_buffer(content, sources[3]);
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR);
  wlr_scene_buffer_set_luminance_multiplier(content, 80.0f / 203.0f);
  wlr_scene_buffer_set_luminances(content, NULL, true);
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  for (size_t channel = 0; channel < 3; channel++) {
    ok = check(
             abs(2 * (int)shown[0][channel] - (int)shown[1][channel]) <= 3,
             "HDR mapping unpremultiplies before compression and restores alpha before blending"
         )
        && ok;
  }
out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
    if (sources[i] != NULL) {
      wlr_buffer_drop(sources[i]);
    }
  }
  return ok;
}

static bool test_scene_custom_white(struct fixture* fixture) {
  if (!enable_color_scene_output(fixture)) {
    return false;
  }
  const float source_pixels[2][4] = {{1.0f, 1.0f, 1.0f, 1.0f}, {0.25f, 0.25f, 0.25f, 1.0f}};
  struct wlr_buffer* source = create_linear_buffer(source_pixels);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  struct wlr_scene_buffer* content = scene != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  bool ok = check(source != NULL && output != NULL && content != NULL, "create custom white scene");
  if (!ok) {
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(output, false);
  wlr_scene_output_set_sdr_white_level(output, 203.0f);
  wlr_scene_buffer_set_dest_size(content, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_filter_mode(content, WLR_SCALE_FILTER_NEAREST);
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR);
  wlr_scene_buffer_set_primaries(content, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  uint8_t shown[2][4] = {0};
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  struct wlr_color_primaries primaries;
  wlr_color_primaries_from_named(&primaries, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  for (size_t round = 0; round < 3; round++) {
    if (round == 1) {
      primaries.white.x = 0.3457f;
      primaries.white.y = 0.3585f;
      wlr_scene_buffer_set_custom_primaries(content, &primaries);
      ok = check(wlr_scene_output_needs_frame(output), "custom D50 white damages the scene") && ok;
    } else if (round == 2) {
      wlr_scene_buffer_set_custom_primaries(content, NULL);
      ok = check(wlr_scene_output_needs_frame(output), "restoring D65 white damages the scene") && ok;
    }
    ok = render_metadata_scene(fixture, output, true, shown) && ok;
    const float white[3] = {203.0f, 203.0f, 203.0f};
    const float grey[3] = {50.75f, 50.75f, 50.75f};
    ok = check_pq_scene_pixel(shown[0], white, "custom white adapts reference white to neutral D65") && ok;
    ok = check_pq_scene_pixel(shown[1], grey, "custom white adapts grey to neutral D65") && ok;
  }
out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  return ok;
}

static bool test_scene_custom_bt1886(struct fixture* fixture) {
  if (!enable_color_scene_output(fixture)) {
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  struct wlr_scene_buffer* content = scene != NULL ? wlr_scene_buffer_create(&scene->tree, NULL) : NULL;
  bool ok = check(output != NULL && content != NULL, "create custom BT.1886 scene");
  if (!ok) {
    goto out;
  }
  wlr_scene_output_set_direct_scanout_enabled(output, false);
  wlr_scene_output_set_sdr_white_level(output, 203.0f);
  wlr_scene_buffer_set_dest_size(content, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_filter_mode(content, WLR_SCALE_FILTER_NEAREST);
  wlr_scene_buffer_set_transfer_function(content, WLR_COLOR_TRANSFER_FUNCTION_BT1886);
  wlr_scene_buffer_set_primaries(content, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  uint8_t shown[2][4] = {0};
  ok = render_metadata_scene(fixture, output, false, shown) && ok;
  const struct wlr_color_luminances luminances = {.min = 1.0f, .max = 100.0f, .reference = 80.0f};
  const float encoded[2][2] = {{0.0f, 0.5f}, {0.895941f, 1.0f}};
  // BT.1886 with 1-nit black, 100-nit peak and 80-nit reference, after
  // black-point compensation. The reference lies below the encoded peak.
  const float custom_light[2][2] = {{0.0f, 0.3205019744f}, {1.0f, 1.25316455696f}};
  for (size_t pair = 0; pair < 2; pair++) {
    float pixels[2][4];
    for (size_t sample = 0; sample < 2; sample++) {
      for (size_t channel = 0; channel < 3; channel++) {
        pixels[sample][channel] = encoded[pair][sample];
      }
      pixels[sample][3] = 1.0f;
    }
    struct wlr_buffer* source = create_linear_buffer(pixels);
    if (!check(source != NULL, "allocate BT.1886 source pixels")) {
      ok = false;
      break;
    }
    wlr_scene_buffer_set_buffer(content, source);
    wlr_buffer_drop(source);
    wlr_scene_buffer_set_luminances(content, NULL, false);
    ok = render_metadata_scene(fixture, output, true, shown) && ok;
    uint8_t defaults[2][4];
    memcpy(defaults, shown, sizeof(defaults));
    wlr_scene_buffer_set_luminances(content, &luminances, false);
    ok = check(wlr_scene_output_needs_frame(output), "custom BT.1886 luminances damage a static scene") && ok;
    ok = render_metadata_scene(fixture, output, true, shown) && ok;
    for (size_t sample = 0; sample < 2; sample++) {
      const float light = custom_light[pair][sample] * 203.0f;
      const float nits[3] = {light, light, light};
      ok = check_pq_scene_pixel(shown[sample], nits, "custom BT.1886 curve and reference after black compensation")
          && ok;
    }
    wlr_scene_buffer_set_luminances(content, NULL, false);
    ok = check(wlr_scene_output_needs_frame(output), "reset BT.1886 luminances damage a static scene") && ok;
    ok = render_metadata_scene(fixture, output, true, shown) && ok;
    ok = check(memcmp(defaults, shown, sizeof(defaults)) == 0, "clearing custom BT.1886 restores the default curve")
        && ok;
  }
  // On an SDR output, encoded as sRGB: the default black and peak, then others whose reference is the peak.
  const int codes[] = {0, 1, 2, 8, 16, 23, 24, 32, 48, 64, 96, 128, 160, 192, 224, 235, 254, 255};
  const float alphas[] = {1.0f, 0.5f};
  const struct wlr_color_luminances raised = {.min = 0.05f, .max = 120.0f, .reference = 120.0f};
  const struct wlr_color_luminances* settings[] = {NULL, &raised};
  for (size_t setting = 0; setting < sizeof(settings) / sizeof(settings[0]); setting++) {
    wlr_scene_buffer_set_luminances(content, settings[setting], false);
    const float min = settings[setting] != NULL ? settings[setting]->min : 0.01f;
    const float max = settings[setting] != NULL ? settings[setting]->max : 100.0f;
    const float black = powf(min, 1.0f / 2.4f), white = powf(max, 1.0f / 2.4f);
    for (size_t round = 0; round < sizeof(alphas) / sizeof(alphas[0]); round++) {
      for (size_t first = 0; first < sizeof(codes) / sizeof(codes[0]); first += 2) {
        float pixels[2][4];
        for (size_t sample = 0; sample < 2; sample++) {
          for (size_t channel = 0; channel < 3; channel++) {
            pixels[sample][channel] = (float)codes[first + sample] / 255.0f * alphas[round];
          }
          pixels[sample][3] = alphas[round];
        }
        struct wlr_buffer* source = create_linear_buffer(pixels);
        if (!check(source != NULL, "allocate BT.1886 ramp pixels")) {
          ok = false;
          goto out;
        }
        wlr_scene_buffer_set_buffer(content, source);
        wlr_buffer_drop(source);
        ok = render_metadata_scene(fixture, output, false, shown) && ok;
        for (size_t sample = 0; sample < 2; sample++) {
          const float encoded_value = (float)codes[first + sample] / 255.0f;
          const float nits = powf(white - black, 2.4f) * powf(encoded_value + black / (white - black), 2.4f);
          const float linear = fmaxf((nits - min) / (max - min), 0.0f);
          const int expected = to_u8(linear_to_srgb(linear) * alphas[round]);
          for (size_t channel = 0; channel < 3; channel++) {
            if (abs((int)shown[sample][channel] - expected) > 1) {
              fprintf(
                  stderr, "FAIL: BT.1886 %.2f to %.0f nits code %d alpha %.1f channel %zu: sRGB code %u, expected %d\n",
                  min, max, codes[first + sample], alphas[round], channel, shown[sample][channel], expected
              );
              ok = false;
            }
          }
        }
      }
    }
  }
out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  return ok;
}

static bool test_scrgb_negative_channels(struct fixture* fixture) {
  uint32_t format = select_10bit_format(fixture);
  if (!check(format != DRM_FORMAT_INVALID, "find scRGB 10-bit output format")) {
    return false;
  }
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  struct wlr_color_transform* transform = create_output_transform(
      WLR_COLOR_NAMED_PRIMARIES_BT2020, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, 203.0f / 10000.0f
  );
  if (!check(transform != NULL, "create scRGB output transform")) {
    return false;
  }
  bool ok = true;
  const float multiplier = 80.0f / 203.0f;
  const float levels[] = {1.0f, 10.0f};
  for (size_t sample = 0; sample < sizeof(levels) / sizeof(levels[0]); sample++) {
    // Independently rounded BT.2020 green in linear sRGB. Both negative
    // channels and the green channel above one must survive until conversion.
    const uint16_t input[4] = {
        float_to_half(-0.587641f * levels[sample]),
        float_to_half(1.132900f * levels[sample]),
        float_to_half(-0.100579f * levels[sample]),
        float_to_half(1.0f),
    };
    uint32_t pixel = 0;
    ok = render_texture(
             fixture, 1, 1, format, DRM_FORMAT_ABGR16161616F, sizeof(input), input,
             WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, &srgb, &multiplier, transform, NULL, false, format, sizeof(pixel),
             &pixel
         )
        && ok;
    const int red = pixel & 1023;
    const int green = (pixel >> 10) & 1023;
    const int blue = (pixel >> 20) & 1023;
    const int expected = lroundf(linear_to_pq(levels[sample] * 80.0f / 10000.0f) * 1023.0f);
    // FP16 quantization leaves tiny residual primary components. Pre-clamping
    // the negative input instead produces hundreds of PQ codes in red/blue.
    if (red > 45 || blue > 45 || abs(green - expected) > 3) {
      fprintf(
          stderr, "FAIL: scRGB green %.0f: PQ RGB %d %d %d, expected 0 %d 0\n", levels[sample], red, green, blue,
          expected
      );
      ok = false;
    }
  }
  wlr_color_transform_unref(transform);
  return ok;
}

static bool test_fp16(struct fixture* fixture, bool blur) {
  uint32_t format = select_10bit_format(fixture);
  if (!check(format != DRM_FORMAT_INVALID, "find 10-bit output format")) {
    return false;
  }
  const uint16_t input[4] = {
      float_to_half(1.5f),
      float_to_half(1.5f),
      float_to_half(1.5f),
      float_to_half(0.5f),
  };
  uint32_t output[TEST_WIDTH * TEST_HEIGHT] = {0};
  struct wlr_color_transform* transform =
      create_output_transform(WLR_COLOR_NAMED_PRIMARIES_SRGB, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, 203.0f / 10000.0f);
  struct blur_data blur_options = {
      .num_passes = 1,
      .radius = 1.0f,
      .brightness = 1.0f,
      .contrast = 1.0f,
      .saturation = 1.0f,
  };
  bool ok = check(transform != NULL, "create FP16 output transform")
      && render_texture(
                fixture, TEST_WIDTH, TEST_HEIGHT, format, DRM_FORMAT_ABGR16161616F, sizeof(input), input,
                WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, NULL, NULL, transform, blur ? &blur_options : NULL, false,
                format, TEST_WIDTH * sizeof(uint32_t), output
      );
  wlr_color_transform_unref(transform);
  if (!ok) {
    return false;
  }

  uint32_t pixel = output[(TEST_HEIGHT / 2) * TEST_WIDTH + TEST_WIDTH / 2];
  int actual = pixel & 0x3FF;
  int expected = lroundf(linear_to_pq(1.5f * 203.0f / 10000.0f) * 1023.0f);
  int sdr_white = lroundf(linear_to_pq(203.0f / 10000.0f) * 1023.0f);
  int tolerance = blur ? 6 : 2;
  return check(
             abs(actual - expected) <= tolerance,
             blur ? "blur preserves FP16 luminance" : "FP16 blend preserves luminance"
         )
      && check(actual > sdr_white + 2, "value remains above SDR white");
}

static bool test_fp16_blur_effects(struct fixture* fixture) {
  uint32_t format = select_10bit_format(fixture);
  if (!check(format != DRM_FORMAT_INVALID, "find 10-bit output format")) {
    return false;
  }
  const float input_linear = 0.05f;
  const uint16_t input[4] = {
      float_to_half(input_linear),
      float_to_half(input_linear),
      float_to_half(input_linear),
      float_to_half(1.0f),
  };
  uint32_t output[TEST_WIDTH * TEST_HEIGHT] = {0};
  struct wlr_color_transform* transform =
      create_output_transform(WLR_COLOR_NAMED_PRIMARIES_SRGB, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, 203.0f / 10000.0f);
  struct blur_data blur_options = {
      .num_passes = 1,
      .radius = 1.0f,
      .brightness = 0.9f,
      .contrast = 0.9f,
      .saturation = 1.1f,
  };
  bool ok = check(transform != NULL, "create FP16 blur-effects output transform")
      && render_texture(
                fixture, TEST_WIDTH, TEST_HEIGHT, format, DRM_FORMAT_ABGR16161616F, sizeof(input), input,
                WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, NULL, NULL, transform, &blur_options, false, format,
                TEST_WIDTH * sizeof(uint32_t), output
      );
  wlr_color_transform_unref(transform);
  if (!ok) {
    return false;
  }

  // Blur controls act on values encoded with the pass SDR curve, gamma 2.2 on
  // a PQ target, so they look the same as over the SDR content on SDR.
  float encoded = powf(input_linear, 1.0f / 2.2f);
  encoded = (encoded * 0.9f + 0.05f) - 0.1f;
  float expected_linear = powf(encoded, 2.2f);
  int expected = lroundf(linear_to_pq(expected_linear * 203.0f / 10000.0f) * 1023.0f);
  uint32_t pixel = output[(TEST_HEIGHT / 2) * TEST_WIDTH + TEST_WIDTH / 2];
  int actual = pixel & 0x3FF;
  return check(abs(actual - expected) <= 6, "FP16 blur effects preserve gamma-space brightness");
}

// The blur-artifact compensation copies the pass target into a scratch buffer
// and back. In two-pass mode the pass target holds linear light, so the copy
// must be lossless: any transfer-function conversion darkens the padding
// region around every blur node.
static bool test_fp16_save_restore(struct fixture* fixture) {
  uint32_t format = select_10bit_format(fixture);
  if (!check(format != DRM_FORMAT_INVALID, "find 10-bit output format")) {
    return false;
  }
  const float input_linear = 0.2f;
  const uint16_t input[4] = {
      float_to_half(input_linear),
      float_to_half(input_linear),
      float_to_half(input_linear),
      float_to_half(1.0f),
  };
  uint32_t output[TEST_WIDTH * TEST_HEIGHT] = {0};
  struct wlr_color_transform* transform =
      create_output_transform(WLR_COLOR_NAMED_PRIMARIES_SRGB, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, 203.0f / 10000.0f);
  bool ok = check(transform != NULL, "create FP16 save/restore output transform")
      && render_texture(
                fixture, TEST_WIDTH, TEST_HEIGHT, format, DRM_FORMAT_ABGR16161616F, sizeof(input), input,
                WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, NULL, NULL, transform, NULL, true, format,
                TEST_WIDTH * sizeof(uint32_t), output
      );
  wlr_color_transform_unref(transform);
  if (!ok) {
    return false;
  }

  int expected = lroundf(linear_to_pq(input_linear * 203.0f / 10000.0f) * 1023.0f);
  uint32_t pixel = output[(TEST_HEIGHT / 2) * TEST_WIDTH + TEST_WIDTH / 2];
  int actual = pixel & 0x3FF;
  return check(abs(actual - expected) <= 2, "FP16 save/restore round trip preserves luminance");
}

// An untransformed 10-bit pass must still use FP16 effect buffers for blur when
// half-float textures can be linearly filtered. Pixel averages alone cannot
// distinguish an 8-bit intermediate from the intended FP16 intermediate.
static bool test_sdr10_blur_buffer_format(struct fixture* fixture) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_XRGB2101010, TEST_WIDTH, TEST_HEIGHT);
  // Some GBM drivers advertise XR30 but cannot allocate it; XBGR2101010
  // exercises the same untransformed 10-bit effect-buffer path.
  if (target == NULL) {
    target = create_output_buffer(fixture, DRM_FORMAT_XBGR2101010, TEST_WIDTH, TEST_HEIGHT);
  }
  if (!check(target != NULL, "allocate 10-bit blur target")) {
    return false;
  }

  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "begin untransformed 10-bit blur pass")) {
    wlr_buffer_drop(target);
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct wlr_box box = {.width = TEST_WIDTH, .height = TEST_HEIGHT};
  pixman_region32_t region;
  pixman_region32_init_rect(&region, 0, 0, TEST_WIDTH, TEST_HEIGHT);
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = box,
          .color = {.r = 0.4f, .g = 0.25f, .b = 0.5f, .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );

  bool ok = check(!fx_pass->has_color_transform, "10-bit blur pass has no color transform")
      && check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "initialize 10-bit blur buffers");
  if (ok) {
    const float opacity = 1.0f;
    struct blur_data blur_data = {
        .num_passes = 2,
        .radius = 1.0f,
        .brightness = 1.0f,
        .contrast = 1.0f,
        .saturation = 1.0f,
    };
    struct fx_render_blur_pass_options blur_options = {
        .tex_options =
            {
                .base =
                    {
                        .dst_box = box,
                        .clip = &region,
                        .transform = WL_OUTPUT_TRANSFORM_NORMAL,
                        .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                        .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                        .alpha = &opacity,
                    },
                .clip_box = &box,
            },
        .blur_data = &blur_data,
        .blur_strength = 1.0f,
    };
    fx_render_pass_add_blur(fx_pass, &blur_options);

    struct fx_offscreen_buffers* fbos = fx_pass->fx_offscreen_buffers;
    uint32_t expected =
        fx_get_renderer(fixture->renderer)->exts.half_float_linear ? DRM_FORMAT_ABGR16161616F : DRM_FORMAT_ABGR8888;
    ok = check(
             fbos != NULL && fbos->output.effects_buffer != NULL && fbos->output.effects_buffer_swapped != NULL,
             "10-bit blur allocates both effect buffers"
         )
        && ok;
    if (fbos != NULL && fbos->output.effects_buffer != NULL && fbos->output.effects_buffer_swapped != NULL) {
      ok = check(
               fbos->output.effects_buffer->drm_format == expected
                   && fbos->output.effects_buffer_swapped->drm_format == expected,
               "untransformed 10-bit blur uses the expected effect format"
           )
          && ok;
    }
  }
  pixman_region32_fini(&region);
  ok = check(wlr_render_pass_submit(pass), "submit 10-bit blur pass") && ok;
  wlr_buffer_drop(target);
  return ok;
}

static bool test_shared_output_buffers(struct fixture* fixture) {
  bool ok = true;
  struct wlr_buffer* target_a = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* target_b = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
  if (!check(target_a != NULL && target_b != NULL, "allocate shared-output targets")
      || !check(transform != NULL, "create shared-output transform")) {
    ok = false;
    goto out;
  }

  const struct wlr_buffer_pass_options options = {
      .color_transform = transform,
  };
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_a, &options);
  if (!check(pass != NULL, "begin first shared-output pass")) {
    ok = false;
    goto out;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct fx_offscreen_buffers* output_buffers = fx_pass->output_buffers;
  struct fx_framebuffer* shared_blend = fx_pass->buffer;
  ok = check(output_buffers != NULL, "first output pass has output-local buffers") && ok;
  ok = check(fx_pass->needs_full_damage, "first shared blend pass requests full damage") && ok;
  if (output_buffers != NULL) {
    ok = check(output_buffers->blend_buffer == shared_blend, "first output pass targets the shared blend buffer") && ok;
  }
  bool submitted = submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.2f);
  ok = check(submitted, "submit first shared-output pass") && ok;
  if (!submitted) {
    goto out;
  }
  if (output_buffers != NULL) {
    ok = check(output_buffers->blend_valid, "first full frame validates the shared blend buffer") && ok;
  }

  pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_b, &options);
  if (!check(pass != NULL, "begin second shared-output pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  ok = check(fx_pass->output_buffers == output_buffers, "second target reuses the output-local buffer set") && ok;
  ok = check(fx_pass->buffer == shared_blend, "second target reuses the shared FP16 blend buffer") && ok;
  ok = check(!fx_pass->needs_full_damage, "valid shared blend skips repeated full damage") && ok;
  submitted = submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.4f);
  ok = check(submitted, "submit second shared-output pass") && ok;
  if (!submitted) {
    goto out;
  }

  pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target_a, &options);
  if (!check(pass != NULL, "begin generic transformed pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  ok = check(fx_pass->output_buffers == NULL, "generic pass has no output-local buffers") && ok;
  ok = check(!fx_pass->needs_full_damage, "generic pass does not request output damage") && ok;
  ok = check(fx_pass->buffer != shared_blend, "generic pass does not borrow the output blend buffer") && ok;
  ok = check(
           fx_pass->output_buffer->blend_buffer == fx_pass->buffer, "generic pass keeps its blend buffer on the target"
       )
      && ok;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.6f), "submit generic transformed pass") && ok;

out:
  wlr_color_transform_unref(transform);
  if (target_a != NULL) {
    wlr_buffer_drop(target_a);
  }
  if (target_b != NULL) {
    wlr_buffer_drop(target_b);
  }
  return ok;
}

// The table is sampled exactly at its steps, and grey inputs between them stay grey.
static bool test_lut_3d_math(void) {
  enum { DIM = 3 };
  uint16_t lut[DIM * DIM * DIM * 3];
  for (int b = 0; b < DIM; b++) {
    for (int g = 0; g < DIM; g++) {
      for (int r = 0; r < DIM; r++) {
        uint16_t* value = &lut[3 * ((b * DIM + g) * DIM + r)];
        // Channels swapped, and only the grey diagonal bent.
        const bool grey = r == g && g == b;
        value[0] = grey && r == 1 ? 20000 : b * UINT16_MAX / (DIM - 1);
        value[1] = grey && r == 1 ? 20000 : r * UINT16_MAX / (DIM - 1);
        value[2] = grey && r == 1 ? 20000 : g * UINT16_MAX / (DIM - 1);
      }
    }
  }
  struct wlr_color_transform* transform = fx_color_transform_init_lut_3d(DIM, lut);
  if (!check(transform != NULL, "create a 3D table")) {
    return false;
  }
  const struct {
    float in[3], out[3];
  } samples[] = {
      {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},
      {{1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}},
      {{1.0f, 0.5f, 0.0f}, {0.0f, 1.0f, 0.5f}},
      {{0.5f, 0.5f, 0.5f}, {20000.0f / 65535.0f, 20000.0f / 65535.0f, 20000.0f / 65535.0f}},
      {{0.25f, 0.25f, 0.25f}, {10000.0f / 65535.0f, 10000.0f / 65535.0f, 10000.0f / 65535.0f}},
      {{0.75f, 0.0f, 0.0f}, {0.0f, 0.75f, 0.0f}},
      // Out of range inputs clamp to the cube.
      {{2.0f, -1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
  };
  bool ok = true;
  for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
    float out[3];
    wlr_color_transform_eval(transform, out, samples[i].in);
    for (int c = 0; c < 3; c++) {
      if (fabsf(out[c] - samples[i].out[c]) > 0.0005f) {
        fprintf(stderr, "FAIL: sample %zu channel %d: %f, expected %f\n", i, c, out[c], samples[i].out[c]);
        ok = false;
      }
    }
  }
  wlr_color_transform_unref(transform);
  ok = check(fx_color_transform_init_lut_3d(1, lut) == NULL, "a table of one step is refused") && ok;
  ok = check(fx_color_transform_init_lut_3d(FX_COLOR_LUT_3D_MAX_DIM + 1, lut) == NULL, "a table too wide is refused") && ok;
  return ok;
}

static const struct wlr_color_primaries display_p3 = {
    .red = {0.680f, 0.320f},
    .green = {0.265f, 0.690f},
    .blue = {0.150f, 0.060f},
    .white = {0.3127f, 0.3290f},
};

// A wide display gets sRGB red as a mix of its own primaries, and white and grey stay its own.
static bool test_display_primaries_math(void) {
  struct wlr_color_transform* transform = fx_color_transform_init_display_primaries(&display_p3);
  if (transform == NULL) {
    fprintf(stderr, "SKIP: built without lcms2\n");
    return true;
  }
  const struct {
    const char* name;
    float in[3], out[3];
  } samples[] = {
      {"black", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},
      {"grey", {0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}},
      {"white", {1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}},
      // sRGB red in linear P3 is 0.8225, 0.0332, 0.0171.
      {"red", {1.0f, 0.0f, 0.0f}, {0.9150f, 0.2127f, 0.1573f}},
  };
  bool ok = true;
  for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
    float out[3];
    wlr_color_transform_eval(transform, out, samples[i].in);
    for (int c = 0; c < 3; c++) {
      if (fabsf(out[c] - samples[i].out[c]) > 0.004f) {
        fprintf(stderr, "FAIL: %s channel %d: %f, expected %f\n", samples[i].name, c, out[c], samples[i].out[c]);
        ok = false;
      }
    }
  }
  wlr_color_transform_unref(transform);
  char name[8];
  ok = check(
           fx_color_transform_init_display_icc("not a profile", 13, name, sizeof(name)) == NULL,
           "a file that is no profile is refused"
       )
      && ok;
  return ok;
}

static bool submit_translucent_frame(struct wlr_render_pass* pass) {
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TEST_WIDTH, .height = TEST_HEIGHT},
          .color = {.r = 0.9f, .g = 0.3f, .b = 0.1f, .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TEST_WIDTH / 2, .height = TEST_HEIGHT},
          .color = {.r = 0.1f, .g = 0.2f, .b = 0.4f, .a = 0.5f},
      }
  );
  return wlr_render_pass_submit(pass);
}

// With a display profile the content blends as without one, the display shows it corrected, and a capture reads it
// uncorrected.
static bool test_display_profile(struct fixture* fixture) {
  bool ok = true;
  struct wlr_buffer* plain = create_output_buffer(fixture, DRM_FORMAT_XRGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* shown = create_output_buffer(fixture, DRM_FORMAT_XRGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_color_transform* table = fx_color_transform_init_display_primaries(&display_p3);
  // A calibration that lowers blue follows the table.
  const uint16_t ramp[2] = {0, UINT16_MAX}, low[2] = {0, UINT16_MAX * 4 / 5};
  struct wlr_color_transform* curves = wlr_color_transform_init_lut_3x1d(2, ramp, ramp, low);
  struct wlr_color_transform *transform = NULL, *unsupported = NULL;
  if (table == NULL) {
    fprintf(stderr, "SKIP: built without lcms2\n");
    goto out;
  }
  struct wlr_color_transform* parts[] = {table, curves};
  if (!check(plain != NULL && shown != NULL, "allocate profile targets")
      || !check(curves != NULL && color_transform_compose(&transform, parts, 2), "compose a display profile")) {
    ok = false;
    goto out;
  }

  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, plain, NULL);
  ok = check(pass != NULL && submit_translucent_frame(pass), "render without a profile") && ok;
  const struct wlr_buffer_pass_options options = {.color_transform = transform};
  pass = fx_renderer_begin_output_buffer_pass(fixture->output, shown, &options);
  if (!check(pass != NULL, "begin a pass with a profile")) {
    ok = false;
    goto out;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  ok = check(!fx_pass->has_color_transform, "a profile keeps encoded blending") && ok;
  ok = check(fx_pass->buffer->drm_format == DRM_FORMAT_XRGB8888, "a profile blends in the output's format") && ok;
  ok = check(fx_pass->needs_full_damage, "the first pass with a profile draws everything") && ok;
  fx_render_pass_capture_untransformed(pass);
  ok = check(submit_translucent_frame(pass), "render with a profile") && ok;

  for (int side = 0; side < 2 && ok; side++) {
    const int x = side == 0 ? TEST_WIDTH / 4 : TEST_WIDTH * 3 / 4;
    uint8_t before[4], display[4], capture[4];
    ok = fixture_read_display_pixel(fixture, plain, x, 2, before)
        && fixture_read_display_pixel(fixture, shown, x, 2, display)
        && fixture_read_pixel(fixture, shown, x, 2, capture);
    if (!ok) {
      break;
    }
    // Bytes are B G R A.
    const float in[3] = {before[2] / 255.0f, before[1] / 255.0f, before[0] / 255.0f};
    float out[3];
    wlr_color_transform_eval(transform, out, in);
    const uint8_t expected[4] = {to_u8(out[2]), to_u8(out[1]), to_u8(out[0]), display[3]};
    before[3] = capture[3];
    ok = check(codes_close(display, expected, 1), "the display gets the corrected color") && ok;
    ok = check(codes_close(capture, before, 0), "a capture reads the uncorrected color") && ok;
  }

  // Back to no profile and on again: nothing drawn with the other way stays valid.
  pass = fx_renderer_begin_output_buffer_pass(fixture->output, plain, NULL);
  ok = check(pass != NULL && submit_translucent_frame(pass), "render without the profile again") && ok;
  pass = fx_renderer_begin_output_buffer_pass(fixture->output, shown, &options);
  ok = check(pass != NULL && fx_get_render_pass(pass)->needs_full_damage, "a profile set again draws everything") && ok;
  ok = check(pass != NULL && submit_translucent_frame(pass), "render with the profile again") && ok;

  // A transform the renderer cannot do, here a second set of curves: the display gets the plain frame, not none.
  struct wlr_color_transform* too_much[] = {transform, curves};
  if (!check(color_transform_compose(&unsupported, too_much, 2), "compose two sets of curves")) {
    ok = false;
    goto out;
  }
  const struct wlr_buffer_pass_options unsupported_options = {.color_transform = unsupported};
  pass = fx_renderer_begin_output_buffer_pass(fixture->output, shown, &unsupported_options);
  ok = check(pass != NULL && submit_translucent_frame(pass), "render with a profile that cannot be drawn") && ok;
  uint8_t before[4], display[4];
  ok = ok
      && fixture_read_display_pixel(fixture, plain, TEST_WIDTH / 4, 2, before)
      && fixture_read_display_pixel(fixture, shown, TEST_WIDTH / 4, 2, display)
      && check(codes_close(display, before, 0), "the display gets the uncorrected color");
  pass = fx_renderer_begin_output_buffer_pass(fixture->output, shown, &options);
  ok = check(pass != NULL && fx_get_render_pass(pass)->needs_full_damage, "a profile after it draws everything") && ok;
  ok = check(pass != NULL && submit_translucent_frame(pass), "render with the profile after it") && ok;

out:
  wlr_color_transform_unref(unsupported);
  wlr_color_transform_unref(transform);
  wlr_color_transform_unref(curves);
  wlr_color_transform_unref(table);
  if (plain != NULL) {
    wlr_buffer_drop(plain);
  }
  if (shown != NULL) {
    wlr_buffer_drop(shown);
  }
  return ok;
}

static bool test_output_lut_cache(struct fixture* fixture) {
  bool ok = true;
  const uint16_t ramp_a[2] = {0, UINT16_MAX};
  const uint16_t ramp_b[2] = {UINT16_MAX / 4, UINT16_MAX * 3 / 4};
  struct wlr_color_transform* transform_a = wlr_color_transform_init_lut_3x1d(2, ramp_a, ramp_a, ramp_a);
  struct wlr_color_transform* transform_b = wlr_color_transform_init_lut_3x1d(2, ramp_b, ramp_b, ramp_b);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(transform_a != NULL && transform_b != NULL, "create cached LUT transforms")
      || !check(target != NULL, "allocate LUT target")) {
    ok = false;
    goto out;
  }

  const struct wlr_buffer_pass_options options_a = {
      .color_transform = transform_a,
  };
  const struct wlr_buffer_pass_options options_b = {
      .color_transform = transform_b,
  };
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, &options_a);
  if (!check(pass != NULL, "begin LUT A pass")) {
    ok = false;
    goto out;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  GLuint texture_a = fx_pass->output_lut;
  ok = check(texture_a != 0, "LUT A uploads a texture") && ok;
  ok = check(fx_pass->color_transform == transform_a, "LUT A pass retains its transform") && ok;
  ok = check(transform_a->ref_count == 2, "LUT A transform is referenced for the pass lifetime") && ok;
  ok = check(output_lut_count(fixture) == 1, "renderer caches one LUT after LUT A begin") && ok;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.2f), "submit LUT A pass") && ok;
  ok = check(transform_a->ref_count == 1, "LUT A pass releases its transform reference") && ok;

  pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, &options_b);
  if (!check(pass != NULL, "begin LUT B pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  GLuint texture_b = fx_pass->output_lut;
  ok = check(texture_b != 0, "LUT B uploads a texture") && ok;
  ok = check(texture_b != texture_a, "LUT A and LUT B keep distinct live texture names") && ok;
  ok = check(fx_pass->color_transform == transform_b, "LUT B pass retains its transform") && ok;
  ok = check(transform_b->ref_count == 2, "LUT B transform is referenced for the pass lifetime") && ok;
  ok = check(output_lut_count(fixture) == 2, "renderer caches both LUT textures") && ok;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.4f), "submit LUT B pass") && ok;
  ok = check(transform_b->ref_count == 1, "LUT B pass releases its transform reference") && ok;

  pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, &options_a);
  if (!check(pass != NULL, "begin second LUT A pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  ok = check(fx_pass->output_lut == texture_a, "A/B/A returns to the original LUT A texture") && ok;
  ok = check(fx_pass->output_lut != texture_b, "A/B/A does not reuse LUT B for LUT A") && ok;
  ok = check(output_lut_count(fixture) == 2, "LUT A reuse does not allocate another cache entry") && ok;
  ok = check(transform_a->ref_count == 2, "reused LUT A transform is referenced for the pass lifetime") && ok;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.6f), "submit reused LUT A pass") && ok;
  ok = check(transform_a->ref_count == 1, "reused LUT A pass releases its transform reference") && ok;

  wlr_color_transform_unref(transform_a);
  transform_a = NULL;
  ok = check(output_lut_count(fixture) == 1, "destroying LUT A removes only its cache entry") && ok;
  wlr_color_transform_unref(transform_b);
  transform_b = NULL;
  ok = check(output_lut_count(fixture) == 0, "destroying LUT B empties the renderer LUT cache") && ok;

out:
  wlr_color_transform_unref(transform_a);
  wlr_color_transform_unref(transform_b);
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  return ok;
}

static bool test_shared_sdr_capture(struct fixture* fixture) {
  bool ok = true;
  struct wlr_buffer* target_a = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* target_b = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
  if (!check(target_a != NULL && target_b != NULL, "allocate SDR capture targets")
      || !check(transform != NULL, "create SDR capture transform")) {
    ok = false;
    goto out;
  }

  const struct wlr_buffer_pass_options options = {
      .color_transform = transform,
  };
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_a, &options);
  if (!check(pass != NULL, "begin first SDR capture pass")) {
    ok = false;
    goto out;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct fx_offscreen_buffers* output_buffers = fx_pass->output_buffers;
  struct fx_framebuffer* target_a_fb = fx_pass->output_buffer;
  ok = check(output_buffers != NULL, "first capture pass has output-local buffers") && ok;
  fx_pass->output_buffer->capture_sdr = true;
  bool submitted = submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.2f);
  ok = check(submitted, "submit first SDR capture pass") && ok;
  if (!submitted || output_buffers == NULL) {
    goto out;
  }

  struct wlr_texture* capture_texture = wlr_texture_from_buffer(fixture->renderer, target_a);
  ok = check(capture_texture != NULL, "first target exposes an SDR capture texture") && ok;
  if (capture_texture != NULL) {
    wlr_texture_destroy(capture_texture);
  }
  struct fx_framebuffer* shared_capture = output_buffers->sdr_capture_buffer;
  uint64_t first_generation = output_buffers->sdr_capture_generation;
  ok = check(shared_capture != NULL, "first capture allocates the output SDR sidecar") && ok;
  ok = check(
           first_generation != 0 && first_generation == output_buffers->blend_generation,
           "first capture records the current blend generation"
       )
      && ok;
  ok = check(target_a_fb->sdr_capture_buffer == NULL, "first target does not own a private capture sidecar") && ok;
  if (shared_capture != NULL) {
    ok = check(
             shared_capture->drm_format == target_a_fb->drm_format, "shared capture sidecar preserves the output format"
         )
        && ok;
  }

  pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_b, &options);
  if (!check(pass != NULL, "begin second SDR capture pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  struct fx_framebuffer* target_b_fb = fx_pass->output_buffer;
  ok = check(fx_pass->output_buffers == output_buffers, "second capture target reuses the output buffer set") && ok;
  fx_pass->output_buffer->capture_sdr = true;
  submitted = submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.6f);
  ok = check(submitted, "submit second SDR capture pass") && ok;
  if (!submitted) {
    goto out;
  }
  ok = check(
           output_buffers->blend_generation != first_generation, "second rendered target advances the blend generation"
       )
      && ok;
  ok = check(
           output_buffers->sdr_capture_generation == first_generation,
           "old SDR sidecar remains tagged with its previous generation"
       )
      && ok;

  const uint32_t read_format = wlr_renderer_buffer_read_format(fixture->renderer, target_b);
  ok = check(read_format != DRM_FORMAT_INVALID, "current target has a capture format") && ok;
  ok = check(
           wlr_renderer_buffer_read_format(fixture->renderer, target_a) == read_format,
           "target with an older frame has the same capture format"
       )
      && ok;

  capture_texture = wlr_texture_from_buffer(fixture->renderer, target_b);
  ok = check(capture_texture != NULL, "second target refreshes the SDR capture texture") && ok;
  if (capture_texture != NULL) {
    wlr_texture_destroy(capture_texture);
  }
  ok =
      check(output_buffers->sdr_capture_buffer == shared_capture, "second target reuses the shared SDR capture sidecar")
      && ok;
  ok = check(
           output_buffers->sdr_capture_generation == output_buffers->blend_generation,
           "refreshed sidecar records the new blend generation"
       )
      && ok;
  ok = check(target_b_fb->sdr_capture_buffer == NULL, "second target does not own a private capture sidecar") && ok;

out:
  wlr_color_transform_unref(transform);
  if (target_a != NULL) {
    wlr_buffer_drop(target_a);
  }
  if (target_b != NULL) {
    wlr_buffer_drop(target_b);
  }
  return ok;
}

static bool test_shared_output_transform_transition(struct fixture* fixture) {
  bool ok = true;
  struct wlr_buffer* target_a = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* target_b = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
  if (!check(target_a != NULL && target_b != NULL, "allocate transform-transition targets")
      || !check(transform != NULL, "create transform-transition output transform")) {
    ok = false;
    goto out;
  }

  const struct wlr_buffer_pass_options transformed_options = {
      .color_transform = transform,
  };
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_a, &transformed_options);
  if (!check(pass != NULL, "begin initial transformed output pass")) {
    ok = false;
    goto out;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct fx_offscreen_buffers* output_buffers = fx_pass->output_buffers;
  ok = check(output_buffers != NULL, "initial transformed pass has output-local buffers") && ok;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.2f), "submit initial transformed output pass") && ok;
  if (output_buffers == NULL) {
    goto out;
  }
  ok = check(output_buffers->blend_valid, "initial transformed pass validates the shared blend") && ok;

  pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_b, NULL);
  if (!check(pass != NULL, "begin intervening untransformed output pass")) {
    ok = false;
    goto out;
  }
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.6f), "submit intervening untransformed output pass")
      && ok;
  ok = check(!output_buffers->blend_valid, "untransformed output pass invalidates the shared blend") && ok;

  pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_a, &transformed_options);
  if (!check(pass != NULL, "begin transformed output pass after SDR")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  ok = check(fx_pass->output_buffers == output_buffers, "transformed output pass returns to the same output buffers")
      && ok;
  ok = check(fx_pass->needs_full_damage, "first transformed pass after SDR requests full damage") && ok;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.4f), "submit transformed output pass after SDR") && ok;

out:
  wlr_color_transform_unref(transform);
  if (target_a != NULL) {
    wlr_buffer_drop(target_a);
  }
  if (target_b != NULL) {
    wlr_buffer_drop(target_b);
  }
  return ok;
}

static bool test_shared_sdr_capture_lock(struct fixture* fixture) {
  bool ok = true;
  struct wlr_buffer* target_a = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* target_b = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
  struct wlr_texture* held_capture = NULL;
  struct wlr_texture* blocked_capture = NULL;
  struct wlr_texture* refreshed_capture = NULL;
  if (!check(target_a != NULL && target_b != NULL, "allocate capture-lock targets")
      || !check(transform != NULL, "create capture-lock output transform")) {
    ok = false;
    goto out;
  }

  const struct wlr_buffer_pass_options options = {
      .color_transform = transform,
  };
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_a, &options);
  if (!check(pass != NULL, "begin first capture-lock pass")) {
    ok = false;
    goto out;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct fx_offscreen_buffers* output_buffers = fx_pass->output_buffers;
  fx_pass->output_buffer->capture_sdr = true;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.2f), "submit first capture-lock pass") && ok;
  if (output_buffers == NULL) {
    ok = check(false, "capture-lock pass has output-local buffers") && ok;
    goto out;
  }

  held_capture = wlr_texture_from_buffer(fixture->renderer, target_a);
  ok = check(held_capture != NULL, "create held SDR capture texture") && ok;
  struct fx_framebuffer* shared_capture = output_buffers->sdr_capture_buffer;
  if (held_capture == NULL || shared_capture == NULL) {
    ok = check(false, "held texture has a shared capture sidecar") && ok;
    goto out;
  }
  ok = check(shared_capture->buffer->n_locks > 0, "held capture texture locks the shared sidecar") && ok;

  pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_b, &options);
  if (!check(pass != NULL, "begin second capture-lock pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  fx_pass->output_buffer->capture_sdr = true;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.6f), "submit second capture-lock pass") && ok;

  blocked_capture = wlr_texture_from_buffer(fixture->renderer, target_b);
  ok = check(blocked_capture == NULL, "locked SDR sidecar is not overwritten for a newer generation") && ok;
  if (blocked_capture != NULL) {
    wlr_texture_destroy(blocked_capture);
    blocked_capture = NULL;
  }
  wlr_texture_destroy(held_capture);
  held_capture = NULL;

  refreshed_capture = wlr_texture_from_buffer(fixture->renderer, target_b);
  ok = check(refreshed_capture != NULL, "SDR capture refreshes after the prior consumer unlocks") && ok;
  ok = check(output_buffers->sdr_capture_buffer == shared_capture, "capture refresh reuses the unlocked shared sidecar")
      && ok;

out:
  if (refreshed_capture != NULL) {
    wlr_texture_destroy(refreshed_capture);
  }
  if (blocked_capture != NULL) {
    wlr_texture_destroy(blocked_capture);
  }
  if (held_capture != NULL) {
    wlr_texture_destroy(held_capture);
  }
  wlr_color_transform_unref(transform);
  if (target_a != NULL) {
    wlr_buffer_drop(target_a);
  }
  if (target_b != NULL) {
    wlr_buffer_drop(target_b);
  }
  return ok;
}

static bool test_shared_sdr_capture_storage_change(struct fixture* fixture) {
  bool ok = true;
  uint32_t alternate_format = select_10bit_format(fixture);
  struct wlr_buffer* target_a = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* target_b = alternate_format == DRM_FORMAT_INVALID
      ? NULL
      : create_output_buffer(fixture, alternate_format, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* target_resized = alternate_format == DRM_FORMAT_INVALID
      ? NULL
      : create_output_buffer(fixture, alternate_format, TEST_WIDTH + 1, TEST_HEIGHT + 1);
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
  struct wlr_texture* capture_texture = NULL;
  if (!check(alternate_format != DRM_FORMAT_INVALID, "find alternate capture format")
      || !check(target_a != NULL && target_b != NULL && target_resized != NULL, "allocate capture-storage targets")
      || !check(transform != NULL, "create capture-storage output transform")) {
    ok = false;
    goto out;
  }

  const struct wlr_buffer_pass_options options = {
      .color_transform = transform,
  };
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_a, &options);
  if (!check(pass != NULL, "begin initial capture-storage pass")) {
    ok = false;
    goto out;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct fx_offscreen_buffers* output_buffers = fx_pass->output_buffers;
  fx_pass->output_buffer->capture_sdr = true;
  ok = check(submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 0.2f), "submit initial capture-storage pass") && ok;
  if (output_buffers == NULL) {
    ok = check(false, "capture-storage pass has output-local buffers") && ok;
    goto out;
  }
  capture_texture = wlr_texture_from_buffer(fixture->renderer, target_a);
  ok = check(capture_texture != NULL, "create initial capture-storage texture") && ok;
  if (capture_texture == NULL) {
    goto out;
  }
  wlr_texture_destroy(capture_texture);
  capture_texture = NULL;
  uint64_t unchanged_generation = output_buffers->blend_generation;

  pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_b, &options);
  if (!check(pass != NULL, "begin alternate-format output pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  fx_pass->output_buffer->capture_sdr = true;
  ok = check(wlr_render_pass_submit(pass), "submit unchanged alternate-format output pass") && ok;
  ok = check(output_buffers->blend_generation == unchanged_generation, "unchanged frame preserves the blend generation")
      && ok;

  capture_texture = wlr_texture_from_buffer(fixture->renderer, target_b);
  ok = check(capture_texture != NULL, "create alternate-format capture texture") && ok;
  if (capture_texture != NULL) {
    struct fx_framebuffer* capture_buffer = output_buffers->sdr_capture_buffer;
    ok = check(
             capture_buffer != NULL && capture_buffer->drm_format == alternate_format,
             "generation fast path validates the capture format"
         )
        && ok;
    ok = check(
             capture_buffer != NULL
                 && capture_buffer->buffer->width == TEST_WIDTH
                 && capture_buffer->buffer->height == TEST_HEIGHT,
             "generation fast path validates the capture dimensions"
         )
        && ok;
    wlr_texture_destroy(capture_texture);
    capture_texture = NULL;
  }

  pass = fx_renderer_begin_output_buffer_pass(fixture->output, target_resized, &options);
  if (!check(pass != NULL, "begin resized capture-storage pass")) {
    ok = false;
    goto out;
  }
  fx_pass = fx_get_render_pass(pass);
  ok = check(fx_pass->needs_full_damage, "resizing shared blend requests full damage") && ok;
  fx_pass->output_buffer->capture_sdr = true;
  ok = check(submit_solid_frame(pass, TEST_WIDTH + 1, TEST_HEIGHT + 1, 0.4f), "submit resized capture-storage pass")
      && ok;
  capture_texture = wlr_texture_from_buffer(fixture->renderer, target_resized);
  ok = check(capture_texture != NULL, "create resized capture texture") && ok;
  if (capture_texture != NULL) {
    struct fx_framebuffer* capture_buffer = output_buffers->sdr_capture_buffer;
    ok = check(
             capture_buffer != NULL
                 && capture_buffer->drm_format == alternate_format
                 && capture_buffer->buffer->width == TEST_WIDTH + 1
                 && capture_buffer->buffer->height == TEST_HEIGHT + 1,
             "resized capture sidecar matches target storage"
         )
        && ok;
  }

out:
  if (capture_texture != NULL) {
    wlr_texture_destroy(capture_texture);
  }
  wlr_color_transform_unref(transform);
  if (target_a != NULL) {
    wlr_buffer_drop(target_a);
  }
  if (target_b != NULL) {
    wlr_buffer_drop(target_b);
  }
  if (target_resized != NULL) {
    wlr_buffer_drop(target_resized);
  }
  return ok;
}

// Capture publishes the texture's preferred read format as its only SHM format.
// Every 8-bit target and packed 10-bit target must publish an 8-bit format in
// the BGRA byte order when the driver can read it. The published format must
// also read back in its own byte order.
static bool test_capture_read_format(struct fixture* fixture) {
  const uint32_t targets[] = {
      DRM_FORMAT_XRGB8888,    DRM_FORMAT_ARGB8888,    DRM_FORMAT_XBGR8888,    DRM_FORMAT_ABGR8888,
      DRM_FORMAT_XRGB2101010, DRM_FORMAT_ARGB2101010, DRM_FORMAT_XBGR2101010, DRM_FORMAT_ABGR2101010,
  };
  bool bgra = fx_get_renderer(fixture->renderer)->exts.EXT_read_format_bgra;
  bool ok = true;
  bool tested_10bit = false;
  for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
    char message[128];
    struct wlr_buffer* target = create_output_buffer(fixture, targets[i], TEST_WIDTH, TEST_HEIGHT);
    if (target == NULL) {
      snprintf(message, sizeof(message), "allocate 0x%08X target", targets[i]);
      ok = check(targets[i] != DRM_FORMAT_XRGB8888, message) && ok;
      continue;
    }
    if (targets[i] == DRM_FORMAT_XRGB2101010
        || targets[i] == DRM_FORMAT_ARGB2101010
        || targets[i] == DRM_FORMAT_XBGR2101010
        || targets[i] == DRM_FORMAT_ABGR2101010) {
      tested_10bit = true;
    }

    struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
    struct wlr_texture* texture = NULL;
    if (pass == NULL
        || !submit_solid_frame(pass, TEST_WIDTH, TEST_HEIGHT, 1.0f)
        || (texture = wlr_texture_from_buffer(fixture->renderer, target)) == NULL) {
      snprintf(message, sizeof(message), "render and wrap 0x%08X target", targets[i]);
      ok = check(false, message) && ok;
      wlr_buffer_drop(target);
      continue;
    }

    bool alpha = targets[i] == DRM_FORMAT_ARGB8888
        || targets[i] == DRM_FORMAT_ABGR8888
        || targets[i] == DRM_FORMAT_ARGB2101010
        || targets[i] == DRM_FORMAT_ABGR2101010;
    uint32_t expected = bgra ? (alpha ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888)
                             : (alpha ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888);
    uint32_t published = wlr_texture_preferred_read_format(texture);
    snprintf(
        message, sizeof(message), "0x%08X target publishes 0x%08X, expected 0x%08X", targets[i], published, expected
    );
    ok = check(published == expected, message) && ok;

    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
    bool read = wlr_texture_read_pixels(
        texture,
        &(struct wlr_texture_read_pixels_options){
            .data = pixels,
            .format = expected,
            .stride = TEST_WIDTH * 4,
        }
    );
    const uint8_t bgra_red[4] = {128, 64, 255, 255};
    const uint8_t rgba_red[4] = {255, 64, 128, 255};
    bool bgra_order = expected == DRM_FORMAT_XRGB8888 || expected == DRM_FORMAT_ARGB8888;
    uint8_t actual[4] = {pixels[0], pixels[1], pixels[2], 255};
    snprintf(message, sizeof(message), "0x%08X target reads back as 0x%08X in its byte order", targets[i], expected);
    ok = check(read && codes_close(actual, bgra_order ? bgra_red : rgba_red, 1), message) && ok;

    wlr_texture_destroy(texture);
    wlr_buffer_drop(target);
  }
  ok = check(tested_10bit, "allocate packed 10-bit capture target") && ok;
  return ok;
}

// Populates the output's optimized-blur cache with a solid backdrop by running
// an optimized-blur pass into an 8-bit SDR target. The cache buffers are
// output-local, so they survive into a later pass on the same output. Returns
// the DRM format the cache buffers were allocated with, or DRM_FORMAT_INVALID.
static uint32_t prime_optimized_blur_cache(struct fixture* fixture, float backdrop_red, struct blur_data* blur_data) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_XBGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(target != NULL, "allocate SDR8 optimized-blur target")) {
    return DRM_FORMAT_INVALID;
  }

  // Create the stale 8-bit format we want cached.
  struct wlr_render_pass* pass =
      wlr_renderer_begin_buffer_pass(fixture->renderer, target, &(struct wlr_buffer_pass_options){0});
  if (!check(pass != NULL, "begin optimized-blur producer pass")) {
    wlr_buffer_drop(target);
    return DRM_FORMAT_INVALID;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);

  struct wlr_box box = {.width = TEST_WIDTH, .height = TEST_HEIGHT};
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = box,
          .color = {.r = backdrop_red, .g = 0.25f, .b = 0.5f, .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );

  pixman_region32_t region;
  pixman_region32_init_rect(&region, 0, 0, TEST_WIDTH, TEST_HEIGHT);

  uint32_t cache_format = DRM_FORMAT_INVALID;
  bool ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "init producer offscreen buffers");
  if (ok) {
    struct fx_render_blur_pass_options blur_options = {
        .tex_options =
            {
                .base =
                    {
                        .dst_box = box,
                        .clip = &region,
                        .transform = WL_OUTPUT_TRANSFORM_NORMAL,
                        .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                        .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                    },
                .clip_box = &box,
            },
        .blur_data = blur_data,
        .blur_strength = 1.0f,
    };
    ok = check(fx_render_pass_add_optimized_blur(fx_pass, &blur_options), "populate optimized-blur cache");
    if (ok) {
      struct fx_offscreen_buffers* fbos = fx_pass->fx_offscreen_buffers;
      ok = check(fbos != NULL && fbos->optimized_no_blur_buffer != NULL, "optimized-blur cache exists");
      if (ok) {
        cache_format = fbos->optimized_no_blur_buffer->drm_format;
      }
    }
  }
  pixman_region32_fini(&region);
  ok = wlr_render_pass_submit(pass) && ok;
  wlr_buffer_drop(target);
  return ok ? cache_format : DRM_FORMAT_INVALID;
}

// Renders one output frame of a 16/255 grey backdrop under a full-output blur
// that requests the optimized cache. With `render_cache` the frame first
// renders the optimized blur, as an optimized-blur node does. A zero `tf`
// renders without a color transform. `stale` reports whether the cache was
// stale for this pass before that.
static bool render_cached_blur_frame(
    struct fixture* fixture, struct wlr_buffer* target, enum wlr_color_transfer_function tf, bool render_cache,
    bool* stale
) {
  const bool pq = tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
  struct wlr_color_transform* transform = NULL;
  if (tf != 0) {
    transform = create_output_transform(
        pq ? WLR_COLOR_NAMED_PRIMARIES_BT2020 : WLR_COLOR_NAMED_PRIMARIES_SRGB, tf, pq ? 203.0f / 10000.0f : 1.0f
    );
    if (transform == NULL) {
      return false;
    }
  }
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(
      fixture->output, target, &(struct wlr_buffer_pass_options){.color_transform = transform}
  );
  wlr_color_transform_unref(transform);
  if (pass == NULL) {
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct wlr_box box = {.width = target->width, .height = target->height};
  const float grey = 16.0f / 255.0f;
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = box,
          .color = {.r = grey, .g = grey, .b = grey, .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  bool ok = fx_render_pass_init_offscreen_buffers(pass, fixture->output);
  *stale = ok && fx_render_pass_optimized_blur_stale(fx_pass);
  struct blur_data blur_data = {
      .num_passes = 1,
      .radius = 1.0f,
      .brightness = 1.0f,
      .contrast = 1.0f,
      .saturation = 1.0f,
  };
  pixman_region32_t region;
  pixman_region32_init_rect(&region, 0, 0, target->width, target->height);
  const float opacity = 1.0f;
  struct fx_render_blur_pass_options blur_options = {
      .tex_options =
          {
              .base =
                  {
                      .dst_box = box,
                      .clip = &region,
                      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
                      .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                      .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                      .alpha = &opacity,
                  },
              .clip_box = &box,
          },
      .blur_data = &blur_data,
      .blur_strength = 1.0f,
  };
  if (ok && render_cache) {
    ok = fx_render_pass_add_optimized_blur(fx_pass, &blur_options);
  }
  if (ok) {
    blur_options.use_optimized_blur = true;
    fx_render_pass_add_blur(fx_pass, &blur_options);
  }
  pixman_region32_fini(&region);
  return wlr_render_pass_submit(pass) && ok;
}

static bool check_sdr_transfer_pixels(
    struct fixture* fixture, struct wlr_buffer* target, enum wlr_color_transfer_function policy,
    enum wlr_color_transfer_function source_tf, enum wlr_color_transfer_function output_tf, const char* label
) {
  const float encoded = 16.0f / 255.0f;
  const float inherited = policy == WLR_COLOR_TRANSFER_FUNCTION_SRGB ? srgb_to_linear(encoded) : powf(encoded, 2.2f);
  const float source = source_tf == WLR_COLOR_TRANSFER_FUNCTION_SRGB ? srgb_to_linear(encoded)
      : source_tf == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22             ? powf(encoded, 2.2f)
                                                                     : inherited;
  uint8_t captured[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  bool ok = check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, captured), label);
  for (size_t side = 0; side < 2; side++) {
    const int x = side == 0 ? TEST_WIDTH / 4 : TEST_WIDTH * 3 / 4, y = TEST_HEIGHT / 2;
    const float linear = side == 0 ? source : inherited;
    const int display_expected = output_tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ
        ? to_u8(linear_to_pq(linear * 203.0f / 10000.0f))
        : output_tf == WLR_COLOR_TRANSFER_FUNCTION_SRGB ? to_u8(linear_to_srgb(linear))
                                                        : to_u8(powf(linear, 1.0f / 2.2f));
    const int capture_expected =
        policy == WLR_COLOR_TRANSFER_FUNCTION_SRGB ? to_u8(linear_to_srgb(linear)) : to_u8(powf(linear, 1.0f / 2.2f));
    uint8_t shown[4] = {0};
    ok = fixture_read_display_pixel(fixture, target, x, y, shown) && ok;
    const uint8_t capture_value = captured[(y * TEST_WIDTH + x) * 4];
    if (abs((int)shown[2] - display_expected) > 1 || abs((int)capture_value - capture_expected) > 1) {
      fprintf(
          stderr, "%s %s: display %u expected %d, capture %u expected %d\n", label, side == 0 ? "texture" : "rect",
          shown[2], display_expected, capture_value, capture_expected
      );
      ok = false;
    }
  }
  return ok;
}

static void acknowledge_scene_damage(struct wlr_scene_output* output) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_damage(&state, &output->pending_commit_damage);
  wlr_scene_output_acknowledge_damage_for_test(output, &state);
  wlr_output_state_finish(&state);
}

static bool test_sdr_transfer_policy(struct fixture* fixture) {
  bool ok = true;
  const uint8_t grey[4] = {16, 16, 16, 255};
  const struct wlr_render_color color = {.r = 16.0f / 255.0f, .g = 16.0f / 255.0f, .b = 16.0f / 255.0f, .a = 1};
  const enum wlr_color_transfer_function pq = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
  const enum wlr_color_transfer_function gamma22 = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
  const enum wlr_color_transfer_function srgb = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
  const enum wlr_color_transfer_function sources[] = {0, srgb, gamma22};
  struct fixture outputs[2] = {*fixture, *fixture};
  outputs[1].output = wlr_headless_add_output(fixture->backend, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_outputs[2] = {0};
  struct wlr_scene_optimized_blur* optimized[2] = {0};
  struct wlr_buffer* targets[2] = {0};
  uint8_t hdr_pixels[2][2][4] = {0};
  struct wlr_texture* fill = wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, 4, 1, 1, grey);
  if (!check(outputs[1].output != NULL && scene != NULL && fill != NULL, "create SDR transfer fixtures")
      || !check(
          wlr_output_init_render(outputs[1].output, fixture->allocator, fixture->renderer), "initialize second output"
      )) {
    ok = false;
    goto out;
  }
  for (size_t output = 0; output < 2; output++) {
    struct wlr_output_state enable;
    wlr_output_state_init(&enable);
    wlr_output_state_set_enabled(&enable, true);
    wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 60000);
    bool enabled = wlr_output_commit_state(outputs[output].output, &enable);
    wlr_output_state_finish(&enable);
    if (!check(enabled, "enable SDR transfer output")) {
      ok = false;
      goto out;
    }
    scene_outputs[output] = wlr_scene_output_create(scene, outputs[output].output);
    targets[output] = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
    if (!check(scene_outputs[output] != NULL && targets[output] != NULL, "create output-local SDR transfer target")) {
      ok = false;
      goto out;
    }
    wlr_scene_output_set_position(scene_outputs[output], output * TEST_WIDTH, 0);
  }
  const float scene_color[4] = {color.r, color.g, color.b, color.a};
  if (!check(
          wlr_scene_rect_create(&scene->tree, 2 * TEST_WIDTH, TEST_HEIGHT, scene_color) != NULL, "create scene backdrop"
      )) {
    ok = false;
    goto out;
  }
  for (size_t output = 0; output < 2; output++) {
    optimized[output] = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    if (!check(optimized[output] != NULL, "create output-local optimized blur")) {
      ok = false;
      goto out;
    }
    wlr_scene_node_set_position(&optimized[output]->node, output * TEST_WIDTH, 0);
  }
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, 2 * TEST_WIDTH, TEST_HEIGHT);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, scene_color, scene_color);
  if (!check(blur != NULL && border != NULL, "create scene blur and compositor border")) {
    ok = false;
    goto out;
  }
  wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);
  wlr_scene_border_set_geometry(
      border, 2 * TEST_WIDTH, TEST_HEIGHT, 2, 0,
      (struct clipped_region){.area = {2, 2, 2 * TEST_WIDTH - 4, TEST_HEIGHT - 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  ok = check(!wlr_scene_output_set_sdr_transfer_function(scene_outputs[0], pq), "reject unsupported SDR curve") && ok;

  for (size_t round = 0; round < 2; round++) {
    enum wlr_color_transfer_function policies[2] = {round == 0 ? gamma22 : srgb, round == 0 ? srgb : gamma22};
    for (size_t output = 0; output < 2; output++) {
      acknowledge_scene_damage(scene_outputs[output]);
      ok = check(
               wlr_scene_output_set_sdr_transfer_function(
                   scene_outputs[output], fx_output_get_sdr_transfer_function(outputs[output].output)
               ) && pixman_region32_empty(&scene_outputs[output]->pending_commit_damage),
               "setting the same curve adds no scene damage"
           )
          && ok;
    }
    for (size_t output = 0; output < 2; output++) {
      const struct wlr_box dot = {.width = 1, .height = 1};
      wlr_scene_output_damage_box(scene_outputs[output], &dot);
      if (fx_output_get_sdr_transfer_function(outputs[output].output) != policies[output]) {
        if (round != 0) {
          ok = check(!optimized[output]->dirty, "previous scene frame settled its optimized blur cache") && ok;
        }
        ok = check(
                 wlr_scene_output_set_sdr_transfer_function(scene_outputs[output], policies[output]),
                 "set output-local SDR transfer"
             )
            && ok;
        const pixman_box32_t whole = {.x2 = TEST_WIDTH, .y2 = TEST_HEIGHT};
        ok = check(
                 pixman_region32_contains_rectangle(&scene_outputs[output]->pending_commit_damage, &whole)
                     == PIXMAN_REGION_IN,
                 "curve change expands partial damage to the complete output"
             )
            && ok;
        ok = check(optimized[output]->dirty, "curve change marks the output's optimized blur for regeneration") && ok;
      }
      for (size_t source = 0; source < sizeof(sources) / sizeof(sources[0]); source++) {
        for (size_t capture = 0; capture < 2; capture++) {
          char label[160];
          snprintf(
              label, sizeof(label), "round %zu output %zu policy %u source %u capture %zu", round, output,
              policies[output], sources[source], capture
          );
          if (!check(
                  render_sdr_on(&outputs[output], targets[output], fill, &color, sources[source], pq, capture), label
              )) {
            ok = false;
            continue;
          }
          ok =
              check_sdr_transfer_pixels(&outputs[output], targets[output], policies[output], sources[source], pq, label)
              && ok;
        }
      }
      const enum wlr_color_transfer_function hdr_sources[] = {pq, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR};
      for (size_t source = 0; source < sizeof(hdr_sources) / sizeof(hdr_sources[0]); source++) {
        ok = check(
                 render_sdr_on(&outputs[output], targets[output], fill, &color, hdr_sources[source], pq, false),
                 "render explicitly tagged HDR content"
             )
            && ok;
        uint8_t shown[4] = {0};
        ok =
            fixture_read_display_pixel(&outputs[output], targets[output], TEST_WIDTH / 4, TEST_HEIGHT / 2, shown) && ok;
        if (round == 0) {
          memcpy(hdr_pixels[output][source], shown, sizeof(shown));
        } else {
          ok = check(
                   codes_close(shown, hdr_pixels[output][source], 1),
                   "explicit PQ and linear content remain unchanged after switching the SDR curve"
               )
              && ok;
        }
      }
      if (policies[output] == srgb) {
        ok =
            check(
                render_sdr_on(&outputs[output], targets[output], fill, &color, 0, gamma22, false), "render gamma target"
            )
            && ok;
        ok = check_sdr_transfer_pixels(&outputs[output], targets[output], gamma22, 0, gamma22, "non-PQ target") && ok;
        struct fx_offscreen_buffers* buffers = fx_offscreen_buffers_try_get(outputs[output].output);
        if (check(buffers != NULL, "find output scratch storage")) {
          fx_offscreen_buffers_destroy(buffers);
          ok = check(
                   fx_output_get_sdr_transfer_function(outputs[output].output) == srgb,
                   "curve policy survives renderer scratch-storage destruction"
               )
              && ok;
        } else {
          ok = false;
        }
        ok = check(
                 render_sdr_on(&outputs[output], targets[output], fill, &color, 0, pq, false),
                 "recreate PQ scratch storage"
             )
            && ok;
        ok = check_sdr_transfer_pixels(&outputs[output], targets[output], srgb, 0, pq, "recreated PQ storage") && ok;
      }
      ok = check(
               render_sdr_on(&outputs[output], targets[output], fill, &color, 0, srgb, false),
               "render unchanged SDR target"
           )
          && ok;
      ok = check_sdr_transfer_pixels(&outputs[output], targets[output], srgb, 0, srgb, "non-HDR target") && ok;
    }
    bool stale = false;
    for (size_t output = 0; output < 2; output++) {
      ok = check(
               render_cached_blur_frame(&outputs[output], targets[output], pq, true, &stale),
               "render selected blur curve"
           )
          && ok;
      uint8_t shown[4] = {0};
      ok = fixture_read_display_pixel(&outputs[output], targets[output], TEST_WIDTH / 2, TEST_HEIGHT / 2, shown) && ok;
      const float linear = policies[output] == srgb ? srgb_to_linear(16.0f / 255.0f) : powf(16.0f / 255.0f, 2.2f);
      const int expected = to_u8(linear_to_pq(linear * 203.0f / 10000.0f));
      ok = check(abs((int)shown[2] - expected) <= 1, "optimized blur uses its output's selected SDR curve") && ok;

      wlr_scene_output_set_sdr_white_level(scene_outputs[output], 203);
      struct wlr_output_state state;
      wlr_output_state_init(&state);
      wlr_output_state_set_image_description(
          &state,
          &(struct wlr_output_image_description){.primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020, .transfer_function = pq}
      );
      const struct wlr_scene_output_state_options options = {.capture_sdr = true};
      bool built = wlr_scene_output_build_state(scene_outputs[output], &state, &options) && state.buffer != NULL;
      ok = check(built, "build scene after selecting SDR curve") && ok;
      if (built) {
        const int samples[] = {1, TEST_WIDTH / 2, TEST_WIDTH - 1};
        for (size_t sample = 0; sample < sizeof(samples) / sizeof(samples[0]); sample++) {
          ok =
              fixture_read_display_pixel(&outputs[output], state.buffer, samples[sample], TEST_HEIGHT / 2, shown) && ok;
          ok = check(
                   abs((int)shown[2] - expected) <= 1,
                   "border and cached blur redraw with the selected curve outside the original partial damage"
               )
              && ok;
        }
        uint8_t capture[TEST_WIDTH * TEST_HEIGHT * 4];
        ok = check(
                 read_buffer(&outputs[output], state.buffer, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, capture),
                 "read scene SDR capture"
             )
            && ok;
        ok = check(
                 abs((int)capture[((TEST_HEIGHT / 2) * TEST_WIDTH + TEST_WIDTH / 2) * 4] - 16) <= 1,
                 "scene capture retains implicit SDR codes after switching curves"
             )
            && ok;
      }
      wlr_output_state_finish(&state);
    }
  }

out:
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  for (size_t output = 0; output < 2; output++) {
    if (targets[output] != NULL) {
      wlr_buffer_drop(targets[output]);
    }
  }
  if (fill != NULL) {
    wlr_texture_destroy(fill);
  }
  if (outputs[1].output != NULL) {
    wlr_output_destroy(outputs[1].output);
  }
  return ok;
}

// The optimized blur holds linear light decoded with the SDR curve of the pass
// that rendered it. After an output switches from an sRGB transform to PQ,
// both keep FP16 caches, so only the curve tells the old cache apart: a blur
// must not sample it until fx_render_pass_add_optimized_blur, which an
// optimized-blur node calls, renders it again.
static bool test_optimized_blur_sdr_curve(struct fixture* fixture) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(target != NULL, "allocate optimized-blur target")) {
    return false;
  }
  bool stale = false;
  bool ok = check(
      render_cached_blur_frame(fixture, target, WLR_COLOR_TRANSFER_FUNCTION_SRGB, true, &stale),
      "render optimized blur on an sRGB transform"
  );
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok = check(
           fbos != NULL
               && fbos->optimized_no_blur_buffer != NULL
               && fbos->optimized_no_blur_buffer->drm_format == DRM_FORMAT_ABGR16161616F,
           "sRGB transform caches FP16 optimized blur"
       )
      && ok;

  const int gamma22 = to_u8(linear_to_pq(powf(16.0f / 255.0f, 2.2f) * 203.0f / 10000.0f));
  const int piecewise = to_u8(linear_to_pq(srgb_to_linear(16.0f / 255.0f) * 203.0f / 10000.0f));
  const char* frames[] = {"stale cache on PQ", "re-rendered cache on PQ"};
  for (size_t frame = 0; frame < 2 && ok; frame++) {
    ok = check(
        render_cached_blur_frame(fixture, target, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, frame == 1, &stale),
        "render blur on PQ"
    );
    ok = check(stale, "sRGB-curve cache is stale on PQ until rendered again") && ok;
    uint8_t shown[4];
    if (ok && !fixture_read_display_pixel(fixture, target, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown)) {
      ok = false;
    } else if (ok && abs((int)shown[2] - gamma22) > 1) {
      fprintf(
          stderr, "%s: blur shows %u, gamma 2.2 expects %d, the sRGB-curve cache gives %d\n", frames[frame], shown[2],
          gamma22, piecewise
      );
      ok = false;
    }
  }
  ok = check(
           fbos != NULL && fbos->optimized_blur_sdr_tf == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
           "re-rendered cache records the PQ curve"
       )
      && ok;
  wlr_buffer_drop(target);
  return ok;
}

// A 10-bit SDR output without a color transform keeps its optimized blur in
// FP16 too, but holding encoded values. A linear-light pass with the same
// sRGB curve and format must render it again rather than read encoded values
// as linear light.
static bool test_optimized_blur_encoded_cache(struct fixture* fixture) {
  // An opaque 10-bit target, as a 10-bit SDR output scans out.
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_XBGR2101010, TEST_WIDTH, TEST_HEIGHT);
  if (!check(target != NULL, "allocate 10-bit optimized-blur target")) {
    return false;
  }
  bool stale = false;
  bool ok = check(
      render_cached_blur_frame(fixture, target, 0, true, &stale), "render optimized blur without a color transform"
  );
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok = check(fbos != NULL && fbos->optimized_no_blur_buffer != NULL, "encoded optimized-blur cache exists") && ok;
  if (!ok || fbos->optimized_no_blur_buffer->drm_format != DRM_FORMAT_ABGR16161616F) {
    if (ok) {
      // Without half-float linear filtering the cache is 8-bit and its format
      // alone keeps it from a linear-light pass.
      fprintf(stderr, "SKIP: a 10-bit SDR output keeps an 8-bit optimized-blur cache here\n");
    }
    wlr_buffer_drop(target);
    return ok;
  }

  ok = check(
      render_cached_blur_frame(fixture, target, WLR_COLOR_TRANSFER_FUNCTION_SRGB, false, &stale),
      "render blur on an sRGB transform"
  );
  ok = check(stale, "encoded blur cache is stale for a linear-light pass") && ok;
  uint8_t shown[4];
  if (ok && !fixture_read_display_pixel(fixture, target, TEST_WIDTH / 2, TEST_HEIGHT / 2, shown)) {
    ok = false;
  } else if (ok && abs((int)shown[2] - 16) > 1) {
    fprintf(stderr, "blur over an encoded cache shows %u, expected 16\n", shown[2]);
    ok = false;
  }
  wlr_buffer_drop(target);
  return ok;
}

// An optimized blur from a pass of another pixel size, as after a scale change
// at the same logical size, is stale until rendered again at the new size.
static bool test_optimized_blur_size_change(struct fixture* fixture) {
  struct wlr_buffer* full = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* half = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH / 2, TEST_HEIGHT / 2);
  bool ok = check(full != NULL && half != NULL, "allocate optimized-blur targets");
  bool stale = false;
  ok = ok
      && check(
           render_cached_blur_frame(fixture, full, WLR_COLOR_TRANSFER_FUNCTION_SRGB, true, &stale),
           "render optimized blur at full size"
      );
  // `stale` is sampled before this frame renders the cache again.
  ok = ok
      && check(
           render_cached_blur_frame(fixture, half, WLR_COLOR_TRANSFER_FUNCTION_SRGB, true, &stale),
           "render optimized blur at half size"
      );
  ok = ok && check(stale, "full-size blur cache is stale for a half-size pass");
  ok = ok
      && check(
           render_cached_blur_frame(fixture, half, WLR_COLOR_TRANSFER_FUNCTION_SRGB, false, &stale),
           "blur again at half size"
      );
  ok = ok && check(!stale, "re-rendered blur cache fits the half-size pass");
  if (full != NULL) {
    wlr_buffer_drop(full);
  }
  if (half != NULL) {
    wlr_buffer_drop(half);
  }
  return ok;
}

// A failed copy into the optimized blur leaves it stale instead of half
// written and valid, and the next successful render makes it current again.
static bool test_optimized_blur_copy_failure(struct fixture* fixture) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(target != NULL, "allocate optimized-blur target")) {
    return false;
  }
  bool stale = false;
  bool ok = check(
      render_cached_blur_frame(fixture, target, WLR_COLOR_TRANSFER_FUNCTION_SRGB, true, &stale), "render optimized blur"
  );
  fx_renderer_fail_target_copies_for_test(fixture->renderer, true);
  bool rendered = render_cached_blur_frame(fixture, target, WLR_COLOR_TRANSFER_FUNCTION_SRGB, true, &stale);
  fx_renderer_fail_target_copies_for_test(fixture->renderer, false);
  ok = check(!rendered, "optimized blur reports failed copies") && ok;
  ok = check(
           render_cached_blur_frame(fixture, target, WLR_COLOR_TRANSFER_FUNCTION_SRGB, true, &stale),
           "render optimized blur again"
       )
      && ok;
  ok = check(stale, "failed copies leave the blur cache stale") && ok;
  ok = check(
           render_cached_blur_frame(fixture, target, WLR_COLOR_TRANSFER_FUNCTION_SRGB, false, &stale),
           "blur from the re-rendered cache"
       )
      && ok;
  ok = check(!stale, "re-rendered blur cache is current") && ok;
  wlr_buffer_drop(target);
  return ok;
}

// Renders the optimized blur's source: `texture` over the whole output, and a green rect over `green` pixels of its
// top.
static bool render_optimized_source(struct fixture* fixture, struct wlr_texture* texture, int green) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_XBGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_render_pass* pass =
      target != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL) : NULL;
  if (!check(pass != NULL, "begin the backdrop pass")) {
    wlr_buffer_drop(target);
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  struct wlr_box box = {.width = TEST_WIDTH, .height = TEST_HEIGHT};
  struct blur_data blur_data = {
      .num_passes = 1, .radius = 1.0f, .brightness = 1.0f, .contrast = 1.0f, .saturation = 1.0f
  };
  struct fx_render_blur_pass_options blur_options = {
      .tex_options = {.base = {.dst_box = box, .blend_mode = WLR_RENDER_BLEND_MODE_NONE}, .clip_box = &box},
      .blur_data = &blur_data,
      .blur_strength = 1.0f,
  };
  bool ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "init offscreen buffers");
  blur_options.current_buffer = ok ? fx_render_pass_begin_optimized_source(fx_pass) : NULL;
  ok = ok && check(blur_options.current_buffer != NULL, "bind the backdrop");
  if (ok) {
    wlr_render_pass_add_texture(
        pass,
        &(struct wlr_render_texture_options){
            .texture = texture,
            .dst_box = box,
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
        }
    );
    if (green > 0) {
      wlr_render_pass_add_rect(
          pass,
          &(struct wlr_render_rect_options){
              .box = {.width = TEST_WIDTH, .height = green},
              .color = {.g = 1.0f, .a = 1.0f},
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          }
      );
    }
    fx_render_pass_end_optimized_source(fx_pass);
    ok = check(fx_render_pass_add_optimized_blur(fx_pass, &blur_options), "store the backdrop");
  }
  ok = check(wlr_render_pass_submit(pass), "submit the backdrop pass") && ok;
  wlr_buffer_drop(target);
  return ok;
}

// A wallpaper that the backdrop holds pixel for pixel gives its client buffer back and samples the backdrop. When the
// backdrop changes, the wallpaper keeps its own pixels. One that something covers shares nothing.
static bool test_optimized_blur_shared_source(struct fixture* fixture) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct wlr_buffer* client = create_output_buffer(fixture, DRM_FORMAT_XBGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* output = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(client != NULL && output != NULL, "allocate buffers") || !check(fill_red(fixture, client), "fill")) {
    return false;
  }
  struct wlr_texture* wallpaper = wlr_texture_from_buffer(fixture->renderer, client);
  if (!check(wallpaper != NULL, "import the wallpaper")) {
    return false;
  }
  bool ok = render_optimized_source(fixture, wallpaper, 1);
  fx_renderer_share_backdrops(renderer);
  ok = check(client->n_locks == 1, "a covered wallpaper keeps its client buffer") && ok;

  ok = render_optimized_source(fixture, wallpaper, 0) && ok;
  fx_renderer_share_backdrops(renderer);
  ok = check(client->n_locks == 0, "a still wallpaper releases its client buffer") && ok;
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  const uint8_t red[4] = {255, 0, 0, 255};
  const uint8_t green[4] = {0, 255, 0, 255};
  ok = draw_texture(fixture, wallpaper, output, pixels)
      && check(codes_close(pixels, red, 1), "the wallpaper draws its pixels from the backdrop")
      && ok;

  ok = render_optimized_source(fixture, wallpaper, 1) && ok;
  ok = draw_texture(fixture, wallpaper, output, pixels)
      && check(codes_close(pixels, red, 1), "the wallpaper keeps its pixels when the backdrop changes")
      && ok;
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok = check(
           read_buffer(fixture, fbos->optimized_no_blur_buffer->buffer, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, pixels)
               && codes_close(pixels, green, 1),
           "the backdrop holds the change"
       )
      && ok;
  wlr_texture_destroy(wallpaper);
  wlr_buffer_drop(client);
  wlr_buffer_drop(output);
  return ok;
}

// A stale-format optimized-blur cache must not be reused after the output's
// render format changes. The offscreen effect buffers are output-local, so a
// cache primed while the output was 8-bit SDR can survive into a 10-bit pass
// whose effect buffers are FP16.
static bool test_optimized_blur_format_cache(struct fixture* fixture) {
  uint32_t format = select_10bit_format(fixture);
  if (!check(format != DRM_FORMAT_INVALID, "find 10-bit output format")) {
    return false;
  }

  struct blur_data blur_data = {
      .num_passes = 1,
      .radius = 1.0f,
      .brightness = 1.0f,
      .contrast = 1.0f,
      .saturation = 1.0f,
  };

  // Prime the cache with a bright-red backdrop while the output is 8-bit.
  const float stale_red = 0.9f;
  uint32_t cache_format = prime_optimized_blur_cache(fixture, stale_red, &blur_data);
  if (!check(cache_format != DRM_FORMAT_INVALID, "prime optimized-blur cache")) {
    return false;
  }
  if (!check(cache_format == DRM_FORMAT_XBGR8888, "cache primed at 8-bit SDR format")) {
    return false;
  }

  struct fx_offscreen_buffers* primed = fx_offscreen_buffers_try_get(fixture->output);
  if (!check(primed != NULL && primed->output.effects_buffer == NULL, "a cache fill allocates no scratch image")) {
    return false;
  }

  // Now render a consumer blur pass into a 10-bit target with a color
  // transform, so its effect buffers want FP16. The live backdrop is a
  // dark red, different from the cached bright red.
  const float live_red = 0.1f;
  struct wlr_buffer* target = create_output_buffer(fixture, format, TEST_WIDTH, TEST_HEIGHT);
  if (!check(target != NULL, "allocate 10-bit consumer target")) {
    return false;
  }
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
  if (!check(transform != NULL, "create consumer output transform")) {
    wlr_buffer_drop(target);
    return false;
  }

  uint32_t output[TEST_WIDTH * TEST_HEIGHT] = {0};
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(
      fixture->renderer, target,
      &(struct wlr_buffer_pass_options){
          .color_transform = transform,
      }
  );
  bool ok = check(pass != NULL, "begin consumer blur pass");
  if (ok) {
    struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
    struct wlr_box box = {.width = TEST_WIDTH, .height = TEST_HEIGHT};
    pixman_region32_t region;
    pixman_region32_init_rect(&region, 0, 0, TEST_WIDTH, TEST_HEIGHT);

    wlr_render_pass_add_rect(
        pass,
        &(struct wlr_render_rect_options){
            .box = box,
            .color = {.r = live_red, .g = 0.25f, .b = 0.5f, .a = 1.0f},
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
        }
    );

    ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "init consumer offscreen buffers") && ok;
    // The cache from the producer pass should still be present and stale.
    struct fx_offscreen_buffers* fbos = fx_pass->fx_offscreen_buffers;
    ok = check(
             fbos != NULL
                 && fbos->optimized_no_blur_buffer != NULL
                 && fbos->optimized_no_blur_buffer->drm_format == DRM_FORMAT_XBGR8888,
             "consumer sees the stale 8-bit optimized-blur cache"
         )
        && ok;

    const float opacity = 1.0f;
    struct fx_render_blur_pass_options blur_options = {
        .tex_options =
            {
                .base =
                    {
                        .dst_box = box,
                        .clip = &region,
                        .transform = WL_OUTPUT_TRANSFORM_NORMAL,
                        .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                        .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                        .alpha = &opacity,
                    },
                .clip_box = &box,
            },
        // Request the optimized path.
        .use_optimized_blur = true,
        .blur_data = &blur_data,
        .blur_strength = 1.0f,
    };
    fx_render_pass_add_blur(fx_pass, &blur_options);
    pixman_region32_fini(&region);

    ok = check(wlr_render_pass_submit(pass), "submit consumer blur pass") && ok;
  }

  if (ok) {
    ok = check(read_buffer(fixture, target, format, TEST_WIDTH * sizeof(uint32_t), output), "read consumer output");
  }

  wlr_color_transform_unref(transform);
  wlr_buffer_drop(target);
  if (!ok) {
    return false;
  }

  uint32_t pixel = output[(TEST_HEIGHT / 2) * TEST_WIDTH + TEST_WIDTH / 2];
  int actual = pixel & 0x3FF;
  int expected = lroundf(live_red * 1023.0f);
  int stale = lroundf(stale_red * 1023.0f);
  fprintf(stderr, "INFO: red actual=%d expected(live)=%d stale(cache)=%d\n", actual, expected, stale);
  return check(abs(actual - expected) <= 24, "format-mismatched optimized-blur cache is not reused");
}

static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_texture;
static size_t image_target_texture_calls;

static void GL_APIENTRY count_image_target_texture(GLenum target, GLeglImageOES image) {
  image_target_texture_calls++;
  image_target_texture(target, image);
}

static bool sample_framebuffer_pixels(
    struct fixture* fixture, struct fx_framebuffer* source, struct wlr_buffer* target, float left_red, float right_red,
    size_t expected_bindings, const char* binding_label
) {
  struct wlr_texture* texture = fx_texture_from_buffer(fixture->renderer, source->buffer);
  if (!check(texture != NULL, "import framebuffer view")) {
    return false;
  }
  if (image_target_texture_calls != expected_bindings) {
    fprintf(
        stderr, "%s: got %zu image bindings, expected %zu after rendering red %.1f\n", binding_label,
        image_target_texture_calls, expected_bindings, right_red
    );
  }
  bool ok = check(image_target_texture_calls == expected_bindings, binding_label);
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "begin framebuffer view sampling")) {
    wlr_texture_destroy(texture);
    return false;
  }
  wlr_render_pass_add_texture(
      pass,
      &(struct wlr_render_texture_options){
          .texture = texture,
          .dst_box = {.width = TEST_WIDTH, .height = TEST_HEIGHT},
          .filter_mode = WLR_SCALE_FILTER_NEAREST,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  ok = check(wlr_render_pass_submit(pass), "sample framebuffer view") && ok;
  wlr_texture_destroy(texture);

  const float reds[] = {left_red, right_red};
  for (size_t i = 0; i < 2; i++) {
    uint8_t pixel[4] = {0};
    const uint8_t expected[4] = {to_u8(0.5f), to_u8(0.25f), to_u8(reds[i]), 255};
    ok = fixture_read_display_pixel(fixture, target, TEST_WIDTH * (1 + 2 * i) / 4, TEST_HEIGHT / 2, pixel) && ok;
    ok = check(codes_close(pixel, expected, 1), "framebuffer view samples current and preserved pixels") && ok;
  }
  return ok;
}

static bool sample_framebuffer_view(
    struct fixture* fixture, struct fx_framebuffer* source, struct wlr_buffer* target, float red,
    size_t expected_bindings, const char* binding_label
) {
  struct wlr_render_pass* paint = wlr_renderer_begin_buffer_pass(fixture->renderer, source->buffer, NULL);
  if (!check(paint != NULL, "begin framebuffer view update")
      || !check(
          submit_solid_frame(paint, source->buffer->width, source->buffer->height, red), "update framebuffer pixels"
      )) {
    return false;
  }
  return sample_framebuffer_pixels(fixture, source, target, red, red, expected_bindings, binding_label);
}

static bool check_framebuffer_texture_attachment(struct fx_framebuffer* buffer) {
  glBindFramebuffer(GL_FRAMEBUFFER, fx_framebuffer_get_fbo(buffer));
  GLint type = 0, name = 0;
  glGetFramebufferAttachmentParameteriv(
      GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type
  );
  glGetFramebufferAttachmentParameteriv(
      GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name
  );
  const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  return check(type == GL_TEXTURE, "internal framebuffer renders directly into a texture")
      && check(buffer->tex != 0 && (GLuint)name == buffer->tex, "rendering and sampling use the same texture")
      && check(complete, "texture-backed framebuffer is complete");
}

// Check the render-to-sample attachment and partial updates without repeated
// EGLImage imports. Client buffers retain their separate refresh behavior.
static bool test_framebuffer_texture_binding(struct fixture* fixture) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct wlr_egl_context previous;
  if (!check(wlr_egl_make_current(renderer->egl, &previous), "activate framebuffer view context")) {
    return false;
  }
  image_target_texture = renderer->procs.glEGLImageTargetTexture2DOES;
  image_target_texture_calls = 0;
  renderer->procs.glEGLImageTargetTexture2DOES = count_image_target_texture;

  bool ok = true;
  bool failed = false;
  struct fx_framebuffer* owned = NULL;
  struct wlr_buffer* external = NULL;
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  fx_framebuffer_get_or_create_custom(
      renderer, fixture->allocator, TEST_WIDTH, TEST_HEIGHT, DRM_FORMAT_ABGR16161616F, &owned, &failed
  );
  if (!check(target != NULL && !failed && owned != NULL && owned->owned, "create internal framebuffer view")) {
    ok = false;
    goto out;
  }
  ok = check_framebuffer_texture_attachment(owned) && ok;
  ok = sample_framebuffer_view(fixture, owned, target, 0.2f, 1, "first owned import attaches one EGLImage") && ok;
  ok = sample_framebuffer_view(fixture, owned, target, 0.8f, 1, "owned framebuffer update reuses its EGLImage binding")
      && ok;

  ok = check(fx_framebuffer_ensure_stencil(owned), "attach stencil to internal texture framebuffer") && ok;
  ok = check_framebuffer_texture_attachment(owned) && ok;
  struct wlr_render_pass* partial = wlr_renderer_begin_buffer_pass(fixture->renderer, owned->buffer, NULL);
  if (!check(partial != NULL, "begin partial framebuffer update")) {
    ok = false;
    goto out;
  }
  wlr_render_pass_add_rect(
      partial,
      &(struct wlr_render_rect_options){
          .box = {.x = TEST_WIDTH / 2, .width = TEST_WIDTH / 2, .height = TEST_HEIGHT},
          .color = {.r = 0.4f, .g = 0.25f, .b = 0.5f, .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  ok = check(wlr_render_pass_submit(partial), "submit partial framebuffer update") && ok;
  ok = sample_framebuffer_pixels(fixture, owned, target, 0.8f, 0.4f, 1, "partial update reuses its EGLImage binding")
      && ok;
  ok = check_framebuffer_texture_attachment(owned) && ok;

  fx_framebuffer_get_or_create_custom(
      renderer, fixture->allocator, TEST_WIDTH / 2, TEST_HEIGHT, DRM_FORMAT_ABGR8888, &owned, &failed
  );
  if (!check(
          !failed && owned != NULL && owned->buffer->width == TEST_WIDTH / 2, "replace internal framebuffer storage"
      )) {
    ok = false;
    goto out;
  }
  ok = check_framebuffer_texture_attachment(owned) && ok;
  ok = sample_framebuffer_view(fixture, owned, target, 0.4f, 2, "replaced storage attaches a new EGLImage") && ok;
  ok = sample_framebuffer_view(fixture, owned, target, 0.6f, 2, "replacement update reuses its EGLImage binding") && ok;

  external = create_output_buffer(fixture, DRM_FORMAT_ABGR8888, TEST_WIDTH, TEST_HEIGHT);
  struct fx_framebuffer* imported = external != NULL ? fx_framebuffer_get_or_create(renderer, external) : NULL;
  if (!check(imported != NULL && !imported->owned && !imported->external_only, "create external framebuffer view")) {
    ok = false;
    goto out;
  }
  ok = sample_framebuffer_view(fixture, imported, target, 0.3f, 3, "first external import attaches its EGLImage") && ok;
  ok = sample_framebuffer_view(fixture, imported, target, 0.7f, 4, "external update reattaches its EGLImage") && ok;

out:
  renderer->procs.glEGLImageTargetTexture2DOES = image_target_texture;
  image_target_texture = NULL;
  if (external != NULL) {
    wlr_buffer_drop(external);
  }
  if (owned != NULL) {
    wlr_buffer_drop(owned->buffer);
  }
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  wlr_egl_restore_context(&previous);
  return ok;
}

int main(int argc, char* argv[]) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s CASE\n", argv[0]);
    return EXIT_FAILURE;
  }

  if (strcmp(argv[1], "hdr-white-point-math") == 0) {
    return test_hdr_white_point_math() ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (strcmp(argv[1], "lut-3d-math") == 0) {
    return test_lut_3d_math() ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (strcmp(argv[1], "display-primaries-math") == 0) {
    return test_display_primaries_math() ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (strcmp(argv[1], "yuv-opaque") == 0) {
    return test_yuv_opaque() ? EXIT_SUCCESS : EXIT_FAILURE;
  }

  struct fixture fixture;
  if (!fixture_init(&fixture)) {
    return fixture_unavailable(&fixture);
  }

  if (strcmp(argv[1], "shm-slot-busy") == 0) {
    const int result = test_shm_slot_busy(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "yuv-matrices") == 0) {
    const int result = test_yuv_matrices(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "wlroots-renderer-import") == 0) {
    const int result = test_wlroots_renderer_import(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "shm-slot-deferred") == 0) {
    const int result = test_shm_slot_deferred(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "shm-slot-deferred-edges") == 0) {
    const int result = test_shm_slot_deferred_edges(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "shm-slot-deferred-busy") == 0) {
    const int result = test_shm_slot_deferred_busy(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "shm-slot-pool") == 0) {
    const int result = test_shm_slot_pool(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "shm-slot-pixels") == 0) {
    const int result = test_shm_slot_pixels(&fixture);
    fixture_finish(&fixture);
    return result;
  }
  if (strcmp(argv[1], "shm-slot-trim") == 0) {
    const int result = test_shm_slot_trim(&fixture);
    fixture_finish(&fixture);
    return result;
  }

  bool ok;
  fx_get_renderer(fixture.renderer)->submits_lock_imports = true; // the copies of idle imports, on every GPU
  if (strcmp(argv[1], "client-import-trim") == 0) {
    ok = test_client_import_trim(&fixture);
  } else if (strcmp(argv[1], "scanout-released-buffer") == 0) {
    ok = test_scanout_released_buffer(&fixture);
  } else if (strcmp(argv[1], "format-view-late-look") == 0) {
    ok = test_format_view_late_look(&fixture);
  } else if (strcmp(argv[1], "scanout-released-under-video") == 0) {
    ok = test_scanout_released_under_video(&fixture);
  } else if (strcmp(argv[1], "client-import-thread") == 0) {
    ok = test_client_import_thread(&fixture);
  } else if (strcmp(argv[1], "implicit-srgb-target") == 0) {
    ok = test_implicit_srgb_target(&fixture);
  } else if (strcmp(argv[1], "scene-picture-stays") == 0) {
    ok = test_scene_picture_stays(&fixture);
  } else if (strcmp(argv[1], "scene-unset-primaries") == 0) {
    ok = test_scene_unset_primaries(&fixture);
  } else if (strcmp(argv[1], "scene-custom-color") == 0) {
    ok = test_scene_custom_color(&fixture);
  } else if (strcmp(argv[1], "scene-custom-white") == 0) {
    ok = test_scene_custom_white(&fixture);
  } else if (strcmp(argv[1], "scene-custom-bt1886") == 0) {
    ok = test_scene_custom_bt1886(&fixture);
  } else if (strcmp(argv[1], "scene-scrgb-absolute-luminance") == 0) {
    ok = test_scene_scrgb_absolute_luminance(&fixture);
  } else if (strcmp(argv[1], "scene-hdr-sdr-fallback") == 0) {
    ok = test_scene_hdr_sdr_fallback(&fixture);
  } else if (strcmp(argv[1], "hdr-white-point") == 0) {
    ok = test_hdr_white_point(&fixture);
  } else if (strcmp(argv[1], "sdr-white-point-alpha") == 0) {
    ok = test_sdr_white_point_alpha(&fixture);
  } else if (strcmp(argv[1], "sdr-curve-consistency") == 0) {
    ok = test_sdr_curve_consistency(&fixture);
  } else if (strcmp(argv[1], "sdr-transfer-policy") == 0) {
    ok = test_sdr_transfer_policy(&fixture);
  } else if (strcmp(argv[1], "optimized-blur-sdr-curve") == 0) {
    ok = test_optimized_blur_sdr_curve(&fixture);
  } else if (strcmp(argv[1], "optimized-blur-encoded-cache") == 0) {
    ok = test_optimized_blur_encoded_cache(&fixture);
  } else if (strcmp(argv[1], "optimized-blur-size-change") == 0) {
    ok = test_optimized_blur_size_change(&fixture);
  } else if (strcmp(argv[1], "optimized-blur-copy-failure") == 0) {
    ok = test_optimized_blur_copy_failure(&fixture);
  } else if (strcmp(argv[1], "optimized-blur-shared-source") == 0) {
    ok = test_optimized_blur_shared_source(&fixture);
  } else if (strcmp(argv[1], "gamma22-to-srgb") == 0) {
    ok = test_gamma22_to_srgb(&fixture);
  } else if (strcmp(argv[1], "pq-roundtrip") == 0) {
    ok = test_pq_roundtrip(&fixture);
  } else if (strcmp(argv[1], "bt2020-to-srgb") == 0) {
    ok = test_bt2020_to_srgb(&fixture);
  } else if (strcmp(argv[1], "scrgb-negative-channels") == 0) {
    ok = test_scrgb_negative_channels(&fixture);
  } else if (strcmp(argv[1], "fp16-blending") == 0) {
    ok = test_fp16(&fixture, false);
  } else if (strcmp(argv[1], "fp16-blur") == 0) {
    ok = test_fp16(&fixture, true);
  } else if (strcmp(argv[1], "fp16-blur-effects") == 0) {
    ok = test_fp16_blur_effects(&fixture);
  } else if (strcmp(argv[1], "fp16-save-restore") == 0) {
    ok = test_fp16_save_restore(&fixture);
  } else if (strcmp(argv[1], "sdr10-blur-buffer-format") == 0) {
    ok = test_sdr10_blur_buffer_format(&fixture);
  } else if (strcmp(argv[1], "optimized-blur-format-cache") == 0) {
    ok = test_optimized_blur_format_cache(&fixture);
  } else if (strcmp(argv[1], "shared-output-buffers") == 0) {
    ok = test_shared_output_buffers(&fixture);
  } else if (strcmp(argv[1], "display-profile") == 0) {
    ok = test_display_profile(&fixture);
  } else if (strcmp(argv[1], "output-lut-cache") == 0) {
    ok = test_output_lut_cache(&fixture);
  } else if (strcmp(argv[1], "shared-sdr-capture") == 0) {
    ok = test_shared_sdr_capture(&fixture);
  } else if (strcmp(argv[1], "shared-output-transform-transition") == 0) {
    ok = test_shared_output_transform_transition(&fixture);
  } else if (strcmp(argv[1], "shared-sdr-capture-lock") == 0) {
    ok = test_shared_sdr_capture_lock(&fixture);
  } else if (strcmp(argv[1], "shared-sdr-capture-storage-change") == 0) {
    ok = test_shared_sdr_capture_storage_change(&fixture);
  } else if (strcmp(argv[1], "capture-read-format") == 0) {
    ok = test_capture_read_format(&fixture);
  } else if (strcmp(argv[1], "framebuffer-texture-binding") == 0) {
    ok = test_framebuffer_texture_binding(&fixture);
  } else {
    fprintf(stderr, "unknown case: %s\n", argv[1]);
    ok = false;
  }

  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
