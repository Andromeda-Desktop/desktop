// Composites sRGB codes onto a PQ output, for each SDR curve, and writes the frames to standard output for
// tests/sdr_pq_picture.cpp.
#include "sdr_pq_frames.h"

#include "render_fixture.h"

#include <wlr/interfaces/wlr_buffer.h>

#define PIXELS (TEST_WIDTH * TEST_HEIGHT)

struct code_buffer {
  struct wlr_buffer base;
  uint32_t pixels[PIXELS];
};

static void code_buffer_destroy(struct wlr_buffer* base) {
  struct code_buffer* buffer = wl_container_of(base, buffer, base);
  wlr_buffer_finish(base);
  free(buffer);
}

static bool
code_buffer_begin_access(struct wlr_buffer* base, uint32_t flags, void** data, uint32_t* format, size_t* stride) {
  if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) {
    return false;
  }
  struct code_buffer* buffer = wl_container_of(base, buffer, base);
  *data = buffer->pixels;
  *format = DRM_FORMAT_XRGB8888;
  *stride = TEST_WIDTH * 4;
  return true;
}

static void code_buffer_end_access(struct wlr_buffer* base) { (void)base; }

static const struct wlr_buffer_impl code_buffer_impl = {
    .destroy = code_buffer_destroy,
    .begin_data_ptr_access = code_buffer_begin_access,
    .end_data_ptr_access = code_buffer_end_access,
};

// The frame's own 10-bit words, red in the low bits.
static bool read_words(struct fixture* fixture, struct wlr_buffer* buffer, uint32_t words[static PIXELS]) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct wlr_egl_context previous;
  if (!check(wlr_egl_make_current(renderer->egl, &previous), "make the context current")) {
    return false;
  }
  const GLuint fbo = fx_renderer_get_buffer_fbo(fixture->renderer, buffer);
  bool ok = fbo != 0;
  if (ok) {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glReadPixels(0, 0, TEST_WIDTH, TEST_HEIGHT, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV_EXT, words);
    ok = glGetError() == GL_NO_ERROR;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  }
  wlr_egl_restore_context(&previous);
  return check(ok, "read the PQ frame");
}

static bool composite_pq(
    struct fixture* fixture, struct wlr_buffer* source, float sdr_white, enum wlr_color_transfer_function curve,
    uint32_t words[static PIXELS]
) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  struct wlr_scene_buffer* node = scene != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_XBGR2101010);
  struct wlr_swapchain* swapchain =
      format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
  bool ok = check(output != NULL && node != NULL && swapchain != NULL, "create the PQ scene");
  if (ok) {
    wlr_scene_output_set_direct_scanout_enabled(output, false);
    wlr_scene_output_set_sdr_white_level(output, sdr_white);
    ok = check(wlr_scene_output_set_sdr_transfer_function(output, curve), "set the SDR curve")
        && check(wlr_scene_output_get_sdr_transfer_function(output) == curve, "the scene reports the SDR curve");
    wlr_scene_buffer_set_filter_mode(node, WLR_SCALE_FILTER_NEAREST);
  }
  if (ok) {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    const struct wlr_output_image_description description = {
        .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
        .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
    };
    const struct wlr_scene_output_state_options options = {.swapchain = swapchain};
    ok = wlr_output_state_set_image_description(&state, &description)
        && check(wlr_scene_output_build_state(output, &state, &options) && state.buffer != NULL, "render the PQ frame")
        && read_words(fixture, state.buffer, words);
    wlr_output_state_finish(&state);
  }
  if (swapchain != NULL) {
    wlr_swapchain_destroy(swapchain);
  }
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  return ok;
}

_Static_assert(TEST_WIDTH == SDR_PQ_WIDTH && TEST_HEIGHT == SDR_PQ_HEIGHT, "the reader knows the frame size");

static bool write_frame(
    struct fixture* fixture, const uint32_t codes[static PIXELS], float sdr_white, bool gamma22, const char* set
) {
  struct code_buffer* source = calloc(1, sizeof(*source));
  if (!check(source != NULL, "allocate the source")) {
    return false;
  }
  memcpy(source->pixels, codes, sizeof(source->pixels));
  wlr_buffer_init(&source->base, &code_buffer_impl, TEST_WIDTH, TEST_HEIGHT);
  uint32_t words[PIXELS];
  const bool composited = composite_pq(
      fixture, &source->base, sdr_white,
      gamma22 ? WLR_COLOR_TRANSFER_FUNCTION_GAMMA22 : WLR_COLOR_TRANSFER_FUNCTION_SRGB, words
  );
  wlr_buffer_drop(&source->base);
  if (!composited) {
    return false;
  }

  struct sdr_pq_frame frame = {.sdr_white = sdr_white, .gamma22 = gamma22 ? 1 : 0};
  snprintf(frame.set, sizeof(frame.set), "%s", set);
  memcpy(frame.codes, codes, sizeof(frame.codes));
  memcpy(frame.words, words, sizeof(frame.words));
  return check(fwrite(&frame, sizeof(frame), 1, stdout) == 1, "write the frame");
}

int main(void) {
  struct fixture fixture;
  if (!fixture_init(&fixture)) {
    return fixture_unavailable(&fixture);
  }
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  bool ok = check(wlr_output_commit_state(fixture.output, &enable), "enable the output");
  wlr_output_state_finish(&enable);

  _Static_assert(PIXELS == 256, "one frame holds every gray code");
  uint32_t grays[PIXELS];
  for (uint32_t i = 0; i < PIXELS; i++) {
    grays[i] = 0xFF000000U | (i << 16) | (i << 8) | i;
  }
  const uint32_t levels[] = {192, 208, 224, 240, 248, 255};
  uint32_t colours[PIXELS];
  for (uint32_t i = 0; i < PIXELS; i++) {
    colours[i] = 0xFF000000U | (levels[(i / 36) % 6] << 16) | (levels[(i / 6) % 6] << 8) | levels[i % 6];
  }

  const float whites[] = {203.0F, 500.0F};
  for (size_t white = 0; ok && white < sizeof(whites) / sizeof(whites[0]); white++) {
    for (int gamma22 = 0; gamma22 < 2; gamma22++) {
      ok = write_frame(&fixture, grays, whites[white], gamma22 != 0, "grays") && ok;
      ok = write_frame(&fixture, colours, whites[white], gamma22 != 0, "bright colours") && ok;
    }
  }
  ok = check(fflush(stdout) == 0, "write the frames") && ok;
  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
