#include "andromedafx/render/fx_renderer/fx_offscreen_buffers.h"

#include "andromedafx/render/fx_renderer/fx_renderer.h"
#include "render/egl.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/format_view.h"
#include "util/time.h"

#include <drm_fourcc.h>
#include <stdlib.h>
#include <wlr/render/allocator.h>
#include <wlr/render/swapchain.h>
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
  drop_framebuffer(&buffers->finished_blur);
}

static void drop_outline(struct fx_glass_outline* outline) {
  drop_framebuffer(&outline->buffer);
  outline->filled = false;
  outline->last_used = 0;
}

static void drop_outlines(struct fx_offscreen_buffers* fbos) {
  for (size_t i = 0; i < sizeof(fbos->glass_outlines) / sizeof(fbos->glass_outlines[0]); i++) {
    drop_outline(&fbos->glass_outlines[i]);
  }
}

bool fx_offscreen_buffers_trim_outlines(struct fx_offscreen_buffers* fbos, int64_t now_ms, int64_t idle_ms) {
  bool busy = false;
  for (size_t i = 0; i < sizeof(fbos->glass_outlines) / sizeof(fbos->glass_outlines[0]); i++) {
    struct fx_glass_outline* outline = &fbos->glass_outlines[i];
    if (outline->buffer == NULL) {
      continue;
    }
    if (now_ms - outline->buffer->used_ms >= idle_ms) {
      drop_outline(outline);
    } else {
      busy = true;
    }
  }
  return busy;
}

static void clear_effect_buffers(struct fx_offscreen_buffers* fbos) {
  clear_target_buffers(&fbos->output);
  clear_target_buffers(&fbos->group);
  drop_framebuffer(&fbos->optimized_no_blur_buffer);
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    drop_framebuffer(&fbos->strength_blurs[i].buffer);
    pixman_region32_clear(&fbos->strength_blurs[i].valid);
  }
  for (size_t i = 0; i < sizeof(fbos->shadows) / sizeof(fbos->shadows[0]); i++) {
    drop_framebuffer(&fbos->shadows[i].buffer);
    fbos->shadows[i].filled = false;
  }
  drop_outlines(fbos);
  drop_framebuffer(&fbos->blur_saved_pixels_buffer);
  fbos->trimmed_len = 0;
}

// Drops a buffer unused for `idle_ms` and notes it for fx_renderer_restore_frame_buffer; returns true when it stays.
static bool
trim_framebuffer(struct fx_offscreen_buffers* fbos, struct fx_framebuffer** buffer, int64_t now_ms, int64_t idle_ms) {
  if (*buffer != NULL && now_ms - (*buffer)->used_ms >= idle_ms) {
    size_t i = 0;
    while (i < fbos->trimmed_len && fbos->trimmed[i].slot != buffer) {
      i++;
    }
    fbos->trimmed[i] = (struct fx_trimmed_buffer){
        .slot = buffer,
        .width = (*buffer)->buffer->width,
        .height = (*buffer)->buffer->height,
        .format = (*buffer)->drm_format,
    };
    if (i == fbos->trimmed_len) {
      fbos->trimmed_len++;
    }
    drop_framebuffer(buffer);
  }
  return *buffer != NULL;
}

// When a frame last drew into a screen buffer, itself or through its alpha view.
static int64_t screen_buffer_used_ms(struct fx_renderer* renderer, struct wlr_buffer* screen) {
  struct wlr_buffer* const sides[] = {screen, format_view_find(screen)};
  int64_t used_ms = 0;
  for (size_t i = 0; i < 2; i++) {
    const struct fx_framebuffer* buffer = sides[i] != NULL ? fx_framebuffer_get_or_create(renderer, sides[i]) : NULL;
    if (buffer != NULL && buffer->used_ms > used_ms) {
      used_ms = buffer->used_ms;
    }
  }
  return used_ms;
}

