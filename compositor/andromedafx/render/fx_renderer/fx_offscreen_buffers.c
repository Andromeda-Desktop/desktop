#include "andromedafx/render/fx_renderer/fx_offscreen_buffers.h"

#include "render/egl.h"
#include "render/fx_renderer/fx_renderer.h"
#include "andromedafx/render/fx_renderer/fx_renderer.h"

#include <drm_fourcc.h>
#include <stdlib.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>

struct output_sdr_transfer {
  struct wlr_addon addon;
  enum wlr_color_transfer_function transfer_function;
};

static void output_sdr_transfer_destroy(struct wlr_addon* addon) {
  struct output_sdr_transfer* state = wl_container_of(addon, state, addon);
  wlr_addon_finish(addon);
  free(state);
}

static const struct wlr_addon_interface output_sdr_transfer_impl = {
    .name = "andromedafx_output_sdr_transfer",
    .destroy = output_sdr_transfer_destroy,
};

enum wlr_color_transfer_function fx_output_get_sdr_transfer_function(struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &output_sdr_transfer_impl);
  if (addon == NULL) {
    return WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
  }
  struct output_sdr_transfer* state = wl_container_of(addon, state, addon);
  return state->transfer_function;
}

bool fx_output_set_sdr_transfer_function(
    struct wlr_output* output, enum wlr_color_transfer_function transfer_function
) {
  if (transfer_function != WLR_COLOR_TRANSFER_FUNCTION_GAMMA22
      && transfer_function != WLR_COLOR_TRANSFER_FUNCTION_SRGB) {
    return false;
  }
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &output_sdr_transfer_impl);
  if (addon == NULL && transfer_function == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22) {
    return true;
  }
  struct output_sdr_transfer* state;
  if (addon != NULL) {
    state = wl_container_of(addon, state, addon);
  } else {
    state = calloc(1, sizeof(*state));
    if (state == NULL) {
      return false;
    }
    wlr_addon_init(&state->addon, &output->addons, output, &output_sdr_transfer_impl);
  }
  state->transfer_function = transfer_function;
  return true;
}

static void drop_framebuffer(struct fx_framebuffer** buffer) {
  if (*buffer == NULL) {
    return;
  }
  wlr_buffer_drop((*buffer)->buffer);
  *buffer = NULL;
}

static void clear_animation_buffers(struct fx_target_buffers* buffers) {
  for (size_t i = 0; i < FX_ANIMATION_DEPTH; i++) {
    drop_framebuffer(&buffers->animation_buffers[i]);
  }
  drop_framebuffer(&buffers->animation_backdrop);
  drop_framebuffer(&buffers->in_place_source);
}

static void clear_target_buffers(struct fx_target_buffers* buffers) {
  clear_animation_buffers(buffers);
  // Lives with the effects buffers: a liquid node copies into it every frame, so dropping it per frame reallocated 8 MB.
  drop_framebuffer(&buffers->lens_source);
  drop_framebuffer(&buffers->effects_buffer);
  drop_framebuffer(&buffers->effects_buffer_swapped);
}

static void clear_effect_buffers(struct fx_offscreen_buffers* fbos) {
  clear_target_buffers(&fbos->output);
  clear_target_buffers(&fbos->group);
  drop_framebuffer(&fbos->optimized_blur_buffer);
  drop_framebuffer(&fbos->optimized_no_blur_buffer);
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    drop_framebuffer(&fbos->strength_blurs[i].buffer);
    pixman_region32_clear(&fbos->strength_blurs[i].valid);
  }
  for (size_t i = 0; i < sizeof(fbos->shadows) / sizeof(fbos->shadows[0]); i++) {
    drop_framebuffer(&fbos->shadows[i].buffer);
    fbos->shadows[i].filled = false;
  }
  drop_framebuffer(&fbos->blur_saved_pixels_buffer);
}

static void addon_handle_destroy(struct wlr_addon* addon) {
  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);

  struct fx_framebuffer* buffer;
  wl_list_for_each(buffer, &fbos->renderer->buffers, link) {
    if (buffer->output_buffers == fbos) {
      buffer->output_buffers = NULL;
      buffer->capture_sdr = false;
    }
  }

  fx_renderer_delete_gl(fbos->renderer, FX_GL_TEXTURE, fbos->audio_texture);
  clear_effect_buffers(fbos);
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    pixman_region32_fini(&fbos->strength_blurs[i].valid);
  }
  drop_framebuffer(&fbos->sdr_capture_buffer);
  drop_framebuffer(&fbos->blend_buffer);

  wl_list_remove(&fbos->link);
  wlr_addon_finish(&fbos->addon);
  free(fbos);
}

