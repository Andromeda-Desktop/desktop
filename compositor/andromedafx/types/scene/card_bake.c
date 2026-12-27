// The offscreen output follows wlroots 0.20.2 types/ext_image_capture_source_v1/scene.c (MIT), as capture.c does.
#include "andromedafx/types/card_bake.h"

#include "andromedafx/render/frame_stats.h"
#include "types/wlr_output.h"
#include "types/wlr_scene.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <wlr/backend/interface.h>
#include <wlr/interfaces/wlr_output.h>
#include <wlr/render/allocator.h>
#include <wlr/render/swapchain.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>

struct card_bake {
  struct andromedafx_card_bake base;

  struct wlr_backend backend;
  struct wlr_output output;
  struct wlr_scene_output* scene_output;

  struct wlr_allocator* allocator;
  // The one buffer every render draws into; the face that shows it locks it too.
  struct wlr_buffer* buffer;

  struct wlr_box region;
  float scale;
  // The output must be told its size, scale and enabled state before the next render.
  bool mode_dirty;
  // The region moved or resized since the last render.
  bool region_dirty;
  bool rendering;
  bool frozen;
  // A frame was asked for and its owner has not drawn it yet.
  bool frame_due;

  struct wl_listener scene_output_destroy;
  struct wl_listener output_frame;
};

static const struct wlr_backend_impl backend_impl = {0};
static size_t last_output_num = 0;

static bool output_test(struct wlr_output* output, const struct wlr_output_state* state) {
  uint32_t supported =
      WLR_OUTPUT_STATE_BACKEND_OPTIONAL | WLR_OUTPUT_STATE_BUFFER | WLR_OUTPUT_STATE_ENABLED | WLR_OUTPUT_STATE_MODE;
  if ((state->committed & ~supported) != 0) {
    return false;
  }

  if (state->committed & WLR_OUTPUT_STATE_BUFFER) {
    int pending_width, pending_height;
    output_pending_resolution(output, state, &pending_width, &pending_height);
    if (state->buffer->width != pending_width || state->buffer->height != pending_height) {
      return false;
    }
    struct wlr_fbox src_box = state->buffer_src_box;
    if (src_box.width == 0.0 && src_box.height == 0.0) {
      src_box.width = state->buffer->width;
      src_box.height = state->buffer->height;
    }
    if (src_box.x != 0.0
        || src_box.y != 0.0
        || src_box.width != (double)state->buffer->width
        || src_box.height != (double)state->buffer->height) {
      return false;
    }
  }

  return true;
}

static bool output_commit(struct wlr_output* output, const struct wlr_output_state* state) {
  struct card_bake* bake = wl_container_of(output, bake, output);

  if ((state->committed & WLR_OUTPUT_STATE_ENABLED) && !state->enabled) {
    return true;
  }

  if (!(state->committed & WLR_OUTPUT_STATE_BUFFER)) {
    return false;
  }

  pixman_region32_t full_damage;
  pixman_region32_init_rect(&full_damage, 0, 0, state->buffer->width, state->buffer->height);
  struct andromedafx_card_bake_event event = {
      .buffer = state->buffer,
      .damage = (state->committed & WLR_OUTPUT_STATE_DAMAGE) ? &state->damage : &full_damage,
  };
  wl_signal_emit_mutable(&bake->base.events.baked, &event);
  pixman_region32_fini(&full_damage);
  return true;
}

static const struct wlr_output_impl output_impl = {
    .test = output_test,
    .commit = output_commit,
};

// Allocates the buffer again when the size changed; the format is the one the output renders in.
static bool bake_ensure_buffer(struct card_bake* bake, const struct wlr_output_state* state, int width, int height) {
  if (bake->buffer != NULL && bake->buffer->width == width && bake->buffer->height == height) {
    return true;
  }
  struct wlr_output* output = &bake->output;
  if (!wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
    return false;
  }
  struct wlr_buffer* buffer = wlr_allocator_create_buffer(bake->allocator, width, height, &output->swapchain->format);
  if (buffer == NULL) {
    return false;
  }
  wlr_buffer_drop(bake->buffer);
  bake->buffer = buffer;
  return true;
}