// One buffer is on screen and the next frame draws into the other. A third serves only a frame that starts before the
// buffer it follows is shown.
static bool trim_swapchain(struct fx_offscreen_buffers* fbos, int64_t now_ms, int64_t idle_ms) {
  struct wlr_swapchain* swapchain = fbos->screen->swapchain;
  bool free_kept = false;
  bool busy = false;
  for (size_t i = 0; i < WLR_SWAPCHAIN_CAP; i++) {
    struct wlr_swapchain_slot* slot = &swapchain->slots[i];
    if (slot->buffer == NULL || slot->acquired) {
      continue;
    }
    if (!free_kept) {
      free_kept = true;
      continue;
    }
    if (now_ms - screen_buffer_used_ms(fbos->renderer, slot->buffer) < idle_ms) {
      busy = true;
      continue;
    }
    wlr_buffer_drop(slot->buffer);
    slot->buffer = NULL;
    fbos->trimmed_screen_buffer = true;
  }
  return busy;
}

// A mode change replaces the swapchain, so the note can be out of date: only a chain that shows frames and has no free
// buffer beyond the next frame's gets one.
static struct wlr_swapchain_slot* screen_buffer_to_restore(const struct fx_offscreen_buffers* fbos) {
  struct wlr_swapchain* swapchain = fbos->screen->swapchain;
  if (swapchain == NULL || swapchain->allocator == NULL) {
    return NULL;
  }
  struct wlr_swapchain_slot* empty = NULL;
  size_t used = 0;
  for (size_t i = 0; i < WLR_SWAPCHAIN_CAP; i++) {
    if (swapchain->slots[i].buffer != NULL) {
      used++;
    } else if (empty == NULL) {
      empty = &swapchain->slots[i];
    }
  }
  return used == 2 ? empty : NULL;
}

static bool restore_screen_buffer(struct fx_offscreen_buffers* fbos) {
  fbos->trimmed_screen_buffer = false;
  struct wlr_swapchain_slot* empty = screen_buffer_to_restore(fbos);
  if (empty == NULL) {
    return false;
  }
  struct wlr_swapchain* swapchain = fbos->screen->swapchain;
  empty->buffer =
      wlr_allocator_create_buffer(swapchain->allocator, swapchain->width, swapchain->height, &swapchain->format);
  return empty->buffer != NULL && fx_framebuffer_get_or_create(fbos->renderer, empty->buffer) != NULL;
}

bool fx_renderer_has_trimmed_frame_buffers(struct fx_renderer* renderer) {
  bool pending = false;
  struct fx_offscreen_buffers* fbos;
  wl_list_for_each(fbos, &renderer->offscreen_buffers, link) {
    // A frame may already have made a dropped buffer again. Keep only notes of missing buffers.
    size_t missing = 0;
    for (size_t i = 0; i < fbos->trimmed_len; i++) {
      if (*fbos->trimmed[i].slot == NULL) {
        fbos->trimmed[missing++] = fbos->trimmed[i];
      }
    }
    fbos->trimmed_len = missing;
    if (fbos->trimmed_screen_buffer && screen_buffer_to_restore(fbos) == NULL) {
      fbos->trimmed_screen_buffer = false;
    }
    pending |= missing != 0 || fbos->trimmed_screen_buffer;
  }
  return pending;
}

static bool restore_frame_buffer(struct fx_renderer* renderer) {
  struct fx_offscreen_buffers* fbos;
  wl_list_for_each(fbos, &renderer->offscreen_buffers, link) {
    while (fbos->trimmed_len > 0) {
      const struct fx_trimmed_buffer* trimmed = &fbos->trimmed[--fbos->trimmed_len];
      if (*trimmed->slot != NULL) {
        continue;
      }
      bool failed = false;
      fx_framebuffer_get_or_create_custom(
          renderer, fbos->allocator, trimmed->width, trimmed->height, trimmed->format, trimmed->slot, &failed
      );
      return true;
    }
    if (fbos->trimmed_screen_buffer && restore_screen_buffer(fbos)) {
      return true;
    }
  }
  return false;
}

bool fx_renderer_restore_frame_buffer(struct fx_renderer* renderer) {
  if (!fx_renderer_has_trimmed_frame_buffers(renderer)) {
    return false;
  }
  struct wlr_egl_context previous;
  if (!wlr_egl_make_current(renderer->egl, &previous)) {
    return false;
  }
  const bool restored = restore_frame_buffer(renderer);
  wlr_egl_restore_context(&previous);
  return restored;
}