static const struct wlr_addon_interface fbos_addon_impl = {
    .name = "fx_offscreen_buffers",
    .destroy = addon_handle_destroy,
};

static bool fx_offscreen_buffers_assign(struct wlr_output* output, struct fx_offscreen_buffers* fbos) {
  wlr_addon_init(&fbos->addon, &output->addons, output, &fbos_addon_impl);
  return true;
}

void fx_offscreen_buffers_destroy(struct fx_offscreen_buffers* fbos) { addon_handle_destroy(&fbos->addon); }

void fx_offscreen_buffers_clear_group(struct fx_offscreen_buffers* fbos) { clear_target_buffers(&fbos->group); }

void fx_renderer_clear_output_effect_buffers(struct wlr_output* output) {
  if (output == NULL) {
    return;
  }

  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return;
  }

  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  clear_effect_buffers(fbos);
}

static bool fits(const struct fx_framebuffer* buffer, int width, int height, uint32_t format) {
  return buffer != NULL
      && buffer->buffer->width == width
      && buffer->buffer->height == height
      && buffer->drm_format == format;
}

// The buffer a glass fade would allocate next, or NULL when it has them all: an opening passes through every strength
// slot, and starts as sharp glass, which samples the lens copy.
static struct fx_framebuffer** missing_fade_buffer(
    struct fx_offscreen_buffers* fbos, const struct wlr_output* output, uint32_t* format
) {
  const int width = output->width;
  const int height = output->height;
  const struct fx_framebuffer* shared = fbos->optimized_blur_buffer;
  if (!fbos->optimized_blur_valid || shared == NULL || !fits(shared, width, height, shared->drm_format)) {
    return NULL;
  }
  *format = shared->drm_format;
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    if (!fits(fbos->strength_blurs[i].buffer, width, height, *format)) {
      return &fbos->strength_blurs[i].buffer;
    }
  }
  *format = shared->drm_format == DRM_FORMAT_XBGR8888 ? DRM_FORMAT_ABGR8888 : shared->drm_format;
  return fits(fbos->output.lens_source, width, height, *format) ? NULL : &fbos->output.lens_source;
}

bool fx_renderer_fade_buffers_missing(struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return false;
  }
  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  uint32_t format;
  return missing_fade_buffer(fbos, output, &format) != NULL;
}

bool fx_renderer_prepare_fade_buffer(struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return false;
  }
  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  uint32_t format;
  struct fx_framebuffer** slot = missing_fade_buffer(fbos, output, &format);
  struct wlr_egl_context previous;
  if (slot == NULL
      || !fx_renderer_context_home(&fbos->renderer->wlr_renderer)
      || !wlr_egl_make_current(fbos->renderer->egl, &previous)) {
    return false;
  }
  bool failed = false;
  fx_framebuffer_get_or_create_custom(
      fbos->renderer, fbos->allocator, output->width, output->height, format, slot, &failed
  );
  wlr_egl_restore_context(&previous);
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    if (slot == &fbos->strength_blurs[i].buffer) {
      pixman_region32_clear(&fbos->strength_blurs[i].valid);
    }
  }
  return !failed;
}

void fx_renderer_clear_animation_buffers(struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return;
  }
  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  clear_animation_buffers(&fbos->output);
  clear_animation_buffers(&fbos->group);
}

void fx_offscreen_buffers_invalidate_blend(struct wlr_output* output) {
  if (output == NULL) {
    return;
  }

  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return;
  }

  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  fbos->blend_valid = false;
  fbos->sdr_capture_generation = 0;
}

struct fx_offscreen_buffers* fx_offscreen_buffers_try_get(struct wlr_output* output) {
  struct fx_offscreen_buffers* fbos = NULL;
  if (!output) {
    return NULL;
  }

  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (!addon) {
    goto create_new;
  }

  if (!(fbos = wl_container_of(addon, fbos, addon))) {
    goto create_new;
  }
  return fbos;

create_new:;
  struct fx_renderer* renderer = fx_get_renderer(output->renderer);
  if (!renderer) {
    return NULL;
  }

  fbos = calloc(1, sizeof(*fbos));
  if (!fbos) {
    wlr_log(WLR_ERROR, "Could not allocate a fx_offscreen_buffers");
    return NULL;
  }
  fbos->renderer = renderer;
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    pixman_region32_init(&fbos->strength_blurs[i].valid);
  }

  if (!fx_offscreen_buffers_assign(output, fbos)) {
    wlr_log(WLR_ERROR, "Could not assign fx_offscreen_buffers to output: '%s'", output->name);
    free(fbos);
    return NULL;
  }
  wl_list_insert(&renderer->offscreen_buffers, &fbos->link);
  return fbos;
}