static bool bake_render(struct card_bake* bake) {
  struct wlr_scene_output* scene_output = bake->scene_output;
  if (scene_output == NULL || bake->region.width <= 0 || bake->region.height <= 0 || bake->rendering) {
    return false;
  }
  double width = ceil(bake->region.width * (double)bake->scale);
  double height = ceil(bake->region.height * (double)bake->scale);
  if (width > INT_MAX || height > INT_MAX) {
    return false;
  }

  bake->rendering = true;
  wlr_scene_output_set_position(scene_output, bake->region.x, bake->region.y);
  // The animation tick lays the deck out inside a batch: what moved into the region has no visibility before this.
  wlr_scene_update_batch_apply(scene_output->scene);

  struct wlr_output_state state;
  wlr_output_state_init(&state);
  if (bake->mode_dirty) {
    wlr_output_state_set_enabled(&state, true);
    wlr_output_state_set_scale(&state, bake->scale);
    wlr_output_state_set_custom_mode(&state, (int)width, (int)height, 0);
  }
  bool ok = bake_ensure_buffer(bake, &state, (int)width, (int)height);
  if (ok) {
    const struct wlr_scene_output_state_options options = {.buffer = bake->buffer};
    ok = wlr_scene_output_build_state(scene_output, &state, &options)
        && wlr_output_commit_state(scene_output->output, &state);
  }
  wlr_output_state_finish(&state);
  // No display scans this output out, so the commit completes at once; a pending frame would hold back every later
  // damage-driven frame.
  bake->output.frame_pending = false;
  bake->rendering = false;
  if (ok) {
    bake->mode_dirty = false;
    bake->region_dirty = false;
    fx_frame_stats_add_card_bake((uint64_t)width * (uint64_t)height);
  }
  return ok;
}

static void bake_send_frame_done(struct card_bake* bake) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  bake->frame_due = false;
  wlr_scene_output_send_frame_done(bake->scene_output, &now);
}

static void bake_handle_scene_output_destroy(struct wl_listener* listener, void* data) {
  struct card_bake* bake = wl_container_of(listener, bake, scene_output_destroy);
  bake->scene_output = NULL;
  wl_list_remove(&bake->scene_output_destroy.link);
  wl_list_init(&bake->scene_output_destroy.link);
}

static bool bake_stale(const struct card_bake* bake) {
  return !bake->frozen && (bake->region_dirty || !pixman_region32_empty(&bake->scene_output->pending_commit_damage));
}

static void bake_handle_output_frame(struct wl_listener* listener, void* data) {
  struct card_bake* bake = wl_container_of(listener, bake, output_frame);
  if (bake->scene_output == NULL || !wlr_scene_output_needs_frame(bake->scene_output)) {
    return;
  }
  // No display paces this output: drawing here would let a client that redraws on every callback run without a limit.
  bake->frame_due = true;
  wl_signal_emit_mutable(&bake->base.events.frame_due, NULL);
}

struct andromedafx_card_bake* andromedafx_card_bake_create(
    struct wlr_scene* scene, struct wl_event_loop* event_loop, struct wlr_allocator* allocator,
    struct wlr_renderer* renderer
) {
  struct card_bake* bake = calloc(1, sizeof(*bake));
  if (bake == NULL) {
    return NULL;
  }
  bake->allocator = allocator;
  bake->scale = 1.0f;
  bake->mode_dirty = true;
  wl_signal_init(&bake->base.events.baked);
  wl_signal_init(&bake->base.events.frame_due);

  wlr_backend_init(&bake->backend, &backend_impl);
  bake->backend.buffer_caps = WLR_BUFFER_CAP_DMABUF | WLR_BUFFER_CAP_SHM;

  wlr_output_init(&bake->output, &bake->backend, &output_impl, event_loop, NULL);
  char name[64];
  snprintf(name, sizeof(name), "CARD-BAKE-%zu", ++last_output_num);
  wlr_output_set_name(&bake->output, name);

  if (!wlr_output_init_render(&bake->output, allocator, renderer)) {
    wlr_output_finish(&bake->output);
    wlr_backend_finish(&bake->backend);
    free(bake);
    return NULL;
  }

  bake->scene_output = wlr_scene_output_create(scene, &bake->output);
  if (bake->scene_output == NULL) {
    wlr_output_finish(&bake->output);
    wlr_backend_finish(&bake->backend);
    free(bake);
    return NULL;
  }
  // The buffer is a texture for another output, never a scanout candidate.
  wlr_scene_output_set_direct_scanout_enabled(bake->scene_output, false);
  wlr_scene_output_set_overlay_planes_enabled(bake->scene_output, false);

  bake->base.output = &bake->output;
  bake->scene_output_destroy.notify = bake_handle_scene_output_destroy;
  wl_signal_add(&bake->scene_output->events.destroy, &bake->scene_output_destroy);
  bake->output_frame.notify = bake_handle_output_frame;
  wl_signal_add(&bake->output.events.frame, &bake->output_frame);
  return &bake->base;
}