bool fx_renderer_trim_frame_buffers(struct fx_renderer* renderer, int64_t now_ms, int64_t idle_ms) {
  bool busy = false;
  struct fx_offscreen_buffers* fbos;
  wl_list_for_each(fbos, &renderer->offscreen_buffers, link) {
    if (fbos->screen->swapchain != NULL) {
      busy |= trim_swapchain(fbos, now_ms, idle_ms);
    }
    struct fx_target_buffers* sets[] = {&fbos->output, &fbos->group};
    for (size_t i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
      busy |= trim_framebuffer(fbos, &sets[i]->effects_buffer, now_ms, idle_ms);
      busy |= trim_framebuffer(fbos, &sets[i]->effects_buffer_swapped, now_ms, idle_ms);
      busy |= trim_framebuffer(fbos, &sets[i]->finished_blur, now_ms, idle_ms);
      busy |= trim_framebuffer(fbos, &sets[i]->lens_source, now_ms, idle_ms);
    }
    busy |= trim_framebuffer(fbos, &fbos->blur_saved_pixels_buffer, now_ms, idle_ms);
    busy |= fx_offscreen_buffers_trim_outlines(fbos, now_ms, idle_ms);
    for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
      struct fx_strength_blur* slot = &fbos->strength_blurs[i];
      if (trim_framebuffer(fbos, &slot->buffer, now_ms, idle_ms)) {
        busy = true;
      } else {
        pixman_region32_clear(&slot->valid);
      }
    }
    if (fbos->redact_swapchain == NULL) {
      continue;
    }
    if (now_ms - fbos->redact_used_ms >= idle_ms) {
      wlr_log(WLR_INFO, "output '%s': redaction buffers freed", fbos->screen->name);
      wlr_swapchain_destroy(fbos->redact_swapchain);
      fbos->redact_swapchain = NULL;
    } else {
      busy = true;
    }
  }
  return busy;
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

  fx_renderer_drop_program_waits(fbos->renderer, fbos);
  fx_renderer_delete_gl(fbos->renderer, FX_GL_TEXTURE, fbos->audio_texture);
  clear_effect_buffers(fbos);
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    pixman_region32_fini(&fbos->strength_blurs[i].valid);
  }
  drop_framebuffer(&fbos->sdr_capture_buffer);
  drop_framebuffer(&fbos->blend_buffer);
  wlr_swapchain_destroy(fbos->redact_swapchain);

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
  fbos->screen = output;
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

void fx_offscreen_buffers_drop_outlines(struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return;
  }
  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  drop_outlines(fbos);
}

struct wlr_buffer* fx_renderer_acquire_redact_buffer(struct wlr_output* output, int width, int height) {
  if (output->swapchain == NULL) {
    return NULL;
  }
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(output);
  if (fbos == NULL) {
    return NULL;
  }
  fbos->allocator = output->allocator;
  if (fbos->redact_swapchain != NULL
      && (fbos->redact_swapchain->width != width || fbos->redact_swapchain->height != height)) {
    wlr_swapchain_destroy(fbos->redact_swapchain);
    fbos->redact_swapchain = NULL;
  }
  if (fbos->redact_swapchain == NULL) {
    fbos->redact_swapchain = wlr_swapchain_create(output->allocator, width, height, &output->swapchain->format);
  }
  fbos->redact_used_ms = get_current_time_msec();
  return fbos->redact_swapchain != NULL ? wlr_swapchain_acquire(fbos->redact_swapchain) : NULL;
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

void fx_offscreen_buffers_set_damage_cb(
    struct fx_offscreen_buffers* fbos, fx_program_damage_fn cb, void* data
) {
  if (fbos != NULL) {
    fbos->program_ready_cb = cb;
    fbos->program_ready_data = data;
  }
}

void fx_offscreen_buffers_clear_damage_cb(struct wlr_output* output, void* data) {
  if (output == NULL) {
    return;
  }
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return;
  }
  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  if (fbos->program_ready_data == data) {
    fbos->program_ready_cb = NULL;
    fbos->program_ready_data = NULL;
  }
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