void andromedafx_card_bake_destroy(struct andromedafx_card_bake* base) {
  if (base == NULL) {
    return;
  }
  struct card_bake* bake = wl_container_of(base, bake, base);
  wl_list_remove(&bake->scene_output_destroy.link);
  wl_list_remove(&bake->output_frame.link);
  if (bake->scene_output != NULL) {
    wlr_scene_output_destroy(bake->scene_output);
  }
  wlr_output_finish(&bake->output);
  wlr_buffer_drop(bake->buffer);
  wlr_backend_finish(&bake->backend);
  free(bake);
}

bool andromedafx_card_bake_init_render(
    struct andromedafx_card_bake* base, struct wlr_allocator* allocator, struct wlr_renderer* renderer
) {
  struct card_bake* bake = wl_container_of(base, bake, base);
  if (!wlr_output_init_render(&bake->output, allocator, renderer)) {
    return false;
  }
  bake->allocator = allocator;
  wlr_buffer_drop(bake->buffer);
  bake->buffer = NULL;
  bake->mode_dirty = true;
  bake->region_dirty = true;
  if (bake->scene_output != NULL) {
    wlr_damage_ring_add_whole(&bake->scene_output->damage_ring);
    wlr_output_update_needs_frame(&bake->output);
  }
  return true;
}

bool andromedafx_card_bake_set_region(struct andromedafx_card_bake* base, const struct wlr_box* region, float scale) {
  struct card_bake* bake = wl_container_of(base, bake, base);
  if (bake->scene_output == NULL || region->width <= 0 || region->height <= 0 || !isfinite(scale) || scale <= 0.0f) {
    return false;
  }
  const bool moved = bake->region.x != region->x || bake->region.y != region->y;
  const bool resized =
      bake->region.width != region->width || bake->region.height != region->height || bake->scale != scale;
  if (!moved && !resized) {
    return true;
  }
  bake->region = *region;
  bake->scale = scale;
  bake->mode_dirty = bake->mode_dirty || resized;
  bake->region_dirty = true;
  wlr_output_schedule_frame(&bake->output);
  return true;
}

void andromedafx_card_bake_set_frozen(struct andromedafx_card_bake* base, bool frozen) {
  struct card_bake* bake = wl_container_of(base, bake, base);
  if (bake->frozen == frozen) {
    return;
  }
  bake->frozen = frozen;
  if (!frozen && bake->scene_output != NULL) {
    bake->region_dirty = true;
    wlr_output_schedule_frame(&bake->output);
  }
}

bool andromedafx_card_bake_flush(struct andromedafx_card_bake* base) {
  struct card_bake* bake = wl_container_of(base, bake, base);
  if (bake->scene_output == NULL || bake->region.width <= 0) {
    return false;
  }
  if (!bake_stale(bake)) {
    return true;
  }
  if (!bake_render(bake)) {
    return false;
  }
  bake_send_frame_done(bake);
  return true;
}

void andromedafx_card_bake_frame(struct andromedafx_card_bake* base) {
  struct card_bake* bake = wl_container_of(base, bake, base);
  if (!bake->frame_due || bake->scene_output == NULL) {
    return;
  }
  // Only damage warrants a render; a frame that was requested without it only paces the clients.
  if (bake_stale(bake) && bake->region.width > 0) {
    bake_render(bake);
  }
  bake_send_frame_done(bake);
}
