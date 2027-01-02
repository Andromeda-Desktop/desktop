#include "design_tokens.glsl"
#include "effect_light_frag_src.h"
#include "andromedafx/render/frame_stats.h"
#include "render/color.h"
#include "render/egl.h"
#include "render/fx_renderer/animation_history.h"
#include "render/fx_renderer/backdrop_probe.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/fx_render_thread.h"
#include "render/fx_renderer/shaders.h"
#include "render/pass.h"
#include "render/pixel_format.h"
#include "render/tracy.h"
#include "andromedafx/render/fx_renderer/fx_offscreen_buffers.h"
#include "andromedafx/render/fx_renderer/fx_renderer.h"
#include "andromedafx/types/fx/blur_data.h"
#include "util/matrix.h"
#include "util/time.h"

#include <GLES2/gl2ext.h>
#include <andromedafx/render/color_profile.h>
#include <assert.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <linux/dma-buf.h>
#include <math.h>
#include <pixman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

#define MAX_QUADS 86 // 4kb

struct fx_render_texture_options fx_render_texture_options_default(const struct wlr_render_texture_options* base) {
  struct fx_render_texture_options options = {
      .corners = {0},
      .discard_transparent = 0.0f,
      .clip_box = NULL,
      .clipped_region = {0},
  };
  memcpy(&options.base, base, sizeof(*base));
  return options;
}

struct fx_render_perspective_texture_options
fx_render_perspective_texture_options_default(const struct wlr_render_texture_options* base) {
  struct fx_render_perspective_texture_options options = {
      .homography = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
  };
  if (base != NULL) {
    memcpy(&options.base, base, sizeof(*base));
  }
  return options;
}

struct fx_render_rect_options fx_render_rect_options_default(const struct wlr_render_rect_options* base) {
  struct fx_render_rect_options options = {
      .base = *base,
      .clipped_region = {
          .area = {.0, .0, .0, .0},
          .corners = {0},
      },
  };
  return options;
}

bool fx_render_pass_init_offscreen_buffers(struct wlr_render_pass* render_pass, struct wlr_output* output) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(render_pass);
  if (output == NULL) {
    pass->fx_offscreen_buffers = NULL;
    return false;
  }
  if (pass->fx_offscreen_buffers != NULL) {
    wlr_log(WLR_ERROR, "Extra buffers called twice. Ignoring...");
    return true;
  }

  // For per output framebuffers
  pass->fx_offscreen_buffers = fx_offscreen_buffers_try_get(output);
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "Failed to get/create effect framebuffers for output: %s", output->name);
    return false;
  }
  pass->fx_offscreen_buffers->allocator = output->allocator;
  pass->fx_offscreen_buffers->frame++;
  // The idle trim waits for a pause between frames, which a playing video never gives.
  if (pass->fx_offscreen_buffers->frame % 256 == 0) {
    fx_offscreen_buffers_trim_outlines(pass->fx_offscreen_buffers, get_current_time_msec(), FX_FRAME_BUFFER_IDLE_MS);
  }
  return true;
}

// Returns the DRM format that offscreen effect buffers should use for the
// current pass.
// Merged glass (fx_liquid_merge): the shapes, radii and blend reach; the band follows the smallest shape.
static void set_liquid_merge(GLint count, GLint shapes, GLint radii, GLint reach, GLint size,
                             const struct fx_liquid_merge* merge) {
  glUniform1i(count, merge->count >= 2 ? merge->count : 0);
  if (merge->count < 2) {
    return;
  }
  float boxes[FX_LIQUID_MERGE_MAX * 4];
  float side = INFINITY;
  for (int i = 0; i < merge->count; i++) {
    boxes[i * 4 + 0] = (float)merge->boxes[i].x;
    boxes[i * 4 + 1] = (float)merge->boxes[i].y;
    boxes[i * 4 + 2] = (float)merge->boxes[i].width;
    boxes[i * 4 + 3] = (float)merge->boxes[i].height;
    side = fminf(side, (float)fmin(merge->boxes[i].width, merge->boxes[i].height));
  }
  glUniform4fv(shapes, merge->count, boxes);
  glUniform1fv(radii, merge->count, merge->radii);
  glUniform1f(reach, merge->reach);
  glUniform2f(size, side, side);
}

static uint32_t offscreen_buffer_format(const struct fx_gles_render_pass* pass, bool alpha) {
  const uint32_t output_format = pass->output_buffer != NULL ? pass->output_buffer->drm_format : 0;
  if (fx_renderer_output_uses_fp16(pass->buffer->renderer, output_format, pass->has_color_transform)) {
    return DRM_FORMAT_ABGR16161616F;
  }

  return alpha ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
}

// Allocates or reuses *slot at the requested size. Restores the pass target;
// returns NULL on allocation failure.
static struct fx_frame_stats frame_stats;

struct fx_frame_stats fx_frame_stats_take(void) {
  struct fx_frame_stats taken = frame_stats;
  frame_stats = (struct fx_frame_stats){0};
  return taken;
}

void fx_frame_stats_add_shm_copy(uint64_t px) {
  frame_stats.shm_copy_px += px;
}

void fx_frame_stats_add_card_bake(uint64_t px) {
  frame_stats.card_bakes++;
  frame_stats.card_bake_px += px;
}

static uint64_t fence_wait_ns;

uint64_t fx_fence_wait_ns(void) {
  return fence_wait_ns;
}

static uint64_t region_area(const pixman_region32_t* region) {
  int count = 0;
  const pixman_box32_t* boxes = pixman_region32_rectangles(region, &count);
  uint64_t area = 0;
  for (int i = 0; i < count; i++) {
    area += (uint64_t)(boxes[i].x2 - boxes[i].x1) * (uint64_t)(boxes[i].y2 - boxes[i].y1);
  }
  return area;
}

static struct fx_framebuffer* ensure_offscreen_buffer_size(
    struct fx_gles_render_pass* pass, struct fx_framebuffer** slot, bool alpha, int width, int height
) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  if (fbos == NULL) {
    pass->animation_failed = true;
    return NULL;
  }
  const uint32_t format = offscreen_buffer_format(pass, alpha);
  bool failed = *slot == NULL && pass->buffer->renderer->fail_new_buffers_for_test;
  if (!failed) {
    fx_framebuffer_get_or_create_custom(pass->buffer->renderer, fbos->allocator, width, height, format, slot, &failed);
  }
  fx_framebuffer_bind(pass->buffer);
  if (failed) {
    pass->animation_failed = true;
    wlr_log(WLR_ERROR, "Failed to create effect framebuffer");
    return NULL;
  }
  return *slot;
}

static struct fx_framebuffer*
ensure_offscreen_buffer(struct fx_gles_render_pass* pass, struct fx_framebuffer** slot, bool alpha) {
  return ensure_offscreen_buffer_size(pass, slot, alpha, pass->buffer->buffer->width, pass->buffer->buffer->height);
}

// The offscreen set sized like the current target.
static struct fx_target_buffers* target_buffers(struct fx_gles_render_pass* pass) {
  return pass->group_depth != 0 ? &pass->fx_offscreen_buffers->group : &pass->fx_offscreen_buffers->output;
}

struct fx_animation_output_history {
  struct wl_list link;
  struct wlr_output* output;
  unsigned role;
  struct fx_renderer* renderer;
  struct wl_listener output_destroy;
  struct wl_listener renderer_destroy;
  struct fx_framebuffer* buffers[2];
  unsigned previous;
  bool valid;
  bool allocation_failed;
  uint32_t format;
  enum wl_output_transform transform;
};

struct fx_animation_history_update {
  struct wl_list link;
  struct fx_animation_output_history* history;
  unsigned previous;
};

static void animation_history_drop_buffer(struct fx_framebuffer** buffer) {
  if (*buffer == NULL) {
    return;
  }
  wlr_buffer_drop((*buffer)->buffer);
  *buffer = NULL;
}

static void animation_output_history_drop_buffers(struct fx_animation_output_history* output_history) {
  animation_history_drop_buffer(&output_history->buffers[0]);
  animation_history_drop_buffer(&output_history->buffers[1]);
  output_history->valid = false;
  output_history->allocation_failed = false;
}

static void animation_output_history_destroy(struct fx_animation_output_history* output_history) {
  if (output_history->renderer != NULL) {
    animation_output_history_drop_buffers(output_history);
    wl_list_remove(&output_history->renderer_destroy.link);
  }
  if (output_history->output != NULL) {
    wl_list_remove(&output_history->output_destroy.link);
  }
  wl_list_remove(&output_history->link);
  free(output_history);
}

static void animation_history_handle_output_destroy(struct wl_listener* listener, void* data) {
  struct fx_animation_output_history* output_history = wl_container_of(listener, output_history, output_destroy);
  output_history->output = NULL;
  wl_list_remove(&output_history->output_destroy.link);
  animation_output_history_destroy(output_history);
}

static void animation_history_handle_renderer_destroy(struct wl_listener* listener, void* data) {
  struct fx_animation_output_history* output_history = wl_container_of(listener, output_history, renderer_destroy);
  output_history->renderer = NULL;
  output_history->buffers[0] = NULL;
  output_history->buffers[1] = NULL;
  output_history->valid = false;
  output_history->allocation_failed = false;
  wl_list_remove(&output_history->renderer_destroy.link);
}

void fx_animation_history_init(struct fx_animation_history* history) { wl_list_init(&history->outputs); }

void fx_animation_history_finish(struct fx_animation_history* history) {
  struct fx_animation_output_history *output_history, *tmp;
  wl_list_for_each_safe(output_history, tmp, &history->outputs, link) {
    animation_output_history_destroy(output_history);
  }
  wl_list_init(&history->outputs);
}

void fx_animation_history_reset(struct fx_animation_history* history) { fx_animation_history_finish(history); }

void fx_animation_history_reset_role(struct fx_animation_history* history, struct wlr_output* output, unsigned role) {
  struct fx_animation_output_history *output_history, *tmp;
  wl_list_for_each_safe(output_history, tmp, &history->outputs, link) {
    if (output_history->role == role && (output == NULL || output_history->output == output)) {
      animation_output_history_destroy(output_history);
    }
  }
}

void fx_animation_history_move(struct fx_animation_history* destination, struct fx_animation_history* source) {
  fx_animation_history_finish(destination);
  while (!wl_list_empty(&source->outputs)) {
    struct fx_animation_output_history* output_history = wl_container_of(source->outputs.next, output_history, link);
    wl_list_remove(&output_history->link);
    wl_list_insert(destination->outputs.prev, &output_history->link);
  }
}

static struct fx_animation_output_history* animation_history_get_output(
    struct fx_animation_history* history, struct wlr_output* output, struct fx_renderer* renderer, unsigned role,
    bool create
) {
  struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output == output && output_history->role == role) {
      if (output_history->renderer == renderer) {
        return output_history;
      }
      if (output_history->renderer != NULL) {
        animation_output_history_drop_buffers(output_history);
        wl_list_remove(&output_history->renderer_destroy.link);
      }
      output_history->renderer = renderer;
      output_history->allocation_failed = false;
      output_history->renderer_destroy.notify = animation_history_handle_renderer_destroy;
      wl_signal_add(&renderer->wlr_renderer.events.destroy, &output_history->renderer_destroy);
      return output_history;
    }
  }
  if (!create) {
    return NULL;
  }
  output_history = calloc(1, sizeof(*output_history));
  if (output_history == NULL) {
    return NULL;
  }
  output_history->output = output;
  output_history->role = role;
  output_history->renderer = renderer;
  output_history->output_destroy.notify = animation_history_handle_output_destroy;
  output_history->renderer_destroy.notify = animation_history_handle_renderer_destroy;
  wl_signal_add(&output->events.destroy, &output_history->output_destroy);
  wl_signal_add(&renderer->wlr_renderer.events.destroy, &output_history->renderer_destroy);
  wl_list_insert(&history->outputs, &output_history->link);
  return output_history;
}

static bool animation_history_matches(
    const struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
) {
  return output_history->format == format && output_history->transform == transform;
}

static void animation_history_set_format(
    struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
) {
  animation_output_history_drop_buffers(output_history);
  output_history->format = format;
  output_history->transform = transform;
}

static bool animation_history_queue_update(
    struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history, unsigned previous
) {
  struct fx_animation_history_update* update;
  wl_list_for_each(update, &pass->animation_history_updates, link) {
    if (update->history == output_history) {
      update->previous = previous;
      return true;
    }
  }
  update = calloc(1, sizeof(*update));
  if (update == NULL) {
    return false;
  }
  update->history = output_history;
  update->previous = previous;
  wl_list_insert(pass->animation_history_updates.prev, &update->link);
  return true;
}

static void animation_history_commit_updates(struct fx_gles_render_pass* pass, bool success) {
  struct fx_animation_history_update *update, *tmp;
  wl_list_for_each_safe(update, tmp, &pass->animation_history_updates, link) {
    if (success) {
      update->history->previous = update->previous;
      update->history->valid = true;
    }
    wl_list_remove(&update->link);
    free(update);
  }
}

struct fx_framebuffer* fx_render_pass_blur_saved_pixels_buffer(struct fx_gles_render_pass* pass) {
  if (pass->fx_offscreen_buffers == NULL) {
    return NULL;
  }
  return ensure_offscreen_buffer(pass, &pass->fx_offscreen_buffers->blur_saved_pixels_buffer, true);
}

///
/// Base Wlroots pass functions
///

static const struct wlr_render_pass_impl render_pass_impl;

static void render(const struct wlr_box* box, const pixman_region32_t* clip, GLint attrib);
static void
render_pass_mark_updated(struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip);
static void set_proj_matrix(GLint loc, const float proj[9], const struct wlr_box* box);
static void set_tex_matrix(GLint loc, enum wl_output_transform trans, const struct wlr_fbox* box);

struct fx_gles_render_pass* fx_get_render_pass(struct wlr_render_pass* render_pass) {
  assert(render_pass->impl == &render_pass_impl);
  struct fx_gles_render_pass* pass = wl_container_of(render_pass, pass, base);
  return pass;
}

void fx_render_pass_capture_untransformed(struct wlr_render_pass* render_pass) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(render_pass);
  pass->output_buffer->capture_sdr = pass->color_transform != NULL;
}

static bool render_pass_apply_output_transform(struct fx_gles_render_pass* pass) {
  if (pass->color_transform == NULL || !pixman_region32_not_empty(&pass->updated_region)) {
    return true;
  }

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_texture* wlr_texture = fx_texture_from_buffer(&renderer->wlr_renderer, pass->buffer->buffer);
  if (wlr_texture == NULL) {
    return false;
  }
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  struct output_shader* shader = &renderer->shaders.output;
  if (shader->program == 0 && !link_output_program(shader)) {
    wlr_log(WLR_ERROR, "Could not link output shader");
    return false;
  }
  struct wlr_box box = {
      .width = pass->output_buffer->buffer->width,
      .height = pass->output_buffer->buffer->height,
  };
  struct wlr_fbox src_box = {
      .width = 1.0,
      .height = 1.0,
  };

  fx_framebuffer_bind(pass->output_buffer);
  glViewport(0, 0, box.width, box.height);
  glDisable(GL_BLEND);
  glDisable(GL_STENCIL_TEST);
  glUseProgram(shader->program);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);
  glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glUniform1i(shader->tex, 0);

  glUniformMatrix3fv(shader->matrix, 1, GL_FALSE, pass->output_matrix);
  glUniform1i(shader->inverse_eotf, pass->output_tf);
  glUniform1i(shader->has_lut, pass->output_lut != 0);
  glUniform1f(shader->lut_dim, pass->output_lut_dim);
  if (pass->output_lut != 0) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, pass->output_lut);
    glUniform1i(shader->lut, 1);
  }
  glUniform1i(shader->has_lut_3d, pass->output_lut_3d != 0);
  glUniform1f(shader->lut_3d_dim, pass->output_lut_3d_dim);
  if (pass->output_lut_3d != 0) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, pass->output_lut_3d);
    glUniform1i(shader->lut_3d, 2);
  }

  set_proj_matrix(shader->proj, pass->projection_matrix, &box);
  set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &src_box);
  render(&box, &pass->updated_region, shader->pos_attrib);

  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, 0);
  wlr_texture_destroy(wlr_texture);
  return true;
}

// Attach the render fence to the target's DMA-BUF, as wlroots' Vulkan renderer does, and wait on it where the
// driver ignores implicit fences. False when there is no fence to order the client's read.
static bool sync_implicit_target(struct fx_renderer* renderer, struct wlr_buffer* buffer) {
  struct wlr_egl* egl = renderer->egl;
  EGLSyncKHR sync = wlr_egl_create_sync(egl, -1);
  if (sync == EGL_NO_SYNC_KHR) {
    fx_backdrop_probes_fence(renderer);
    return false;
  }
  // The native fence has no fd until flushed.
  glFlush();

  bool attached = false;
  struct wlr_dmabuf_attributes dmabuf = {0};
  int sync_file_fd = wlr_buffer_get_dmabuf(buffer, &dmabuf) ? wlr_egl_dup_fence_fd(egl, sync) : -1;
  if (sync_file_fd >= 0) {
    attached = true;
    for (int i = 0; i < dmabuf.n_planes; i++) {
      struct dma_buf_import_sync_file data = {
          .flags = DMA_BUF_SYNC_WRITE,
          .fd = sync_file_fd,
      };
      int ret;
      do {
        ret = ioctl(dmabuf.fd[i], DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &data);
      } while (ret != 0 && (errno == EINTR || errno == EAGAIN));
      if (ret != 0) {
        wlr_log_errno(WLR_DEBUG, "DMA_BUF_IOCTL_IMPORT_SYNC_FILE failed");
        attached = false;
        break;
      }
    }
    close(sync_file_fd);
  }

  bool ok = attached && !egl->ignores_implicit_fences;
  if (!ok && egl->eglClientWaitSyncKHR != NULL) {
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    ok = egl->eglClientWaitSyncKHR(egl->display, sync, 0, EGL_FOREVER_KHR) == EGL_CONDITION_SATISFIED_KHR;
    clock_gettime(CLOCK_MONOTONIC, &end);
    fence_wait_ns += (uint64_t)(timespec_to_nsec(&end) - timespec_to_nsec(&start));
  }
  fx_backdrop_probes_attach_fence(renderer, sync);
  return ok;
}

static bool render_pass_submit(struct wlr_render_pass* wlr_pass) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(wlr_pass);
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_render_timer* timer = pass->timer;
  bool ok = false;

  TRACY_ZONE_START;
  TRACY_GPU_ZONE_START(renderer);
  // The GPU zones end before the flush or fence: an end query issued after it
  // would run with the next frame's commands and stretch the zone to about one
  // refresh period.
  TRACY_FN(bool gpu_zones_open = true;)
  push_fx_debug(renderer);
  fx_render_pass_end_shared_blur(pass);
  if (pass->require_animation_success && (pass->animation_failed || glGetError() != GL_NO_ERROR)) {
    goto out;
  }
  if (pass->output_buffers != NULL && pass->needs_full_damage) {
    const pixman_box32_t output_box = {
        .x1 = 0,
        .y1 = 0,
        .x2 = pass->output_buffer->buffer->width,
        .y2 = pass->output_buffer->buffer->height,
    };
    if (pixman_region32_contains_rectangle(&pass->updated_region, &output_box) != PIXMAN_REGION_IN) {
      wlr_log(WLR_ERROR, "Shared HDR blend buffer was not fully initialized");
      goto out;
    }
  }
  if (!render_pass_apply_output_transform(pass)) {
    goto out;
  }

  if (timer) {
    // clear disjoint flag
    GLint64 disjoint;
    renderer->procs.glGetInteger64vEXT(GL_GPU_DISJOINT_EXT, &disjoint);
    // set up the query
    renderer->procs.glQueryCounterEXT(timer->id, GL_TIMESTAMP_EXT);
    clock_gettime(CLOCK_MONOTONIC, &timer->cpu_end);
    const int64_t cpu_end_ns = timespec_to_nsec(&timer->cpu_end);
    if (renderer->gl_clock_synced_ns == 0 || cpu_end_ns - renderer->gl_clock_synced_ns > 1000000000) {
      GLint64 gl_now;
      renderer->procs.glGetInteger64vEXT(GL_TIMESTAMP_EXT, &gl_now);
      renderer->gl_clock_offset_ns = gl_now - cpu_end_ns;
      renderer->gl_clock_synced_ns = cpu_end_ns;
    }
    timer->gl_cpu_end = cpu_end_ns + renderer->gl_clock_offset_ns;
  }

  TRACY_FN(tracy_gpu_zone_end(&gpu_ctx); tracy_gpu_zone_end(&pass->frame_gpu_zone); gpu_zones_open = false;)

  if (renderer->render_thread != NULL) {
    struct fx_render_thread* thread = renderer->render_thread;
    // The probes of this pass wait on its render fence: a fence of their own would be a second submit to the GPU.
    if (pass->signal_timeline != NULL) {
      fx_render_thread_queue(
          thread, &(struct fx_submit_op){
                      .kind = FX_SUBMIT_TIMELINE, .timeline = pass->signal_timeline, .point = pass->signal_point}
      );
    } else if (pass->implicit_sync_target) {
      fx_render_thread_queue(
          thread, &(struct fx_submit_op){.kind = FX_SUBMIT_IMPLICIT, .buffer = pass->output_buffer->buffer}
      );
    } else {
      fx_render_thread_queue(thread, &(struct fx_submit_op){.kind = FX_SUBMIT_PROBE_FENCE});
      fx_render_thread_queue(thread, &(struct fx_submit_op){.kind = FX_SUBMIT_FLUSH});
    }
    if (renderer->defer_submits) {
      fx_render_thread_kick_later(thread);
      ok = true;
    } else {
      ok = fx_render_thread_sync(thread);
    }
    goto out;
  }

  if (pass->signal_timeline != NULL) {
    EGLSyncKHR sync = wlr_egl_create_sync(renderer->egl, -1);
    if (sync == EGL_NO_SYNC_KHR) {
      goto out;
    }

    int sync_file_fd = wlr_egl_dup_fence_fd(renderer->egl, sync);
    fx_backdrop_probes_attach_fence(renderer, sync);
    if (sync_file_fd < 0) {
      goto out;
    }

    ok = wlr_drm_syncobj_timeline_import_sync_file(pass->signal_timeline, pass->signal_point, sync_file_fd);
    close(sync_file_fd);
    if (!ok) {
      goto out;
    }
  } else if (pass->implicit_sync_target) {
    if (!sync_implicit_target(renderer, pass->output_buffer->buffer)) {
      struct timespec start, end;
      clock_gettime(CLOCK_MONOTONIC, &start);
      glFinish();
      clock_gettime(CLOCK_MONOTONIC, &end);
      fence_wait_ns += (uint64_t)(timespec_to_nsec(&end) - timespec_to_nsec(&start));
    }
  } else {
    fx_backdrop_probes_fence(renderer);
    glFlush();
  }

  ok = true;

out:
  animation_history_commit_updates(pass, ok);
  pass->output_buffer->effect_capture_valid = ok && pass->effect_capture_saved;
  if (!pass->effect_capture_saved) {
    fx_framebuffer_release_effect_capture(pass->output_buffer);
  }
  if (pass->output_buffers != NULL) {
    if (ok) {
      pass->output_buffers->blend_valid = true;
      if (pixman_region32_not_empty(&pass->updated_region)) {
        pass->output_buffers->blend_generation++;
        if (pass->output_buffers->blend_generation == 0) {
          pass->output_buffers->blend_generation++;
        }
      }
      pass->output_buffer->output_generation = pass->output_buffers->blend_generation;
    } else {
      pass->output_buffers->blend_valid = false;
      pass->output_buffer->output_generation = 0;
    }
  }
  if (pass->fx_offscreen_buffers != NULL && !pass->group_used) {
    fx_offscreen_buffers_clear_group(pass->fx_offscreen_buffers);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);

  pop_fx_debug(renderer);
  TRACY_FN(if (gpu_zones_open) {
    tracy_gpu_zone_end(&gpu_ctx);
    tracy_gpu_zone_end(&pass->frame_gpu_zone);
  })
  TRACY_ZONE_END;
  TRACY_GPU_ZONE_COLLECT(renderer);

  wlr_egl_restore_context(&pass->prev_ctx);

  wlr_drm_syncobj_timeline_unref(pass->signal_timeline);
  wlr_buffer_unlock(pass->output_buffer->buffer);
  wlr_color_transform_unref(pass->color_transform);

  pass->fx_offscreen_buffers = NULL;
  pixman_region32_fini(&pass->blur_padding_region);
  pixman_region32_fini(&pass->updated_region);

  free(pass);

  return ok;
}

static void
render_pass_add_texture(struct wlr_render_pass* wlr_pass, const struct wlr_render_texture_options* options) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(wlr_pass);
  const struct fx_render_texture_options fx_options = fx_render_texture_options_default(options);
  // Re-use fx function but with default options
  // TODO: Simplified version?
  fx_render_pass_add_texture(pass, &fx_options);
}

static void render_pass_add_rect(struct wlr_render_pass* wlr_pass, const struct wlr_render_rect_options* options) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(wlr_pass);
  const struct fx_render_rect_options fx_options = fx_render_rect_options_default(options);
  // Re-use fx function but with default options
  // TODO: Simplified version?
  fx_render_pass_add_rect(pass, &fx_options);
}

static const struct wlr_render_pass_impl render_pass_impl = {
    .submit = render_pass_submit,
    .add_texture = render_pass_add_texture,
    .add_rect = render_pass_add_rect,
};

///
/// FX pass functions
///

// Initialize the stenciling work. Returns false when the pass target has no
// stencil buffer, in which case no mask is active and stencil_mask_close and
// stencil_mask_fini must be skipped.
// Clears the stencil only inside box: the mask writes only there, so the rest stays 0. A full-target clear per masked
// node is a slow stencil clear on Intel. The projection is FLIPPED_180, so buffer coordinates are scissor coordinates.
static void stencil_clear_box(const struct wlr_box* box) {
  glEnable(GL_SCISSOR_TEST);
  glScissor(box->x, box->y, box->width, box->height);
  glClearStencil(0);
  glClear(GL_STENCIL_BUFFER_BIT);
  glDisable(GL_SCISSOR_TEST);
}

static bool stencil_mask_init(struct fx_gles_render_pass* pass, const struct wlr_box* box) {
  if (!fx_framebuffer_ensure_stencil(pass->buffer)) {
    return false;
  }
  stencil_clear_box(box);
  glEnable(GL_STENCIL_TEST);

  glStencilFunc(GL_ALWAYS, 1, 0xFF);
  glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
  // Disable writing to color buffer
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  return true;
}

// Close the mask
static void stencil_mask_close(bool draw_inside_mask) {
  // Reenable writing to color buffer
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  if (draw_inside_mask) {
    glStencilFunc(GL_EQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    return;
  }
  glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
  glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
}

// Finish stenciling and clear the buffer
static void stencil_mask_fini(const struct wlr_box* box) {
  stencil_clear_box(box);
  glDisable(GL_STENCIL_TEST);
}

static void render(const struct wlr_box* box, const pixman_region32_t* clip, GLint attrib) {
  pixman_region32_t region;
  pixman_region32_init_rect(&region, box->x, box->y, box->width, box->height);

  if (clip) {
    pixman_region32_intersect(&region, &region, clip);
  }

  int rects_len;
  const pixman_box32_t* rects = pixman_region32_rectangles(&region, &rects_len);
  if (rects_len == 0) {
    pixman_region32_fini(&region);
    return;
  }

  glEnableVertexAttribArray(attrib);

  for (int i = 0; i < rects_len;) {
    int batch = rects_len - i < MAX_QUADS ? rects_len - i : MAX_QUADS;
    int batch_end = batch + i;

    size_t vert_index = 0;
    GLfloat verts[MAX_QUADS * 6 * 2];
    for (; i < batch_end; i++) {
      const pixman_box32_t* rect = &rects[i];

      verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
    }

    glVertexAttribPointer(attrib, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glDrawArrays(GL_TRIANGLES, 0, batch * 6);
  }

  glDisableVertexAttribArray(attrib);

  pixman_region32_fini(&region);
}

static void set_proj_matrix(GLint loc, const float proj[9], const struct wlr_box* box) {
  float gl_matrix[9];
  wlr_matrix_identity(gl_matrix);
  wlr_matrix_translate(gl_matrix, box->x, box->y);
  wlr_matrix_scale(gl_matrix, box->width, box->height);
  wlr_matrix_multiply(gl_matrix, proj, gl_matrix);
  glUniformMatrix3fv(loc, 1, GL_FALSE, gl_matrix);
}

static void make_tex_matrix(float tex_matrix[9], enum wl_output_transform trans, const struct wlr_fbox* box) {
  wlr_matrix_identity(tex_matrix);
  wlr_matrix_translate(tex_matrix, box->x, box->y);
  wlr_matrix_scale(tex_matrix, box->width, box->height);
  wlr_matrix_translate(tex_matrix, .5, .5);

  // since textures have a different origin point we have to transform
  // differently if we are rotating
  if (trans & WL_OUTPUT_TRANSFORM_90) {
    wlr_matrix_transform(tex_matrix, wlr_output_transform_invert(trans));
  } else {
    wlr_matrix_transform(tex_matrix, trans);
  }
  wlr_matrix_translate(tex_matrix, -.5, -.5);
}

static void set_tex_matrix(GLint loc, enum wl_output_transform trans, const struct wlr_fbox* box) {
  float tex_matrix[9];
  make_tex_matrix(tex_matrix, trans, box);
  glUniformMatrix3fv(loc, 1, GL_FALSE, tex_matrix);
}

static bool push_capture(struct fx_gles_render_pass* pass, const struct wlr_box* box, bool group) {
  if (pass->fx_offscreen_buffers == NULL
      || pass->animation_depth == FX_ANIMATION_DEPTH
      || (group && pass->group_depth != 0)
      || pass->buffer->renderer->fail_animation_capture_for_test) {
    pass->animation_failed = true;
    return false;
  }
  struct fx_target_buffers* buffers = group ? &pass->fx_offscreen_buffers->group : target_buffers(pass);
  const int width = box->width, height = box->height;
  struct fx_framebuffer* target =
      ensure_offscreen_buffer_size(pass, &buffers->animation_buffers[pass->animation_depth], true, width, height);
  if (target == NULL) {
    return false;
  }
  struct wlr_texture* texture = fx_texture_from_buffer(&target->renderer->wlr_renderer, target->buffer);
  if (texture == NULL || fx_get_texture(texture)->target != GL_TEXTURE_2D) {
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    fx_framebuffer_bind(pass->buffer);
    pass->animation_failed = true;
    wlr_log(WLR_ERROR, "Cannot sample animation target; using normal presentation");
    return false;
  }
  pass->animation_textures[pass->animation_depth] = texture;
  pass->animation_parents[pass->animation_depth] = pass->buffer;
  pass->animation_suppress[pass->animation_depth] = pass->suppress_updated;
  pass->animation_boxes[pass->animation_depth] = *box;
  pass->animation_depth++;
  if (group) {
    pass->group_depth = pass->animation_depth;
    pass->group_used = true;
  }
  pass->buffer = target;
  pass->suppress_updated = true;
  fx_framebuffer_bind(target);
  matrix_projection(pass->projection_matrix, width, height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  glViewport(0, 0, width, height);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0, 0, 0, 0);
  glClear(GL_COLOR_BUFFER_BIT);
  return true;
}

bool fx_render_pass_begin_capture(struct fx_gles_render_pass* pass, const struct wlr_box* box) {
  return push_capture(pass, box, true);
}

bool fx_render_pass_begin_animation(struct fx_gles_render_pass* pass) {
  const struct wlr_box box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height};
  return push_capture(pass, &box, false);
}

bool fx_render_pass_begin_isolation(struct fx_gles_render_pass* pass) {
  if (pass->isolation_depth != 0 || !fx_render_pass_begin_animation(pass)) {
    pass->animation_failed = true;
    return false;
  }
  pass->isolation_depth = pass->animation_depth;
  return true;
}

// Buffer pixels per logical pixel. Summing both sides keeps the ratio when a
// 90 or 270 degree output swaps the buffer box's width and height.
static float animation_box_scale(const struct wlr_box* box, const struct wlr_box* logical_box) {
  const int buffer = box->width + box->height;
  const int logical = logical_box->width + logical_box->height;
  return buffer > 0 && logical > 0 ? (float)buffer / logical : 1.0f;
}

// Grows the node boxes by `expand` logical pixels on every side. The buffer box
// scales by the box's own scale so a fractional output keeps whole pixels.
static void expand_animation_boxes(struct wlr_box* box, struct wlr_box* logical_box, int expand) {
  if (expand <= 0) {
    return;
  }
  const float scale = animation_box_scale(box, logical_box);
  const int buffer_expand = (int)ceilf(expand * scale);
  box->x -= buffer_expand;
  box->y -= buffer_expand;
  box->width += 2 * buffer_expand;
  box->height += 2 * buffer_expand;
  logical_box->x -= expand;
  logical_box->y -= expand;
  logical_box->width += 2 * expand;
  logical_box->height += 2 * expand;
}

static void draw_animation_texture(
    struct fx_gles_render_pass* pass, struct wlr_texture* wlr_texture, struct fx_effect_shader* shader,
    const struct fx_animation_parameters* parameters, const struct wlr_box* box, const struct wlr_box* source_box,
    const struct wlr_box* logical_box, int expand, const struct fx_effect_geometry* geometry,
    const float* corner_radius, const float* pointer, const struct fx_cursor_path* pointer_path, const float* audio,
    enum wl_output_transform transform, const pixman_region32_t* clip, struct wlr_texture* previous_texture,
    const struct wlr_box* previous_source_box, const float projection[9], bool blend, bool mark_updated
) {
  TRACY_BOTH_ZONES_START(pass->buffer->renderer);
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  glUseProgram(shader->program);
  fx_effect_shader_bind_parameters(shader, parameters);
  static const float silent_audio[FX_AUDIO_VALUES] = {0};
  const float* audio_input = audio != NULL ? audio : silent_audio;
  if (shader->audio_tex >= 0) {
    struct fx_offscreen_buffers* output = pass->fx_offscreen_buffers;
    if (output == NULL) {
      pass->animation_failed = true;
      TRACY_BOTH_ZONES_END;
      return;
    }
    uint8_t bands[FX_AUDIO_BANDS];
    for (unsigned i = 0; i < FX_AUDIO_BANDS; i++) {
      bands[i] = (uint8_t)lroundf(fminf(1.0f, fmaxf(0.0f, audio_input[i])) * 255.0f);
    }
    glActiveTexture(GL_TEXTURE3);
    if (output->audio_texture == 0) {
      glGenTextures(1, &output->audio_texture);
      glBindTexture(GL_TEXTURE_2D, output->audio_texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, FX_AUDIO_BANDS, 1, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, bands);
    } else {
      glBindTexture(GL_TEXTURE_2D, output->audio_texture);
      if (memcmp(output->audio_bands, bands, sizeof(bands)) != 0) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, FX_AUDIO_BANDS, 1, GL_LUMINANCE, GL_UNSIGNED_BYTE, bands);
      }
    }
    memcpy(output->audio_bands, bands, sizeof(bands));
    glUniform1i(shader->audio_tex, 3);
  }
  fx_effect_shader_bind_uniform_data(
      shader, "andromeda_audio_ready", FX_UNIFORM_FLOAT, 1, &audio_input[FX_AUDIO_BANDS], sizeof(*audio_input)
  );
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture->tex);
  const GLint filter =
      pass->has_color_transform && !pass->buffer->renderer->exts.half_float_linear ? GL_NEAREST : GL_LINEAR;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glUniform1i(shader->tex, 0);
  if (shader->incoming_tex >= 0) {
    struct wlr_texture* incoming = pass->workspace_incoming != NULL ? pass->workspace_incoming : wlr_texture;
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(incoming)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->incoming_tex, 2);
    glActiveTexture(GL_TEXTURE0);
  }
  glUniform1f(shader->progress, parameters->progress);
  glUniform1f(shader->linear_progress, parameters->linear_progress);
  glUniform1f(shader->direction, parameters->direction);
  const float effect_scale = parameters->scale > 0.0f ? parameters->scale : 1.0f;
  glUniform2f(shader->size, logical_box->width / effect_scale, logical_box->height / effect_scale);
  glUniform2f(
      shader->expand, logical_box->width > 0 ? (float)expand / logical_box->width : 0.0f,
      logical_box->height > 0 ? (float)expand / logical_box->height : 0.0f
  );
  // Uniforms persist on a shared program, so a draw without geometry binds no hole.
  if (shader->kind == FX_EFFECT_BORDER) {
    static const struct fx_effect_geometry no_hole = {0};
    const struct fx_effect_geometry* border = geometry != NULL ? geometry : &no_hole;
    struct fx_uniform hole = {.name = "andromeda_border_hole", .type = FX_UNIFORM_VEC4, .count = 1};
    hole.floats[0] = logical_box->width > 0 ? (float)border->hole.x / logical_box->width : 0;
    hole.floats[1] = logical_box->height > 0 ? (float)border->hole.y / logical_box->height : 0;
    hole.floats[2] = logical_box->width > 0 ? (float)border->hole.width / logical_box->width : 0;
    hole.floats[3] = logical_box->height > 0 ? (float)border->hole.height / logical_box->height : 0;
    fx_effect_shader_bind_uniform(shader, &hole);
    struct fx_uniform radius = {.name = "andromeda_border_radius", .type = FX_UNIFORM_VEC4, .count = 1};
    for (unsigned i = 0; i < 4; i++) {
      radius.floats[i] = border->radius[i] / effect_scale;
    }
    fx_effect_shader_bind_uniform(shader, &radius);
  }
  if (shader->kind == FX_EFFECT_WINDOW || shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform corners = {.name = "andromeda_corner_radius", .type = FX_UNIFORM_VEC4, .count = 1};
    if (corner_radius != NULL) {
      for (unsigned i = 0; i < 4; i++) {
        corners.floats[i] = corner_radius[i] / effect_scale;
      }
    }
    fx_effect_shader_bind_uniform(shader, &corners);
  }
  if (shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform at = {.name = "andromeda_pointer", .type = FX_UNIFORM_VEC2, .count = 1};
    if (pointer != NULL) {
      memcpy(at.floats, pointer, 2 * sizeof(*pointer));
    }
    fx_effect_shader_bind_uniform(shader, &at);
    if (pointer_path != NULL && pointer_path->count > 0) {
      fx_effect_shader_bind_uniform_data(
          shader, "andromeda_pointer_path", FX_UNIFORM_VEC4, pointer_path->count, pointer_path->points,
          sizeof(pointer_path->points)
      );
    }
  }
  glUniform1f(shader->scale, animation_box_scale(box, logical_box) * effect_scale);
  glUniform4fv(shader->random_seed, 1, parameters->random_seed);
  const struct wlr_fbox unit = {.width = 1, .height = 1};
  float uv_matrix[9], inverse[9], sample_matrix[9];
  make_tex_matrix(uv_matrix, transform, &unit);
  matrix_invert(inverse, uv_matrix);
  wlr_matrix_identity(sample_matrix);
  wlr_matrix_translate(
      sample_matrix, (float)source_box->x / wlr_texture->width, (float)source_box->y / wlr_texture->height
  );
  wlr_matrix_scale(
      sample_matrix, (float)source_box->width / wlr_texture->width, (float)source_box->height / wlr_texture->height
  );
  wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
  glUniformMatrix3fv(shader->tex_proj, 1, GL_FALSE, uv_matrix);
  glUniformMatrix3fv(shader->sample_matrix, 1, GL_FALSE, sample_matrix);
  if (shader->previous_tex >= 0) {
    if (previous_texture == NULL || previous_source_box == NULL) {
      previous_texture = wlr_texture;
      previous_source_box = source_box;
    }
    struct fx_texture* previous = fx_get_texture(previous_texture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, previous->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->previous_tex, 1);
    wlr_matrix_identity(sample_matrix);
    wlr_matrix_translate(
        sample_matrix, (float)previous_source_box->x / previous_texture->width,
        (float)previous_source_box->y / previous_texture->height
    );
    wlr_matrix_scale(
        sample_matrix, (float)previous_source_box->width / previous_texture->width,
        (float)previous_source_box->height / previous_texture->height
    );
    wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
    glUniformMatrix3fv(shader->previous_sample_matrix, 1, GL_FALSE, sample_matrix);
    glActiveTexture(GL_TEXTURE0);
  }
  set_proj_matrix(shader->proj, projection, box);
  if (blend) {
    glEnable(GL_BLEND);
  } else {
    glDisable(GL_BLEND);
  }
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_STENCIL_TEST);
  if (mark_updated) {
    render_pass_mark_updated(pass, box, clip);
  }
  render(box, clip, shader->position);
  if (shader->audio_tex >= 0) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  if (shader->incoming_tex >= 0) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  if (shader->previous_tex >= 0) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  TRACY_BOTH_ZONES_END;
}

static struct wlr_texture* pop_animation_capture(struct fx_gles_render_pass* pass) {
  assert(pass->animation_depth > 0);
  pass->animation_depth--;
  if (pass->animation_depth < pass->group_depth) {
    pass->group_depth = 0;
  }
  pass->buffer = pass->animation_parents[pass->animation_depth];
  pass->suppress_updated = pass->animation_suppress[pass->animation_depth];
  fx_framebuffer_bind(pass->buffer);
  const int width = pass->buffer->buffer->width, height = pass->buffer->buffer->height;
  matrix_projection(pass->projection_matrix, width, height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  glViewport(0, 0, width, height);
  return pass->animation_textures[pass->animation_depth];
}

void fx_render_pass_cancel_isolation(struct fx_gles_render_pass* pass) {
  assert(pass->isolation_depth == pass->animation_depth);
  wlr_texture_destroy(pop_animation_capture(pass));
  pass->isolation_depth = 0;
  pass->isolation_content = false;
}

void fx_render_pass_end_capture(
    struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip
) {
  struct wlr_texture* texture = pop_animation_capture(pass);
  const struct fx_render_texture_options options = {
      .base = {
          .texture = texture,
          .dst_box = *box,
          .clip = clip,
          .filter_mode = WLR_SCALE_FILTER_NEAREST,
          .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
          .transfer_function = pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : 0,
      },
  };
  fx_render_pass_add_texture(pass, &options);
  wlr_texture_destroy(texture);
}

static bool ensure_light_program(struct fx_renderer* renderer) {
  if (renderer->effect_light_attempted) {
    return renderer->effect_light_program != 0;
  }
  renderer->effect_light_attempted = true;
  renderer->effect_light_program = link_program(effect_light_frag_src);
  release_shader_compiler();
  if (renderer->effect_light_program == 0) {
    return false;
  }
  GLuint p = renderer->effect_light_program;
  renderer->effect_light_proj = glGetUniformLocation(p, "proj");
  renderer->effect_light_tex_proj = glGetUniformLocation(p, "tex_proj");
  renderer->effect_light_pos = glGetAttribLocation(p, "pos");
  renderer->effect_light_tex = glGetUniformLocation(p, "tex");
  renderer->effect_light_gain = glGetUniformLocation(p, "gain");
  renderer->effect_light_linear = glGetUniformLocation(p, "linear");
  renderer->effect_light_emission = glGetUniformLocation(p, "emission");
  renderer->effect_light_source_linear = glGetUniformLocation(p, "source_linear");
  renderer->effect_light_threshold = glGetUniformLocation(p, "threshold");
  renderer->effect_light_source_region = glGetUniformLocation(p, "source_region");
  return true;
}

// A half float target that is not renderable is retried as RGBA8, and `type`
// stays RGBA8 for the targets after it.
static bool light_target_init(GLuint* texture, GLuint* framebuffer, int width, int height, GLenum* type) {
  while (true) {
    glGenTextures(1, texture);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, *type, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, *framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
      return true;
    }
    if (*type != GL_HALF_FLOAT_OES) {
      return false;
    }
    glDeleteFramebuffers(1, framebuffer);
    glDeleteTextures(1, texture);
    *framebuffer = *texture = 0;
    *type = GL_UNSIGNED_BYTE;
  }
}

static void light_cache_forget(struct fx_effect_light_cache* cache) {
  memset(cache->framebuffers, 0, sizeof(cache->framebuffers));
  memset(cache->textures, 0, sizeof(cache->textures));
  cache->emission_framebuffer = cache->emission_texture = 0;
  cache->emission_width = cache->emission_height = 0;
  cache->valid = false;
  cache->failed = false;
}

static void light_cache_release(struct fx_effect_light_cache* cache) {
  fx_renderer_delete_gl(cache->renderer, FX_GL_FRAMEBUFFER, cache->emission_framebuffer);
  fx_renderer_delete_gl(cache->renderer, FX_GL_TEXTURE, cache->emission_texture);
  for (int i = 0; i <= FX_LIGHT_LEVELS; i++) {
    fx_renderer_delete_gl(cache->renderer, FX_GL_FRAMEBUFFER, cache->framebuffers[i]);
    fx_renderer_delete_gl(cache->renderer, FX_GL_TEXTURE, cache->textures[i]);
  }
  light_cache_forget(cache);
}

// Releases the GL objects in the renderer's context and stops tracking the renderer.
static void light_cache_detach(struct fx_effect_light_cache* cache) {
  light_cache_release(cache);
  wl_list_remove(&cache->renderer_destroy.link);
  cache->renderer = NULL;
}

// The renderer's context is still alive while its destroy signal runs.
static void light_cache_renderer_destroy(struct wl_listener* listener, void* data) {
  struct fx_effect_light_cache* cache = wl_container_of(listener, cache, renderer_destroy);
  light_cache_detach(cache);
}

struct fx_effect_light_cache* fx_effect_light_cache_create(struct fx_renderer* renderer) {
  struct fx_effect_light_cache* cache = calloc(1, sizeof(*cache));
  if (cache == NULL) {
    return NULL;
  }
  cache->renderer = renderer;
  cache->renderer_destroy.notify = light_cache_renderer_destroy;
  wl_signal_add(&renderer->wlr_renderer.events.destroy, &cache->renderer_destroy);
  return cache;
}

void fx_effect_light_cache_destroy(struct fx_effect_light_cache* cache) {
  if (cache == NULL) {
    return;
  }
  if (cache->renderer != NULL) {
    light_cache_detach(cache);
  }
  free(cache);
}

// Allocates (or reuses) the emission texture and pyramid for a drawn box of
// `width` x `height` buffer pixels with `margin` around it. Half float when the
// renderer can filter it, so screen-blended light does not band. A failed
// allocation is not retried until the size changes.
static bool
light_cache_prepare(struct fx_effect_light_cache* cache, int width, int height, int margin, float spread_px) {
  const int full_width = width + 2 * margin;
  const int full_height = height + 2 * margin;
  const float radius = spread_px * 0.5f;
  int levels = (int)ceilf(log2f(radius / 3 + 1));
  levels = levels < 1 ? 1 : (levels > FX_LIGHT_LEVELS ? FX_LIGHT_LEVELS : levels);
  if (cache->emission_width == width
      && cache->emission_height == height
      && cache->margin == margin
      && cache->levels == levels) {
    return !cache->failed;
  }
  light_cache_release(cache);
  cache->emission_width = width;
  cache->emission_height = height;
  cache->margin = margin;
  cache->levels = levels;
  GLenum type = cache->renderer->exts.OES_texture_half_float_linear ? GL_HALF_FLOAT_OES : GL_UNSIGNED_BYTE;
  bool ok = light_target_init(&cache->emission_texture, &cache->emission_framebuffer, width, height, &type);
  const int w = (full_width + 1) / 2, h = (full_height + 1) / 2;
  for (int i = 0; ok && i <= levels; i++) {
    cache->widths[i] = (w + (1 << i) - 1) >> i;
    cache->heights[i] = (h + (1 << i) - 1) >> i;
    if (cache->widths[i] < 1) {
      cache->widths[i] = 1;
    }
    if (cache->heights[i] < 1) {
      cache->heights[i] = 1;
    }
    ok = light_target_init(&cache->textures[i], &cache->framebuffers[i], cache->widths[i], cache->heights[i], &type);
  }
  cache->failed = !ok;
  if (!ok) {
    wlr_log(WLR_ERROR, "Cannot allocate effect light buffers; keeping the plain border");
  }
  return ok;
}

static void light_blur(
    struct fx_effect_light_cache* cache, int source, int target, struct blur_shader* shader, float offset, bool down
) {
  glBindFramebuffer(GL_FRAMEBUFFER, cache->framebuffers[target]);
  glViewport(0, 0, cache->widths[target], cache->heights[target]);
  glUseProgram(shader->program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, cache->textures[source]);
  glUniform1i(shader->tex, 0);
  glUniform1f(shader->radius, offset);
  if (!down) {
    glUniform1i(shader->single_tap, false);
  }
  const float ws = cache->widths[source], hs = cache->heights[source];
  glUniform2f(shader->halfpixel, 0.5f / ws, 0.5f / hs);
  glUniform4f(shader->sample_bounds, 0.5f / ws, 0.5f / hs, 1 - 0.5f / ws, 1 - 0.5f / hs);
  float projection[9];
  matrix_projection(projection, cache->widths[target], cache->heights[target], WL_OUTPUT_TRANSFORM_FLIPPED_180);
  const struct wlr_box box = {.width = cache->widths[target], .height = cache->heights[target]};
  set_proj_matrix(shader->proj, projection, &box);
  glUniform2f(shader->level_scale, 1.0f, 1.0f);
  const struct wlr_fbox uv = {.width = 1, .height = 1};
  set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &uv);
  render(&box, NULL, shader->pos_attrib);
}

// The pass sdr_tf when the pass works in linear light, or 0 (no transfer
// function) when its target holds encoded values.
static enum wlr_color_transfer_function linear_sdr_tf(const struct fx_gles_render_pass* pass) {
  return pass->has_color_transform ? pass->sdr_tf : 0;
}

// blur2.frag's brightness * contrast * saturation matrices as one column-major mat4; identity for NULL.
static void blur_grade_matrix(const struct blur_data* grade, float m[16]) {
  memset(m, 0, 16 * sizeof(float));
  m[15] = 1.0f;
  if (grade == NULL) {
    m[0] = m[5] = m[10] = 1.0f;
    return;
  }
  const float s = grade->saturation;
  const float c = grade->contrast;
  const float lum[3] = {0.3086f * (1.0f - s), 0.6094f * (1.0f - s), 0.0820f * (1.0f - s)};
  for (int col = 0; col < 3; ++col) {
    for (int row = 0; row < 3; ++row) {
      m[col * 4 + row] = c * (lum[col] + (row == col ? s : 0.0f));
    }
  }
  const float offset = (1.0f - c) / 2.0f + grade->brightness - 1.0f;
  m[12] = m[13] = m[14] = offset;
}

// Renders the slot's program a second time into the emission texture, then
// thresholds it into level 0 and blurs the pyramid. Restores the pass target.
static void emit_light(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, struct wlr_texture* texture,
    const struct wlr_box* source_box, struct wlr_texture* previous_texture, const struct wlr_box* previous_box,
    const struct wlr_box* box, const struct wlr_box* logical_box, const struct fx_effect_geometry* geometry
) {
  struct fx_effect_light_cache* cache = composite->light;
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct fx_effect_light* light = &composite->parameters->light;
  if (cache->renderer != renderer || !ensure_light_program(renderer) || box->width <= 0 || box->height <= 0) {
    return;
  }
  const float scale = animation_box_scale(box, logical_box);
  const float spread_px = light->spread * scale;
  // The proxy's logical margin in buffer px, so the pyramid and the proxy cover one rectangle.
  const int margin = (int)ceilf(ceilf(light->spread * 2 + 8) * scale);
  if (!light_cache_prepare(cache, box->width, box->height, margin, spread_px)) {
    fx_framebuffer_bind(pass->buffer);
    return;
  }
  // 1. Program into the emission texture, unblended, no history write.
  glBindFramebuffer(GL_FRAMEBUFFER, cache->emission_framebuffer);
  glViewport(0, 0, box->width, box->height);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0, 0, 0, 0);
  glClear(GL_COLOR_BUFFER_BIT);
  float projection[9];
  matrix_projection(projection, box->width, box->height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  const struct wlr_box local = {.width = box->width, .height = box->height};
  draw_animation_texture(
      pass, texture, composite->shader, composite->parameters, &local, source_box, logical_box, composite->expand,
      geometry, composite->corner_radius, composite->pointer, composite->pointer_path, composite->audio,
      composite->transform, NULL, previous_texture, previous_box, projection, false, false
  );
  // 2. Threshold into level 0 (half resolution, margin around).
  glBindFramebuffer(GL_FRAMEBUFFER, cache->framebuffers[0]);
  glViewport(0, 0, cache->widths[0], cache->heights[0]);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(renderer->effect_light_program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, cache->emission_texture);
  glUniform1i(renderer->effect_light_tex, 0);
  glUniform1i(renderer->effect_light_emission, true);
  glUniform1i(renderer->effect_light_source_linear, linear_sdr_tf(pass));
  glUniform1f(renderer->effect_light_threshold, light->threshold);
  const float full_w = box->width + 2.0f * margin, full_h = box->height + 2.0f * margin;
  glUniform4f(
      renderer->effect_light_source_region, margin / full_w, margin / full_h, box->width / full_w, box->height / full_h
  );
  float level_projection[9];
  matrix_projection(level_projection, cache->widths[0], cache->heights[0], WL_OUTPUT_TRANSFORM_FLIPPED_180);
  const struct wlr_box level = {.width = cache->widths[0], .height = cache->heights[0]};
  set_proj_matrix(renderer->effect_light_proj, level_projection, &level);
  const struct wlr_fbox unit = {.width = 1, .height = 1};
  set_tex_matrix(renderer->effect_light_tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &unit);
  glDisable(GL_BLEND);
  render(&level, NULL, renderer->effect_light_pos);
  // 3. Kawase down then up.
  const float offset = (spread_px * 0.5f) / (3 * ((1 << cache->levels) - 1));
  for (int i = 1; i <= cache->levels; i++) {
    light_blur(cache, i - 1, i, &renderer->shaders.blur1, offset, true);
  }
  for (int i = cache->levels; i > 0; i--) {
    light_blur(cache, i, i - 1, &renderer->shaders.blur2, offset, false);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  cache->valid = true;
  glEnable(GL_BLEND);
  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
}

void fx_render_pass_add_effect_light(
    struct fx_gles_render_pass* pass, struct fx_effect_light_cache* cache, const struct fx_effect_light* light,
    const struct wlr_box* box, const pixman_region32_t* clip
) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  if (cache == NULL || !cache->valid || cache->renderer != renderer || !ensure_light_program(renderer)) {
    return;
  }
  glUseProgram(renderer->effect_light_program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, cache->textures[0]);
  glUniform1i(renderer->effect_light_tex, 0);
  glUniform1i(renderer->effect_light_emission, false);
  glUniform1f(renderer->effect_light_gain, light->intensity);
  glUniform1i(renderer->effect_light_linear, linear_sdr_tf(pass));
  set_proj_matrix(renderer->effect_light_proj, pass->projection_matrix, box);
  const struct wlr_fbox uv = {.width = 1, .height = 1};
  set_tex_matrix(renderer->effect_light_tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &uv);
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);
  render_pass_mark_updated(pass, box, clip);
  render(box, clip, renderer->effect_light_pos);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glBindTexture(GL_TEXTURE_2D, 0);
}

// Draws `texture` through the composite's program over `composite->box`, the
// drawn box. `source_box` is the region of `texture` that maps onto it.
static void effect_composite(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, struct wlr_texture* texture,
    const struct wlr_box* source_box
) {
  struct fx_effect_shader* shader = composite->shader;
  const struct fx_animation_parameters* parameters = composite->parameters;
  const enum wl_output_transform transform = composite->transform;
  const pixman_region32_t* capture_clip = composite->capture_clip;
  const pixman_region32_t* output_clip = composite->output_clip;
  const int expand = composite->expand;
  const bool update_history = composite->update_history;
  const float* corner_radius = composite->corner_radius;
  const struct wlr_box* box = &composite->box;
  const struct wlr_box* logical_box = &composite->logical_box;
  // The hole is relative to the node box; the drawn box grew by `expand`.
  struct fx_effect_geometry shifted;
  const struct fx_effect_geometry* geometry = NULL;
  if (composite->geometry != NULL) {
    shifted = *composite->geometry;
    shifted.hole.x += expand;
    shifted.hole.y += expand;
    geometry = &shifted;
  }
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_animation_output_history* output_history = NULL;
  struct wlr_texture* previous_texture = NULL;
  struct wlr_box previous_box = {0};
  const uint32_t format = offscreen_buffer_format(pass, true);
  if (shader->previous_tex >= 0 && composite->history != NULL && composite->output != NULL) {
    output_history =
        animation_history_get_output(composite->history, composite->output, renderer, composite->role, update_history);
    if (output_history != NULL && update_history && !animation_history_matches(output_history, format, transform)) {
      animation_history_set_format(output_history, format, transform);
    }
    if (output_history != NULL
        && output_history->valid
        && animation_history_matches(output_history, format, transform)) {
      struct fx_framebuffer* previous = output_history->buffers[output_history->previous];
      previous_texture = fx_texture_from_buffer(&renderer->wlr_renderer, previous->buffer);
      if (previous_texture != NULL && fx_get_texture(previous_texture)->target == GL_TEXTURE_2D) {
        previous_box = (struct wlr_box){
            .width = previous_texture->width,
            .height = previous_texture->height,
        };
      } else {
        if (previous_texture != NULL) {
          wlr_texture_destroy(previous_texture);
        }
        previous_texture = NULL;
      }
    }
  }
  if (output_history != NULL
      && update_history
      && !output_history->allocation_failed
      && box->width > 0
      && box->height > 0
      && pass->fx_offscreen_buffers != NULL
      && pass->fx_offscreen_buffers->allocator != NULL) {
    const unsigned write = output_history->valid ? output_history->previous ^ 1 : 0;
    bool failed = false;
    fx_framebuffer_get_or_create_custom(
        renderer, pass->fx_offscreen_buffers->allocator, box->width, box->height, format,
        &output_history->buffers[write], &failed
    );
    output_history->allocation_failed = failed;
    fx_framebuffer_bind(pass->buffer);
    struct fx_framebuffer* result = output_history->buffers[write];
    struct wlr_texture* result_texture =
        !failed && result != NULL ? fx_texture_from_buffer(&renderer->wlr_renderer, result->buffer) : NULL;
    if (result_texture != NULL && fx_get_texture(result_texture)->target == GL_TEXTURE_2D) {
      if (!animation_history_queue_update(pass, output_history, write)) {
        pass->animation_failed = true;
        wlr_texture_destroy(result_texture);
        goto fallback;
      }
      fx_framebuffer_bind(result);
      glViewport(0, 0, box->width, box->height);
      glDisable(GL_SCISSOR_TEST);
      glClearColor(0, 0, 0, 0);
      glClear(GL_COLOR_BUFFER_BIT);
      float history_projection[9];
      matrix_projection(history_projection, box->width, box->height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
      const struct wlr_box history_box = {
          .width = box->width,
          .height = box->height,
      };
      pixman_region32_t history_clip;
      const pixman_region32_t* history_clip_ptr = NULL;
      if (capture_clip != NULL) {
        pixman_region32_init(&history_clip);
        pixman_region32_copy(&history_clip, capture_clip);
        pixman_region32_translate(&history_clip, -box->x, -box->y);
        pixman_region32_intersect_rect(&history_clip, &history_clip, 0, 0, box->width, box->height);
        history_clip_ptr = &history_clip;
      }
      draw_animation_texture(
          pass, texture, shader, parameters, &history_box, source_box, logical_box, expand, geometry, corner_radius,
          composite->pointer, composite->pointer_path, composite->audio, transform, history_clip_ptr, previous_texture,
          previous_texture != NULL ? &previous_box : NULL, history_projection, false, false
      );
      if (history_clip_ptr != NULL) {
        pixman_region32_fini(&history_clip);
      }
      fx_framebuffer_bind(pass->buffer);
      glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
      struct fx_render_texture_options result_options = {
          .base = {
              .texture = result_texture,
              .dst_box = *box,
              .clip = output_clip,
              .filter_mode = WLR_SCALE_FILTER_NEAREST,
              .blend_mode = composite->replace ? WLR_RENDER_BLEND_MODE_NONE : WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
              .transfer_function = pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : 0,
          },
      };
      fx_render_pass_add_texture(pass, &result_options);
      wlr_texture_destroy(result_texture);
      if (composite->light != NULL) {
        emit_light(
            pass, composite, texture, source_box, previous_texture, previous_texture != NULL ? &previous_box : NULL,
            box, logical_box, geometry
        );
      }
      if (previous_texture != NULL) {
        wlr_texture_destroy(previous_texture);
      }
      return;
    }
    if (result_texture != NULL) {
      wlr_texture_destroy(result_texture);
    }
    pass->animation_failed = true;
    if (!failed) {
      output_history->allocation_failed = true;
    }
  }
fallback:
  draw_animation_texture(
      pass, texture, shader, parameters, box, source_box, logical_box, expand, geometry, corner_radius,
      composite->pointer, composite->pointer_path, composite->audio, transform, output_clip, previous_texture,
      previous_texture != NULL ? &previous_box : NULL, pass->projection_matrix, !composite->replace, true
  );
  if (composite->light != NULL) {
    emit_light(
        pass, composite, texture, source_box, previous_texture, previous_texture != NULL ? &previous_box : NULL, box,
        logical_box, geometry
    );
  }
  if (previous_texture != NULL) {
    wlr_texture_destroy(previous_texture);
  }
}

void fx_render_pass_end_workspace(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  struct wlr_texture* incoming = pop_animation_capture(pass);
  struct wlr_texture* outgoing = pop_animation_capture(pass);
  pass->workspace_incoming = incoming;
  effect_composite(pass, composite, outgoing, &composite->box);
  pass->workspace_incoming = NULL;
  wlr_texture_destroy(outgoing);
  wlr_texture_destroy(incoming);
}

void fx_render_pass_end_effect(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  struct fx_effect_composite drawn = *composite;
  expand_animation_boxes(&drawn.box, &drawn.logical_box, composite->expand);
  struct wlr_texture* texture = pop_animation_capture(pass);
  if (pass->isolation_content && pass->animation_depth == pass->isolation_depth) {
    fx_render_pass_cancel_isolation(pass);
  }
  effect_composite(pass, &drawn, texture, &drawn.box);
  wlr_texture_destroy(texture);
}

void fx_render_pass_effect_in_place(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  if (pass->fx_offscreen_buffers == NULL) {
    return;
  }
  // andromeda_mask rounds andromeda_size, so the drawn box is the node box.
  struct fx_effect_composite in_place = *composite;
  in_place.expand = 0;
  in_place.replace = true;
  const struct wlr_box target_box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height};
  struct wlr_box visible;
  if (!wlr_box_intersection(&visible, &in_place.box, &target_box)) {
    return;
  }
  // Sampled from a copy: a program may read any texel of its rectangle while
  // writing others, which GL forbids on the bound target.
  struct fx_framebuffer* source = ensure_offscreen_buffer(pass, &target_buffers(pass)->in_place_source, true);
  if (source == NULL) {
    return;
  }
  pixman_region32_t region;
  pixman_region32_init_rect(&region, visible.x, visible.y, visible.width, visible.height);
  const bool copied = fx_render_pass_read_to_buffer(pass, &region, source, pass->buffer);
  pixman_region32_fini(&region);
  struct wlr_texture* texture =
      copied ? fx_texture_from_buffer(&pass->buffer->renderer->wlr_renderer, source->buffer) : NULL;
  // Without a copy of this frame's pixels the subtree stays as drawn.
  if (texture == NULL || fx_get_texture(texture)->target != GL_TEXTURE_2D) {
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    pass->animation_failed = true;
    fx_framebuffer_bind(pass->buffer);
    struct fx_renderer* renderer = pass->buffer->renderer;
    if (!renderer->in_place_copy_failure_logged) {
      renderer->in_place_copy_failure_logged = true;
      wlr_log(WLR_ERROR, "Cannot copy the target for an in-place effect; drawing it without the effect");
    }
    return;
  }
  effect_composite(pass, &in_place, texture, &in_place.box);
  wlr_texture_destroy(texture);
}

void fx_render_pass_end_animation(
    struct fx_gles_render_pass* pass, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    const struct wlr_box* box, const struct wlr_box* logical_box, enum wl_output_transform transform,
    const pixman_region32_t* clip, int expand
) {
  const struct fx_effect_composite composite = {
      .shader = shader,
      .parameters = parameters,
      .box = *box,
      .logical_box = *logical_box,
      .transform = transform,
      .expand = expand,
      .capture_clip = clip,
      .output_clip = clip,
  };
  fx_render_pass_end_effect(pass, &composite);
}

static void setup_blending(enum wlr_render_blend_mode mode) {
  switch (mode) {
  case WLR_RENDER_BLEND_MODE_PREMULTIPLIED:
    glEnable(GL_BLEND);
    break;
  case WLR_RENDER_BLEND_MODE_NONE:
    glDisable(GL_BLEND);
    break;
  }
}

// Decodes an SDR color channel with the pass sdr_tf.
static float sdr_to_linear(const struct fx_gles_render_pass* pass, float electrical) {
  electrical = fmaxf(electrical, 0.0f);
  if (pass->sdr_tf == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22) {
    return powf(electrical, 2.2f);
  }
  return electrical <= 0.04045f ? electrical / 12.92f : powf((electrical + 0.055f) / 1.055f, 2.4f);
}

bool fx_render_pass_end_animation_shadow(
    struct fx_gles_render_pass* pass, float softness, float offset_x, float offset_y, const float color[4],
    const pixman_region32_t* clip
) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  if (!renderer->animation_shadow_attempted) {
    renderer->animation_shadow_attempted = true;
    // Two bounded separable passes, independent of shadow softness. The
    // analytic shadow also uses sigma = softness / 2 and a finite extent.
    renderer->animation_shadow_horizontal = fx_effect_shader_create(
        &renderer->wlr_renderer, FX_EFFECT_ANIMATION,
        "uniform vec2 shadow_step;\n"
        "vec4 animation(vec2 uv) {\n"
        " float a = 0.0; float total = 0.0;\n"
        " for (int i = -8; i <= 8; i++) {\n"
        "  float distance = float(i) / 4.0;\n"
        "  float weight = exp(-0.5 * distance * distance);\n"
        "  a += andromeda_sample(clamp(uv + float(i) * shadow_step,\n"
        "       vec2(0.5) / andromeda_size, vec2(1.0) - vec2(0.5) / andromeda_size)).a * weight;\n"
        "  total += weight;\n"
        " } return vec4(a / total);\n"
        "}\n",
        "internal shadow horizontal"
    );
    renderer->animation_shadow_vertical = fx_effect_shader_create(
        &renderer->wlr_renderer, FX_EFFECT_ANIMATION,
        "uniform vec2 shadow_step; uniform vec2 shadow_offset;\n"
        "uniform sampler2D shadow_mask; uniform vec4 shadow_color;\n"
        "uniform bool shadow_nearest;\n"
        "float shadow_sample(vec2 uv) {\n"
        " if (!shadow_nearest) return andromeda_sample(uv).a;\n"
        " vec2 p = uv * andromeda_size - 0.5; vec2 f = fract(p);\n"
        " vec2 lo = vec2(0.5) / andromeda_size; vec2 hi = vec2(1.0) - lo;\n"
        " vec2 base = (floor(p) + 0.5) / andromeda_size;\n"
        " vec2 step = vec2(1.0) / andromeda_size;\n"
        " float a = andromeda_sample(clamp(base, lo, hi)).a;\n"
        " float b = andromeda_sample(clamp(base + vec2(step.x, 0.0), lo, hi)).a;\n"
        " float c = andromeda_sample(clamp(base + vec2(0.0, step.y), lo, hi)).a;\n"
        " float d = andromeda_sample(clamp(base + step, lo, hi)).a;\n"
        " return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n"
        "}\n"
        "vec4 animation(vec2 uv) {\n"
        " float hole = 1.0 - smoothstep(0.0, 0.003921569, texture2D(shadow_mask, uv).a);\n"
        " if (hole <= 0.0) return vec4(0.0);\n"
        " float a = 0.0; float total = 0.0;\n"
        " for (int i = -8; i <= 8; i++) {\n"
        "  float distance = float(i) / 4.0;\n"
        "  float weight = exp(-0.5 * distance * distance);\n"
        "  a += shadow_sample(clamp(uv - shadow_offset + float(i) * shadow_step,\n"
        "       vec2(0.5) / andromeda_size, vec2(1.0) - vec2(0.5) / andromeda_size)) * weight;\n"
        "  total += weight;\n"
        " } return shadow_color * (a / total) * hole;\n"
        "}\n",
        "internal shadow vertical"
    );
  }
  struct fx_effect_shader* horizontal = renderer->animation_shadow_horizontal;
  struct fx_effect_shader* vertical = renderer->animation_shadow_vertical;
  // Keep the caster's framebuffer reserved while allocating the horizontal
  // pass, otherwise the depth-indexed pool would clear the texture we sample.
  struct wlr_texture* caster = pass->animation_textures[pass->animation_depth - 1];
  if (horizontal == NULL || vertical == NULL || !fx_render_pass_begin_animation(pass)) {
    wlr_texture_destroy(pop_animation_capture(pass));
    return false;
  }
  const struct wlr_box full = {.width = caster->width, .height = caster->height};
  // Render the horizontal result on a grid matching the kernel spacing.
  // Linear reconstruction then interpolates between taps instead of leaving
  // visible bands at large softness. The existing full-sized pooled target
  // holds this smaller rectangle, so no additional buffer allocation is needed.
  const float reduction = fmaxf(1.0f, softness / 8.0f);
  const struct wlr_box reduced = {
      .width = (int)ceilf(full.width / reduction),
      .height = (int)ceilf(full.height / reduction),
  };
  const struct fx_animation_parameters params = {0};
  glUseProgram(horizontal->program);
  glUniform2f(glGetUniformLocation(horizontal->program, "shadow_step"), softness / (8.0f * full.width), 0);
  draw_animation_texture(
      pass, caster, horizontal, &params, &reduced, &full, &full, 0, NULL, NULL, NULL, NULL, NULL,
      WL_OUTPUT_TRANSFORM_NORMAL, NULL, NULL, NULL, pass->projection_matrix, true, true
  );
  struct wlr_texture* blurred = pop_animation_capture(pass);
  pop_animation_capture(pass);
  glUseProgram(vertical->program);
  glUniform1i(
      glGetUniformLocation(vertical->program, "shadow_nearest"),
      pass->has_color_transform && !renderer->exts.half_float_linear
  );
  glUniform2f(glGetUniformLocation(vertical->program, "shadow_step"), 0, softness / (8.0f * full.height));
  glUniform2f(glGetUniformLocation(vertical->program, "shadow_offset"), offset_x / full.width, offset_y / full.height);
  float premult[4] = {color[0], color[1], color[2], color[3]};
  for (unsigned i = 0; i < 3; i++) {
    premult[i] = (pass->has_color_transform ? sdr_to_linear(pass, premult[i]) : premult[i]) * premult[3];
  }
  glUniform4fv(glGetUniformLocation(vertical->program, "shadow_color"), 1, premult);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, fx_get_texture(caster)->tex);
  glUniform1i(glGetUniformLocation(vertical->program, "shadow_mask"), 1);
  draw_animation_texture(
      pass, blurred, vertical, &params, &full, &reduced, &reduced, 0, NULL, NULL, NULL, NULL, NULL,
      WL_OUTPUT_TRANSFORM_NORMAL, clip, NULL, NULL, pass->projection_matrix, true, true
  );
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  wlr_texture_destroy(blurred);
  wlr_texture_destroy(caster);
  return true;
}

static void
render_pass_mark_updated(struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip) {
  if (pass->optimized_source_parent != NULL) {
    pass->optimized_source_copy = NULL;
  }
  if (pass->color_transform == NULL || pass->suppress_updated) {
    return;
  }
  pixman_region32_t region;
  pixman_region32_init_rect(&region, box->x, box->y, box->width, box->height);
  if (clip != NULL) {
    pixman_region32_intersect(&region, &region, clip);
  }
  pixman_region32_union(&pass->updated_region, &pass->updated_region, &region);
  pixman_region32_fini(&region);
}

static float color_to_linear_premult(const struct fx_gles_render_pass* pass, float electrical, float alpha) {
  return alpha == 0.0f ? 0.0f : sdr_to_linear(pass, electrical / alpha) * alpha;
}

static struct wlr_render_color pass_color(struct fx_gles_render_pass* pass, const struct wlr_render_color* color) {
  if (!pass->has_color_transform) {
    return *color;
  }
  return (struct wlr_render_color){
      .r = color_to_linear_premult(pass, color->r, color->a),
      .g = color_to_linear_premult(pass, color->g, color->a),
      .b = color_to_linear_premult(pass, color->b, color->a),
      .a = color->a,
  };
}

static float* pass_gradient_colors(struct fx_gles_render_pass* pass, const struct fx_gradient* gradient) {
  if (!pass->has_color_transform) {
    return gradient->colors;
  }
  float* colors = calloc(gradient->count * 4, sizeof(float));
  if (colors == NULL) {
    return NULL;
  }
  for (int i = 0; i < gradient->count; i++) {
    const float* input = &gradient->colors[i * 4];
    float* output = &colors[i * 4];
    output[0] = color_to_linear_premult(pass, input[0], input[3]);
    output[1] = color_to_linear_premult(pass, input[1], input[3]);
    output[2] = color_to_linear_premult(pass, input[2], input[3]);
    output[3] = input[3];
  }
  return colors;
}

// A negative radius is a concave flare: only the CORNER_FLARES programs draw it.
static bool corners_flared(const struct fx_corner_fradii* c) {
  return c->top_left < 0.0f || c->top_right < 0.0f || c->bottom_left < 0.0f || c->bottom_right < 0.0f;
}

static bool apply_clip_region(
    pixman_region32_t* clip_region, const struct wlr_box* clipped_region_box, const struct fx_corner_fradii* corners
) {
  if (wlr_box_empty(clipped_region_box)) {
    return false;
  }

  // The shader owns the rounded boundary. Remove only the central cross that
  // is certainly inside the hole, leaving every corner pixel for exact GPU
  // coverage. Truncating a diagonal approximation can otherwise cull a pixel
  // that the rounded shader needs to paint.
  // A negative radius is a flare outside the hole: it never widens the certain interior.
  const int top = ceilf(fmax(fmax(corners->top_left, corners->top_right), 0.0f));
  const int bottom = ceilf(fmax(fmax(corners->bottom_left, corners->bottom_right), 0.0f));
  const int left = ceilf(fmax(fmax(corners->top_left, corners->bottom_left), 0.0f));
  const int right = ceilf(fmax(fmax(corners->top_right, corners->bottom_right), 0.0f));

  const int horizontal_height = clipped_region_box->height - top - bottom;
  if (horizontal_height > 0) {
    pixman_region32_t horizontal;
    pixman_region32_init_rect(
        &horizontal, clipped_region_box->x, clipped_region_box->y + top, clipped_region_box->width, horizontal_height
    );
    pixman_region32_subtract(clip_region, clip_region, &horizontal);
    pixman_region32_fini(&horizontal);
  }

  const int vertical_width = clipped_region_box->width - left - right;
  if (vertical_width > 0) {
    pixman_region32_t vertical;
    pixman_region32_init_rect(
        &vertical, clipped_region_box->x + left, clipped_region_box->y, vertical_width, clipped_region_box->height
    );
    pixman_region32_subtract(clip_region, clip_region, &vertical);
    pixman_region32_fini(&vertical);
  }

  return true;
}

static bool color_primaries_equal(const struct wlr_color_primaries* a, const struct wlr_color_primaries* b) {
  return a->red.x == b->red.x
      && a->red.y == b->red.y
      && a->green.x == b->green.x
      && a->green.y == b->green.y
      && a->blue.x == b->blue.x
      && a->blue.y == b->blue.y
      && a->white.x == b->white.x
      && a->white.y == b->white.y;
}

static void transpose_color_matrix(float out[static 9], const float matrix[static 9]) {
  out[0] = matrix[0];
  out[1] = matrix[3];
  out[2] = matrix[6];
  out[3] = matrix[1];
  out[4] = matrix[4];
  out[5] = matrix[7];
  out[6] = matrix[2];
  out[7] = matrix[5];
  out[8] = matrix[8];
}

struct output_transform_state {
  float matrix[9];
  enum wlr_color_transfer_function tf;
  struct wlr_color_transform_lut_3x1d* lut;
  struct wlr_color_transform_lut_3d* lut_3d;
  bool has_matrix;
  bool has_eotf;
};

static bool output_transform_collect(struct output_transform_state* state, struct wlr_color_transform* transform) {
  switch (transform->type) {
  case COLOR_TRANSFORM_MATRIX: {
    if (state->has_matrix || state->has_eotf || state->lut != NULL || state->lut_3d != NULL) {
      return false;
    }
    struct wlr_color_transform_matrix* matrix = wl_container_of(transform, matrix, base);
    transpose_color_matrix(state->matrix, matrix->matrix);
    state->has_matrix = true;
    return true;
  }
  case COLOR_TRANSFORM_INVERSE_EOTF: {
    if (state->has_eotf || state->lut != NULL || state->lut_3d != NULL) {
      return false;
    }
    struct wlr_color_transform_inverse_eotf* eotf = wlr_color_transform_inverse_eotf_from_base(transform);
    state->tf = eotf->tf;
    state->has_eotf = true;
    return true;
  }
  case COLOR_TRANSFORM_LUT_3X1D:
    if (state->lut != NULL) {
      return false;
    }
    state->lut = color_transform_lut_3x1d_from_base(transform);
    return state->lut->dim > 0;
  case COLOR_TRANSFORM_LUT_3D:
    // It takes encoded color, so nothing may come before it.
    if (state->has_matrix || state->has_eotf || state->lut != NULL || state->lut_3d != NULL) {
      return false;
    }
    state->lut_3d = color_transform_lut_3d_from_base(transform);
    return true;
  case COLOR_TRANSFORM_PIPELINE: {
    struct wlr_color_transform_pipeline* pipeline = wl_container_of(transform, pipeline, base);
    for (size_t i = 0; i < pipeline->len; i++) {
      if (!output_transform_collect(state, pipeline->transforms[i])) {
        return false;
      }
    }
    return true;
  }
  case COLOR_TRANSFORM_LCMS2:
    return false;
  }
  return false;
}

static void log_unsupported_output_transform(void) {
  static struct timespec last_log;
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  if (last_log.tv_sec != 0 && now.tv_sec - last_log.tv_sec < 5) {
    return;
  }
  last_log = now;
  wlr_log(WLR_ERROR, "Unsupported output color transform");
}

// A texture that is read texel by texel: 16-bit values do not filter in two 8-bit channels.
static bool upload_lut_texture(GLenum format, GLsizei width, GLsizei height, const uint8_t* data, GLuint* texture) {
  GLint max_size;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
  if (width > max_size || height > max_size) {
    return false;
  }
  while (glGetError() != GL_NO_ERROR) {
  }
  glGenTextures(1, texture);
  glBindTexture(GL_TEXTURE_2D, *texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, format, GL_UNSIGNED_BYTE, data);
  glBindTexture(GL_TEXTURE_2D, 0);
  bool upload_failed = false;
  while (glGetError() != GL_NO_ERROR) {
    upload_failed = true;
  }
  if (upload_failed || *texture == 0) {
    glDeleteTextures(1, texture);
    *texture = 0;
    while (glGetError() != GL_NO_ERROR) {
    }
    return false;
  }
  return true;
}

static bool upload_output_lut_texture(const struct wlr_color_transform_lut_3x1d* lut, GLuint* texture) {
  if (lut->dim > INT32_MAX / 6) {
    return false;
  }
  uint8_t* data = malloc(lut->dim * 3 * 2);
  if (data == NULL) {
    return false;
  }
  for (size_t i = 0; i < lut->dim * 3; i++) {
    data[i * 2] = lut->lut_3x1d[i] >> 8;
    data[i * 2 + 1] = lut->lut_3x1d[i] & 0xFF;
  }
  const bool ok = upload_lut_texture(GL_LUMINANCE_ALPHA, (GLsizei)lut->dim, 3, data, texture);
  free(data);
  return ok;
}

// One slice of the cube per blue step, side by side: red along a slice, green down it. The high bytes fill the upper
// half and the low bytes the lower one (lut_3d_at, output.frag).
static bool upload_output_lut_3d_texture(const struct wlr_color_transform_lut_3d* lut, GLuint* texture) {
  const size_t dim = lut->dim, width = dim * dim;
  uint8_t* data = calloc(width * dim * 2, 4);
  if (data == NULL) {
    return false;
  }
  for (size_t b = 0; b < dim; b++) {
    for (size_t g = 0; g < dim; g++) {
      for (size_t r = 0; r < dim; r++) {
        const uint16_t* value = &lut->lut_3d[3 * ((b * dim + g) * dim + r)];
        uint8_t* high = &data[4 * (g * width + b * dim + r)];
        uint8_t* low = &data[4 * ((g + dim) * width + b * dim + r)];
        for (size_t i = 0; i < 3; i++) {
          high[i] = value[i] >> 8;
          low[i] = value[i] & 0xFF;
        }
      }
    }
  }
  const bool ok = upload_lut_texture(GL_RGBA, (GLsizei)width, (GLsizei)(dim * 2), data, texture);
  free(data);
  return ok;
}

void fx_output_lut_destroy(struct fx_output_lut* lut) {
  wl_list_remove(&lut->link);
  wlr_addon_finish(&lut->addon);

  fx_renderer_delete_gl(lut->renderer, FX_GL_TEXTURE, lut->texture);
  free(lut);
}

static void output_lut_handle_destroy(struct wlr_addon* addon) {
  struct fx_output_lut* lut = wl_container_of(addon, lut, addon);
  fx_output_lut_destroy(lut);
}

static const struct wlr_addon_interface output_lut_addon_impl = {
    .name = "fx_output_lut",
    .destroy = output_lut_handle_destroy,
};

// `transform` is a COLOR_TRANSFORM_LUT_3X1D or COLOR_TRANSFORM_LUT_3D.
static struct fx_output_lut*
get_or_create_output_lut(struct fx_renderer* renderer, struct wlr_color_transform* transform) {
  struct wlr_addon* addon = wlr_addon_find(&transform->addons, renderer, &output_lut_addon_impl);
  if (addon != NULL) {
    struct fx_output_lut* lut = NULL;
    return wl_container_of(addon, lut, addon);
  }

  struct fx_output_lut* lut = calloc(1, sizeof(*lut));
  if (lut == NULL) {
    return NULL;
  }
  lut->renderer = renderer;
  bool uploaded;
  if (transform->type == COLOR_TRANSFORM_LUT_3D) {
    struct wlr_color_transform_lut_3d* lut_3d = color_transform_lut_3d_from_base(transform);
    lut->dim = lut_3d->dim;
    uploaded = upload_output_lut_3d_texture(lut_3d, &lut->texture);
  } else {
    struct wlr_color_transform_lut_3x1d* lut_3x1d = color_transform_lut_3x1d_from_base(transform);
    lut->dim = lut_3x1d->dim;
    uploaded = upload_output_lut_texture(lut_3x1d, &lut->texture);
  }
  if (!uploaded) {
    free(lut);
    return NULL;
  }

  wlr_addon_init(&lut->addon, &transform->addons, renderer, &output_lut_addon_impl);
  wl_list_insert(&renderer->output_luts, &lut->link);
  return lut;
}

// Rounded corners alone need the effects shader only near the corners, and it costs several times the plain one per
// fragment: the part of the clip no corner curve reaches draws plain, the corner squares draw with effects. Returns
// false, having drawn nothing, when the texture has other effects or the clip has no such part.
static bool
render_texture_corner_split(struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options) {
  const struct fx_corner_fradii* corners = &fx_options->corners;
  if (pass->buffer->renderer->whole_corner_textures_for_test
      || fx_corner_fradii_is_empty(corners)
      || corners_flared(corners)
      || clipped_fregion_is_valid(&fx_options->clipped_region)
      || fx_options->liquid_exact_clip
      || fx_options->liquid > 0.0f
      || fx_options->rim > 0.0f
      || fx_options->merge.count >= 2
      || fx_options->liquid_rotation != 0.0f) {
    return false;
  }
  const struct wlr_render_texture_options* options = &fx_options->base;
  struct wlr_box dst_box;
  wlr_render_texture_options_get_dst_box(options, &dst_box);
  const struct wlr_box* box = wlr_box_empty(fx_options->clip_box) ? &dst_box : fx_options->clip_box;
  const float radius =
      fmaxf(fmaxf(corners->top_left, corners->top_right), fmaxf(corners->bottom_left, corners->bottom_right));
  // corner_alpha.frag gives exactly 1 to a fragment `inset` px inside its box, which it shrinks by 0.25 px a side.
  const float inset =
      fminf(radius * (1.0f + 0.88f * (float)TOKEN_RADIUS_SMOOTHING), fminf(box->width, box->height) * 0.5f) + 1.0f;
  const int k = (int)ceilf(inset);
  pixman_region32_t plain;
  pixman_region32_init(&plain);
  if (box->width > 2 * k) {
    pixman_region32_union_rect(&plain, &plain, box->x + k, box->y, box->width - 2 * k, box->height);
  }
  if (box->height > 2 * k) {
    pixman_region32_union_rect(&plain, &plain, box->x, box->y + k, box->width, box->height - 2 * k);
  }
  pixman_region32_t clip;
  if (options->clip != NULL) {
    pixman_region32_init(&clip);
    pixman_region32_copy(&clip, options->clip);
  } else {
    pixman_region32_init_rect(&clip, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  pixman_region32_intersect(&plain, &plain, &clip);
  const bool split = !pixman_region32_empty(&plain);
  if (split) {
    struct fx_render_texture_options part = *fx_options;
    part.base.clip = &plain;
    part.corners = (struct fx_corner_fradii){0};
    fx_render_pass_add_texture(pass, &part);
    pixman_region32_subtract(&clip, &clip, &plain);
    if (!pixman_region32_empty(&clip)) {
      part.base.clip = &clip;
      part.corners = *corners;
      fx_render_pass_add_texture(pass, &part);
    }
  }
  pixman_region32_fini(&clip);
  pixman_region32_fini(&plain);
  return split;
}

// liquid_band (corner_alpha.frag).
static float liquid_band(float short_side, float liquid, float scale) {
  if (liquid <= 0.0f) {
    return fminf(short_side * 0.25f, 16.0f * scale);
  }
  return fminf(short_side * (float)TOKEN_LENS_BAND, (float)TOKEN_LENS_BAND_MAX * (1.0f + 2.0f * liquid) / 3.0f * scale);
}

int fx_lens_reach(float short_side, float liquid, float lens, float scale) {
  if (liquid <= 0.0f || short_side <= 0.0f) {
    return 0;
  }
  // lens_shift(1) (corner_alpha.frag): bezel slope 1.5, height TOKEN_LENS_DEPTH + 1. The bend moves the sample by
  // liquid bands; lens_sample's blue channel goes TOKEN_LENS_DISPERSION * lens further.
  const float n2 = (float)(TOKEN_LENS_IOR * TOKEN_LENS_IOR);
  const float slope = 1.5f;
  const float ray = sqrtf(n2 + (n2 - 1.0f) * slope * slope);
  const float shift = ((float)TOKEN_LENS_DEPTH + 1.0f) * slope * (n2 - 1.0f) / (n2 + ray);
  const float bend = liquid + fmaxf(lens, 0.0f) * (float)TOKEN_LENS_DISPERSION;
  return (int)ceilf(shift * liquid_band(short_side, liquid, scale > 0.0f ? scale : 1.0f) * bend) + 1;
}

// Logical bezel width of role glass: at most 0.3 of the short side, none on a shape too small to show a bend.
static float glass_bezel(const struct fx_glass* glass, float short_side) {
  return short_side < 12.0f ? 0.0f : fminf(glass->bezel, 0.3f * short_side);
}

int fx_glass_reach(const struct fx_glass* glass, float short_side, float scale) {
  scale = scale > 0.0f ? scale : 1.0f;
  const float side = short_side / scale;
  const float bezel = glass_bezel(glass, side);
  if (bezel <= 0.0f || glass->bend <= 0.0f) {
    return 0;
  }
  // glass_bend (glass.frag) at the edge, where its bend is largest.
  const float q = 0.98f;
  const float rest = 1.0f - powf(q, 2.4f);
  const float height = powf(rest, 1.0f / 2.4f);
  const float enter = atanf(powf(q, 1.4f) * height / rest);
  const float turn = tanf(enter - asinf(sinf(enter) / 1.5f));
  const float bend = fminf(turn * (glass->bend * fminf(1.0f, side / 64.0f) + height * bezel), 0.8f * side);
  return (int)ceilf(bend * glass->appear * glass->appear * scale) + 1;
}

// The shape the glass of these options bends (its liquid box, else its clip box) and how far it reads outside it.
static int blur_lens_reach(const struct fx_render_blur_pass_options* fx_options, struct wlr_box* shape) {
  const struct wlr_box* clip_box = fx_options->tex_options.clip_box;
  *shape = clip_box == NULL                          ? (struct wlr_box){0}
      : wlr_box_empty(&fx_options->liquid_box) ? *clip_box
                                               : fx_options->liquid_box;
  if (wlr_box_empty(shape)) {
    return 0;
  }
  return fx_lens_reach(fminf((float)shape->width, (float)shape->height), fx_options->liquid, fx_options->lens,
                       fx_options->liquid_scale);
}

void fx_glass_expand_reads(
    pixman_region32_t* region, const pixman_region32_t* flat, int reach, const struct wlr_box* box
) {
  if (reach <= 0) {
    return;
  }
  pixman_region32_t reads;
  pixman_region32_init(&reads);
  pixman_region32_subtract(&reads, region, flat);
  if (!pixman_region32_empty(&reads)) {
    wlr_region_expand(&reads, &reads, reach);
    if (box != NULL) {
      pixman_region32_intersect_rect(&reads, &reads, box->x, box->y, box->width, box->height);
    }
    pixman_region32_union(region, region, &reads);
  }
  pixman_region32_fini(&reads);
}

// The glass a texture or a blur composite draws, as far as its interior depends on it.
struct glass_interior_shape {
  float band; // render px the edge effects of role glass reach inward; 0 = the band of liquid and rim
  float liquid;
  float rim;
  const struct fx_corner_fradii* corners;
  const struct clipped_fregion* clipped_region;
  int merge_count;
  float rotation;
  const struct wlr_box* clip_box;
  const struct wlr_box* liquid_box;
  const float* liquid_frac; // the sub-pixel shape's offset from liquid_box, as the shader adds it
  float liquid_radius;
  float liquid_scale;
};

// The whole pixels of a box at least `side` inside its edges, without its corner squares of size `corner`.
static void
inset_cross(pixman_region32_t* region, float x0, float y0, float x1, float y1, float side, float corner) {
  pixman_region32_init(region);
  const float insets[2][2] = {{side, fmaxf(side, corner)}, {fmaxf(side, corner), side}};
  for (int i = 0; i < 2; ++i) {
    const int left = (int)ceilf(x0 + insets[i][0]);
    const int top = (int)ceilf(y0 + insets[i][1]);
    const int right = (int)floorf(x1 - insets[i][0]);
    const int bottom = (int)floorf(y1 - insets[i][1]);
    if (right > left && bottom > top) {
      pixman_region32_union_rect(region, region, left, top, right - left, bottom - top);
    }
  }
}

void fx_glass_flat(
    pixman_region32_t* flat, const struct fx_glass* glass, const struct wlr_box* shape, float radius, float scale
) {
  scale = scale > 0.0f ? scale : 1.0f;
  const float short_side = fminf((float)shape->width, (float)shape->height);
  const float extent =
      fminf(fmaxf(radius, 0.0f) * (1.0f + 0.88f * (float)TOKEN_RADIUS_SMOOTHING), short_side * 0.5f);
  // glass_bend (glass.frag) is 0 from the bezel's inner edge. One px for its antialiasing, one for a sub-pixel shape.
  const float bezel = glass_bezel(glass, short_side / scale) * scale;
  inset_cross(
      flat, (float)shape->x, (float)shape->y, (float)(shape->x + shape->width), (float)(shape->y + shape->height),
      bezel + 2.0f, fmaxf(extent, bezel) + 2.0f
  );
}

// Glass bends, lenses and lights only its rim band: a fragment farther inside than the band and the corner curves skips
// every liquid, lens, rim and corner term. Initializes `plain` to that interior and returns true, or returns false with
// `plain` untouched when the glass has no such part or its outline is not a plain rounded rectangle.
static bool glass_interior(pixman_region32_t* plain, const struct glass_interior_shape* glass) {
  if ((glass->band <= 0.0f && glass->liquid <= 0.0f && glass->rim <= 0.0f)
      || corners_flared(glass->corners)
      || clipped_fregion_is_valid(glass->clipped_region)
      || glass->merge_count >= 2
      // The plain part of a rotated shape's bounds is not inside the shape.
      || glass->rotation != 0.0f) {
    return false;
  }
  const struct wlr_box* clip_box = glass->clip_box;
  const struct fx_corner_fradii* corners = glass->corners;
  const float corner_radius =
      fmaxf(fmaxf(corners->top_left, corners->top_right), fmaxf(corners->bottom_left, corners->bottom_right));
  const bool liquid_shape = !wlr_box_empty(glass->liquid_box);
  const struct wlr_box* box = liquid_shape ? glass->liquid_box : clip_box;
  const float* frac = liquid_shape ? glass->liquid_frac : (const float[4]){0.0f, 0.0f, 0.0f, 0.0f};
  const float x0 = (float)box->x + frac[0];
  const float y0 = (float)box->y + frac[1];
  const float x1 = x0 + (float)box->width + frac[2];
  const float y1 = y0 + (float)box->height + frac[3];
  const float short_side = fminf(x1 - x0, y1 - y0);
  const float scale = glass->liquid_scale > 0.0f ? glass->liquid_scale : 1.0f;
  const float band = glass->band > 0.0f ? glass->band : liquid_band(short_side, glass->liquid, scale);
  // Outside its corner squares rounded_rect_distance_at is minus the distance to the nearest edge, so a fragment there
  // that is inset by the band skips the band branch.
  const float shape_radius = fmaxf(liquid_shape ? glass->liquid_radius : corner_radius, 0.0f);
  const float extent = fminf(shape_radius * (1.0f + 0.88f * (float)TOKEN_RADIUS_SMOOTHING), short_side * 0.5f);
  inset_cross(plain, x0, y0, x1, y1, band + 1.0f, fmaxf(extent, band) + 1.0f);
  if (liquid_shape && corner_radius > 0.0f) {
    // The quad's own corners on clip_box (corner_alpha gives 1 past them, as in render_texture_corner_split).
    const float quad_extent = fminf(
        corner_radius * (1.0f + 0.88f * (float)TOKEN_RADIUS_SMOOTHING), fminf(clip_box->width, clip_box->height) * 0.5f
    );
    pixman_region32_t quad;
    inset_cross(
        &quad, clip_box->x, clip_box->y, clip_box->x + clip_box->width, clip_box->y + clip_box->height, 2.0f,
        quad_extent + 1.0f
    );
    pixman_region32_intersect(plain, plain, &quad);
    pixman_region32_fini(&quad);
  }
  if (pixman_region32_empty(plain)) {
    pixman_region32_fini(plain);
    return false;
  }
  return true;
}

// The interior of glass (glass_interior) draws with the plain shader and the band with effects. Returns false, having
// drawn nothing, when the texture is no such glass or the clip has no such part.
static bool
render_texture_glass_split(struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options) {
  if (pass->buffer->renderer->whole_corner_textures_for_test) {
    return false;
  }
  const struct wlr_render_texture_options* options = &fx_options->base;
  struct wlr_box dst_box;
  wlr_render_texture_options_get_dst_box(options, &dst_box);
  const struct glass_interior_shape glass = {
      .liquid = fx_options->liquid,
      .rim = fx_options->rim,
      .corners = &fx_options->corners,
      .clipped_region = &fx_options->clipped_region,
      .merge_count = fx_options->merge.count,
      .rotation = fx_options->liquid_rotation,
      .clip_box = wlr_box_empty(fx_options->clip_box) ? &dst_box : fx_options->clip_box,
      .liquid_box = &fx_options->liquid_box,
      .liquid_frac = fx_options->liquid_frac,
      .liquid_radius = fx_options->liquid_radius,
      .liquid_scale = fx_options->liquid_scale,
  };
  pixman_region32_t plain;
  if (!glass_interior(&plain, &glass)) {
    return false;
  }
  pixman_region32_t clip;
  if (options->clip != NULL) {
    pixman_region32_init(&clip);
    pixman_region32_copy(&clip, options->clip);
  } else {
    pixman_region32_init_rect(&clip, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  pixman_region32_intersect(&plain, &plain, &clip);
  const bool split = !pixman_region32_empty(&plain);
  if (split) {
    struct fx_render_texture_options part = *fx_options;
    part.base.clip = &plain;
    part.corners = (struct fx_corner_fradii){0};
    part.liquid = 0.0f;
    part.rim = 0.0f;
    part.lens = 0.0f;
    part.lens_texture = NULL;
    part.liquid_box = (struct wlr_box){0};
    part.liquid_exact_clip = false;
    fx_render_pass_add_texture(pass, &part);
    pixman_region32_subtract(&clip, &clip, &plain);
    if (!pixman_region32_empty(&clip)) {
      part = *fx_options;
      part.base.clip = &clip;
      fx_render_pass_add_texture(pass, &part);
    }
  }
  pixman_region32_fini(&clip);
  pixman_region32_fini(&plain);
  return split;
}

// The quad takes the exact liquid outline when the caller asks, or when a sub-pixel unrotated shape fills it.
static bool liquid_outline_clips(
    bool exact_clip, const struct wlr_box* shape, const struct wlr_box* quad, const float frac[4], float rotation
) {
  return exact_clip || (rotation == 0.0f && wlr_box_equal(shape, quad)
      && (frac[0] != 0.0f || frac[1] != 0.0f || frac[2] != 0.0f || frac[3] != 0.0f));
}

// `use_curve`: only for a flat draw without effects, sample clamp or content.
static struct tex_shader* select_tex_shader(
    struct fx_renderer* renderer, const struct fx_texture* texture, bool has_alpha, bool use_effects, bool use_clamp,
    bool use_perspective, bool use_curve
) {
  switch (texture->target) {
  case GL_TEXTURE_2D:
    if (use_curve) {
      return has_alpha ? &renderer->shaders.tex_rgba_curve : &renderer->shaders.tex_rgbx_curve;
    }
    if (use_perspective) {
      return has_alpha ? &renderer->shaders.tex_persp_rgba : &renderer->shaders.tex_persp_rgbx;
    }
    if (has_alpha) {
      return use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_rgba : &renderer->shaders.tex_clamp_rgba)
                       : (use_effects ? &renderer->shaders.tex_effects_rgba : &renderer->shaders.tex_rgba);
    }
    return use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_rgbx : &renderer->shaders.tex_clamp_rgbx)
                     : (use_effects ? &renderer->shaders.tex_effects_rgbx : &renderer->shaders.tex_rgbx);
  case GL_TEXTURE_EXTERNAL_OES:
    assert(renderer->exts.OES_egl_image_external);
    if (use_curve) {
      return &renderer->shaders.tex_ext_curve;
    }
    if (use_perspective) {
      return &renderer->shaders.tex_persp_ext;
    }
    return use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_ext : &renderer->shaders.tex_clamp_ext)
                     : (use_effects ? &renderer->shaders.tex_effects_ext : &renderer->shaders.tex_ext);
  default:
    abort();
  }
}

bool fx_render_pass_wait_timeline(
    struct fx_gles_render_pass* pass, struct wlr_drm_syncobj_timeline* timeline, uint64_t point
) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  // The export + EGL wait costs about 12 syscalls; a point that has already signalled (always so for commits the
  // acquire barrier released) needs one check.
  bool signalled = false;
  if (wlr_drm_syncobj_timeline_check(timeline, point, 0, &signalled) && signalled) {
    return true;
  }
  int sync_file_fd = wlr_drm_syncobj_timeline_export_sync_file(timeline, point);
  if (sync_file_fd < 0) {
    return false;
  }
  EGLSyncKHR sync = wlr_egl_create_sync(renderer->egl, sync_file_fd);
  close(sync_file_fd);
  if (sync == EGL_NO_SYNC_KHR) {
    return false;
  }
  bool ok = wlr_egl_wait_sync(renderer->egl, sync);
  wlr_egl_destroy_sync(renderer->egl, sync);
  return ok;
}

struct tex_common_state {
  const float* sample_bounds;
  const struct wlr_color_luminances* luminances;
  const float* tint_mix;
  struct wlr_texture* source_texture;
  float source_mix;
  float discard_transparent;
  bool use_clamp;
  bool map_hdr_to_sdr;
  const struct fx_color_curve* curve; // NULL unless the draw uses a CURVE program
};

// The luminances of a draw that states none.
static const struct wlr_color_luminances kDefaultLuminances = {.min = 0.01f, .max = 100.0f};

// The options' texture, imported with their YUV matrix and range.
static struct fx_texture* texture_to_draw(const struct wlr_render_texture_options* options) {
  struct fx_texture* texture = fx_get_texture(options->texture);
  if (texture->buffer != NULL) {
    fx_framebuffer_set_yuv(texture->buffer, options->color_encoding, options->color_range);
  }
  return fx_get_texture(options->texture);
}

#define CURVE_SAMPLES 1024
#define CURVE_CHECKS 4096
#define CURVE_MAX_ERROR (0.25 / 1023.0)
#define CURVE_LIVE_MS 2000 // a slot asked for within this long is in use and keeps its inputs

// What the exact curve of one slot keeps for every input.
struct bt1886_curve {
  double lum_multiplier, min, max, a, b;
};

// What tex.frag's BT.1886 decode, multiplier and sRGB encode give for one channel, in double.
static double bt1886_to_srgb(const struct bt1886_curve* exact, double electrical) {
  const double linear = fmax(
      exact->lum_multiplier * (exact->a * pow(electrical + exact->b, 2.4) - exact->min) / (exact->max - exact->min), 0.0
  );
  return linear > 0.0031308 ? 1.055 * pow(linear, 1.0 / 2.4) - 0.055 : 12.92 * linear;
}

// The least squares cubic through the curve on [0, knee], highest power first.
static void fit_curve_toe(const struct bt1886_curve* exact, double knee, float toe[static 4]) {
  double normal[4][5] = {{0.0}};
  for (int i = 0; i < CURVE_SAMPLES; i++) {
    // Fitted against x / knee, which keeps the normal equations well conditioned.
    const double t = (double)i / (CURVE_SAMPLES - 1);
    const double basis[4] = {t * t * t, t * t, t, 1.0};
    const double value = bt1886_to_srgb(exact, t * knee);
    for (int row = 0; row < 4; row++) {
      for (int col = 0; col < 4; col++) {
        normal[row][col] += basis[row] * basis[col];
      }
      normal[row][4] += basis[row] * value;
    }
  }
  for (int col = 0; col < 4; col++) {
    int pivot = col;
    for (int row = col + 1; row < 4; row++) {
      if (fabs(normal[row][col]) > fabs(normal[pivot][col])) {
        pivot = row;
      }
    }
    for (int i = col; i < 5; i++) {
      const double swapped = normal[col][i];
      normal[col][i] = normal[pivot][i];
      normal[pivot][i] = swapped;
    }
    for (int row = col + 1; row < 4; row++) {
      const double factor = normal[row][col] / normal[col][col];
      for (int i = col; i < 5; i++) {
        normal[row][i] -= factor * normal[col][i];
      }
    }
  }
  double solved[4];
  for (int row = 3; row >= 0; row--) {
    double rest = normal[row][4];
    for (int col = row + 1; col < 4; col++) {
      rest -= normal[row][col] * solved[col];
    }
    solved[row] = rest / normal[row][row];
  }
  for (int i = 0; i < 4; i++) {
    toe[i] = (float)(solved[i] / pow(knee, 3 - i));
  }
}

// Fills the slot's coefficients for its inputs; false when the closed form, in float as tex.frag runs it, is not exact.
static bool fit_color_curve(struct fx_color_curve* curve) {
  const double min = curve->min_luminance, max = curve->max_luminance;
  if (!(min >= 0.0 && max > min)) {
    return false;
  }
  const double lb = pow(min, 1.0 / 2.4);
  const double lw = pow(max, 1.0 / 2.4);
  const double b = lb / (lw - lb);
  const struct bt1886_curve exact = {
      .lum_multiplier = curve->lum_multiplier, .min = min, .max = max, .a = pow(lw - lb, 2.4), .b = b,
  };
  const double k = curve->lum_multiplier * exact.a / (max - min);
  const double eps = curve->lum_multiplier * min / (max - min);
  const double slope = 1.055 * pow(k, 1.0 / 2.4);
  const double offset = slope * b - 0.055;
  const double knee = pow((0.0031308 + eps) / k, 1.0 / 2.4) - b;
  if (!((float)knee > 0.0f && (float)knee < 1.0f)) {
    return false;
  }

  double x[CURVE_SAMPLES], gap[CURVE_SAMPLES];
  for (int i = 0; i < CURVE_SAMPLES; i++) {
    x[i] = knee + (1.0 - knee) * i / (CURVE_SAMPLES - 1);
    gap[i] = slope * x[i] + offset - bt1886_to_srgb(&exact, x[i]);
  }
  double best_error = INFINITY, best_q = 0.0, best_d = 0.0;
  // From the first step on: at d = 0 the term is 0 / 0 for a black pixel.
  for (int step = 1; step <= 80; step++) {
    const double d = 0.2 * step / 80.0;
    double square[CURVE_SAMPLES];
    double dot = 0.0, norm = 0.0;
    for (int i = 0; i < CURVE_SAMPLES; i++) {
      square[i] = (x[i] + d) * (x[i] + d);
      const double g = 1.0 / square[i];
      dot += gap[i] * g;
      norm += g * g;
    }
    const double q = dot / norm;
    double error = 0.0;
    for (int i = 0; i < CURVE_SAMPLES; i++) {
      error = fmax(error, fabs(gap[i] - q / square[i]));
    }
    if (error < best_error) {
      best_error = error;
      best_q = q;
      best_d = d;
    }
  }

  curve->line[0] = (float)slope;
  curve->line[1] = (float)offset;
  curve->line[2] = (float)best_q;
  curve->line[3] = (float)best_d;
  curve->knee = (float)knee;
  fit_curve_toe(&exact, knee, curve->toe);

  for (int i = 0; i <= CURVE_CHECKS; i++) {
    const float electrical = (float)i / (float)CURVE_CHECKS;
    const float shifted = electrical + curve->line[3];
    const float hi = curve->line[0] * electrical + curve->line[1] - curve->line[2] / (shifted * shifted);
    const float lo = ((curve->toe[0] * electrical + curve->toe[1]) * electrical + curve->toe[2]) * electrical
        + curve->toe[3];
    const float side = electrical < curve->knee ? 0.0f : 1.0f;
    // mix() of the shader: a coefficient or a branch that is not finite shows here on either side of the knee.
    const float encoded = lo * (1.0f - side) + hi * side;
    if (!isfinite(encoded)
        || !(fabs(fminf(fmaxf(encoded, 0.0f), 1.0f) - bt1886_to_srgb(&exact, electrical)) <= CURVE_MAX_ERROR)) {
      return false;
    }
  }
  return true;
}

static void fit_color_curve_slot(struct fx_color_curve* curve) {
  curve->valid = fit_color_curve(curve);
  curve->pending = false;
}

// One fit per idle, the waiting slot asked for last: a draw of another that still waits queues the idle again.
static void fit_pending_color_curve(void* data) {
  struct fx_renderer* renderer = data;
  renderer->color_curve_idle = NULL;
  struct fx_color_curve* latest = NULL;
  for (size_t i = 0; i < sizeof(renderer->color_curves) / sizeof(renderer->color_curves[0]); i++) {
    struct fx_color_curve* curve = &renderer->color_curves[i];
    if (curve->pending && (latest == NULL || curve->asked_ms > latest->asked_ms)) {
      latest = curve;
    }
  }
  if (latest != NULL) {
    fit_color_curve_slot(latest);
  }
}

void fx_renderer_fit_default_color_curve(struct fx_renderer* renderer) {
  struct fx_color_curve* curve = &renderer->color_curves[0];
  *curve = (struct fx_color_curve){
      .used = true,
      .lum_multiplier = 1.0f,
      .min_luminance = kDefaultLuminances.min,
      .max_luminance = kDefaultLuminances.max,
      .asked_ms = get_current_time_msec(),
  };
  fit_color_curve_slot(curve);
}

// The closed form tex.frag uses for BT.1886 shown as sRGB, fitted once per inputs; NULL when not exact or not yet fitted.
static const struct fx_color_curve*
color_curve(struct fx_renderer* renderer, float lum_multiplier, float min_luminance, float max_luminance) {
  const int64_t now = get_current_time_msec();
  struct fx_color_curve* curve = NULL;
  // The slot a new key would take: an empty one, else the one asked for longest ago. Slot 0 stays the default's.
  struct fx_color_curve* spare = &renderer->color_curves[1];
  for (size_t i = 0; i < sizeof(renderer->color_curves) / sizeof(renderer->color_curves[0]); i++) {
    struct fx_color_curve* slot = &renderer->color_curves[i];
    if (slot->used
        && slot->lum_multiplier == lum_multiplier
        && slot->min_luminance == min_luminance
        && slot->max_luminance == max_luminance) {
      curve = slot;
      break;
    }
    if (i > 0 && spare->used && (!slot->used || slot->asked_ms < spare->asked_ms)) {
      spare = slot;
    }
  }
  if (curve == NULL) {
    // Eight inputs in use leave no room: this one converts in full, without a fit.
    if (spare->used && now - spare->asked_ms <= CURVE_LIVE_MS) {
      return NULL;
    }
    curve = spare;
    *curve = (struct fx_color_curve){
        .used = true,
        .pending = true,
        .lum_multiplier = lum_multiplier,
        .min_luminance = min_luminance,
        .max_luminance = max_luminance,
    };
  }
  curve->asked_ms = now;
  // With an event loop the fit waits for an idle; this draw and the ones before the fit convert in full.
  if (curve->pending && renderer->loop == NULL) {
    fit_color_curve_slot(curve);
  } else if (curve->pending && renderer->color_curve_idle == NULL) {
    renderer->color_curve_idle = wl_event_loop_add_idle(renderer->loop, fit_pending_color_curve, renderer);
  }
  return curve->valid ? curve : NULL;
}

// The closed form for a draw of these options, whose channels then convert on their own; NULL for any other draw.
static const struct fx_color_curve*
draw_color_curve(const struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options) {
  const struct wlr_render_texture_options* options = &fx_options->base;
  const float lum_multiplier = options->luminance_multiplier != NULL ? *options->luminance_multiplier : 1.0f;
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  // A multiplier above 1 takes channels past 1 before alpha premultiplies them, which the clamped curve cannot follow.
  const bool per_channel = options->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_BT1886
      && !pass->has_color_transform
      && pass->sdr_tf == WLR_COLOR_TRANSFER_FUNCTION_SRGB
      && (options->primaries == NULL || color_primaries_equal(options->primaries, &srgb))
      && !fx_options->map_hdr_to_sdr
      && lum_multiplier <= 1.0f;
  if (!per_channel) {
    return NULL;
  }
  const struct wlr_color_luminances* luminances =
      fx_options->luminances != NULL ? fx_options->luminances : &kDefaultLuminances;
  return color_curve(pass->buffer->renderer, lum_multiplier, luminances->min, luminances->max);
}

static bool bind_tex_common(
    struct fx_gles_render_pass* pass, const struct tex_shader* shader, const struct fx_texture* texture,
    const struct wlr_render_texture_options* options, float alpha, const struct tex_common_state* common
) {
  glUseProgram(shader->program);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);

  switch (options->filter_mode) {
  case WLR_SCALE_FILTER_BILINEAR:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    break;
  case WLR_SCALE_FILTER_NEAREST:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    break;
  }

  glUniform1i(shader->tex, 0);
  glUniform1f(shader->alpha, alpha);

  struct wlr_color_primaries primaries_srgb;
  wlr_color_primaries_from_named(&primaries_srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  const float lum_multiplier = options->luminance_multiplier != NULL ? *options->luminance_multiplier : 1.0f;
  const bool primaries_passthrough =
      options->primaries == NULL || color_primaries_equal(options->primaries, &primaries_srgb);
  // Only untagged content inherits the pass's SDR curve. Explicit sRGB is
  // the piecewise curve requested by compound_power_2_4 in color-management-v1.
  enum wlr_color_transfer_function source_tf = options->transfer_function;
  if (source_tf == 0) {
    source_tf = pass->sdr_tf;
  }
  const enum wlr_color_transfer_function target_tf =
      pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : pass->sdr_tf;
  const bool color_passthrough =
      source_tf == target_tf && primaries_passthrough && lum_multiplier == 1.0f && !common->map_hdr_to_sdr;

  float primaries_matrix[9];
  if (primaries_passthrough) {
    wlr_matrix_identity(primaries_matrix);
  } else {
    float matrix[9];
    color_primaries_transform_relative_colorimetric(options->primaries, &primaries_srgb, matrix);
    transpose_color_matrix(primaries_matrix, matrix);
  }
  // A CURVE program has none of the conversion uniforms below: their location -1 makes each call a no-op.
  if (common->curve != NULL) {
    glUniform4fv(shader->curve_line, 1, common->curve->line);
    glUniform4fv(shader->curve_toe, 1, common->curve->toe);
    glUniform1f(shader->curve_knee, common->curve->knee);
  }
  const struct wlr_color_luminances* luminances =
      common->luminances != NULL ? common->luminances : &kDefaultLuminances;
  glUniform1i(shader->source_tf, color_passthrough ? 0 : source_tf);
  glUniformMatrix3fv(shader->primaries_matrix, 1, GL_FALSE, primaries_matrix);
  glUniform1f(shader->lum_multiplier, lum_multiplier);
  glUniform2f(shader->source_luminances, luminances->min, luminances->max);
  glUniform1i(shader->target_tf, color_passthrough ? 0 : target_tf);
  glUniform1i(shader->map_hdr_to_sdr, common->map_hdr_to_sdr);

  glUniform1f(shader->discard_transparent, common->discard_transparent);
  glUniform4f(
      shader->tint_mix, common->tint_mix[0], common->tint_mix[1], common->tint_mix[2], common->tint_mix[3]
  );
  // Unit 3: units 0 to 2 hold the source, the colour LUT and the lens.
  const bool source = common->source_texture != NULL && common->source_mix > 0.0f;
  glUniform1i(shader->source_tex, 3);
  glUniform1f(shader->source_mix, source ? common->source_mix : 0.0f);
  if (source) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(common->source_texture)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glActiveTexture(GL_TEXTURE0);
  }
  if (common->use_clamp) {
    glUniform4f(
        shader->sample_bounds, common->sample_bounds[0], common->sample_bounds[1], common->sample_bounds[2],
        common->sample_bounds[3]
    );
  }
  return source;
}

// Whether an opaque draw without corners leaves the texture's own pixels in every pixel of the pass target.
static bool texture_draw_copies_target(
    const struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options,
    const struct wlr_box* dst_box, const pixman_region32_t* clip
) {
  const struct wlr_render_texture_options* options = &fx_options->base;
  const struct wlr_buffer* target = pass->buffer->buffer;
  struct wlr_fbox src;
  wlr_render_texture_options_get_src_box(options, &src);
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  const pixman_box32_t whole = {.x2 = target->width, .y2 = target->height};
  return pass->buffer->drm_format == DRM_FORMAT_XBGR8888
      && !pass->has_color_transform
      && (options->transfer_function == 0 || options->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB)
      && (options->primaries == NULL || color_primaries_equal(options->primaries, &srgb))
      && (options->luminance_multiplier == NULL || *options->luminance_multiplier == 1.0f)
      && fx_options->luminances == NULL
      && !fx_options->map_hdr_to_sdr
      && fx_options->tint_mix[3] == 0.0f
      && fx_options->source_texture == NULL
      && fx_options->content == NULL
      && options->transform == WL_OUTPUT_TRANSFORM_NORMAL
      && (int)options->texture->width == target->width
      && (int)options->texture->height == target->height
      && src.x == 0.0
      && src.y == 0.0
      && src.width == target->width
      && src.height == target->height
      && dst_box->x == 0
      && dst_box->y == 0
      && dst_box->width == target->width
      && dst_box->height == target->height
      && pixman_region32_contains_rectangle(clip, &whole) == PIXMAN_REGION_IN;
}

// Binds the window over the glass (tex.frag CONTENT) for a draw into dst_box.
static void bind_content(
    const struct tex_shader* shader, const struct fx_render_texture_options* content, const struct wlr_box* dst_box
) {
  const struct wlr_render_texture_options* options = &content->base;
  struct wlr_box box;
  struct wlr_fbox src;
  wlr_render_texture_options_get_dst_box(options, &box);
  wlr_render_texture_options_get_src_box(options, &src);
  src.x /= options->texture->width;
  src.y /= options->texture->height;
  src.width /= options->texture->width;
  src.height /= options->texture->height;
  float m[9];
  make_tex_matrix(m, options->transform, &src);
  // The unit square is the glass's box; the window's texture matrix takes the window's.
  const float scale_x = (float)dst_box->width / (float)box.width;
  const float scale_y = (float)dst_box->height / (float)box.height;
  const float left = (float)(dst_box->x - box.x) / (float)box.width;
  const float top = (float)(dst_box->y - box.y) / (float)box.height;
  const float proj[9] = {
      m[0] * scale_x, m[1] * scale_y, m[0] * left + m[1] * top + m[2],
      m[3] * scale_x, m[4] * scale_y, m[3] * left + m[4] * top + m[5],
      0.0f,           0.0f,           1.0f,
  };
  glUniformMatrix3fv(shader->content.proj, 1, GL_FALSE, proj);
  // Unit 4: units 0 to 3 hold the texture, the colour LUT, the lens and the blur's source.
  glUniform1i(shader->content.tex, 4);
  glUniform1f(shader->content.alpha, wlr_render_texture_options_get_alpha(options));
  glUniform1i(shader->content.corners, !fx_corner_fradii_is_empty(&content->corners));
  glUniform1f(shader->content.solid, fx_get_texture(options->texture)->has_alpha ? 0.0f : 1.0f);
  const GLint filter = options->filter_mode == WLR_SCALE_FILTER_NEAREST ? GL_NEAREST : GL_LINEAR;
  glActiveTexture(GL_TEXTURE4);
  glBindTexture(GL_TEXTURE_2D, fx_get_texture(options->texture)->tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glActiveTexture(GL_TEXTURE0);
}

static bool ensure_tex_job(void* shader) { return ensure_tex_program(shader); }
static bool ensure_glass_job(void* shader) { return ensure_glass_program(shader); }
static bool ensure_blur2_composite_job(void* shader) { return ensure_blur2_composite_program(shader); }

static struct tex_shader* select_ready_window_glass(
    struct fx_renderer* renderer, enum fx_tex_shader_source source, bool clamp, bool flares
) {
  const enum fx_tex_shader_source sources[2] = {
      source, source == SHADER_SOURCE_TEXTURE_RGBA ? SHADER_SOURCE_TEXTURE_RGBX : SHADER_SOURCE_TEXTURE_RGBA
  };
  const int source_count = source == SHADER_SOURCE_TEXTURE_EXTERNAL ? 1 : 2;
  const bool clamps[2] = {clamp, false};
  const int clamp_count = clamp ? 2 : 1;
  const bool flare_opts[2] = {flares, false};
  const int flare_count = flares ? 2 : 1;
  // Prefer the same shape/clamp across 2D formats (RGBA is identical for XBGR8888; RGBX keeps edge light on opaque
  // blur targets) before dropping flares or clamp. Never mix EXTERNAL with 2D samplers.
  for (int f = 0; f < flare_count; ++f) {
    for (int c = 0; c < clamp_count; ++c) {
      for (int s = 0; s < source_count; ++s) {
        struct tex_shader* candidate =
            fx_renderer_select_window_glass(renderer, sources[s], clamps[c], flare_opts[f]);
        if (program_ready(&candidate->variant.state)) {
          return candidate;
        }
      }
    }
  }
  return NULL;
}

void fx_render_pass_add_texture(struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options) {
  if (render_texture_corner_split(pass, fx_options) || render_texture_glass_split(pass, fx_options)) {
    return;
  }
  const struct fx_render_texture_options* content = fx_options->content;
  const struct wlr_render_texture_options* options = &fx_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_texture* texture = texture_to_draw(options);

  const bool is_window_glass = fx_is_window_glass(
      fx_options->liquid, fx_options->rim, fx_options->merge.count, fx_options->liquid_rotation
  );
  const bool is_special_shape = fx_options->merge.count >= 2 || fx_options->liquid_rotation != 0.0f;
  bool use_effects = !fx_corner_fradii_is_empty(&fx_options->corners)
      || clipped_fregion_is_valid(&fx_options->clipped_region)
      || fx_options->liquid_exact_clip
      || is_window_glass;
  // A non-empty sample box selects the clamp variant. Everything else runs
  // the same fetch as before the clamp existed, so a driver only ever sees
  // the extra uniform on fractionally cropped surfaces.
  bool use_clamp = !wlr_fbox_empty(&fx_options->sample_box);
  // The external shaders have no variant without alpha.
  const bool texture_alpha =
      texture->has_alpha && !(fx_options->ignore_alpha && texture->target == GL_TEXTURE_2D);
  // The curve programs exist only for the plain draw: any other converts in full.
  const struct fx_color_curve* curve =
      use_effects || use_clamp || content != NULL ? NULL : draw_color_curve(pass, fx_options);
  struct tex_shader* shader =
      select_tex_shader(renderer, texture, texture_alpha, use_effects, use_clamp, false, curve != NULL);
  if (curve != NULL && !ensure_tex_program(shader)) {
    curve = NULL;
    shader = select_tex_shader(renderer, texture, texture_alpha, use_effects, use_clamp, false, false);
  }
  // Glass of a joined shape: a blur texture has no sample box; the strength and optimized blur buffers are RGBX.
  const bool flares = corners_flared(&fx_options->corners);
  if (flares) {
    if (shader == &renderer->shaders.tex_effects_rgba) {
      shader = &renderer->shaders.tex_effects_flares_rgba;
    } else if (shader == &renderer->shaders.tex_effects_rgbx) {
      shader = &renderer->shaders.tex_effects_flares_rgbx;
    }
  }

  struct wlr_box dst_box;
  struct wlr_fbox src_fbox;
  wlr_render_texture_options_get_src_box(options, &src_fbox);
  wlr_render_texture_options_get_dst_box(options, &dst_box);
  float alpha = wlr_render_texture_options_get_alpha(options);

  const struct wlr_box* clip_box = &dst_box;
  if (!wlr_box_empty(fx_options->clip_box)) {
    clip_box = fx_options->clip_box;
  }

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  const struct wlr_box clipped_region_box = fx_options->clipped_region.area;
  struct fx_corner_fradii clipped_region_corners = fx_options->clipped_region.corners;
  apply_clip_region(&clip_region, &clipped_region_box, &clipped_region_corners);

  bool draw_glass = false;
  if (content != NULL) {
    shader = use_effects ? &renderer->shaders.tex_content_effects_rgbx : &renderer->shaders.tex_content_rgbx;
    draw_glass = use_effects;
    if (!fx_renderer_use_program(renderer, pass, NULL, &shader->variant.state, ensure_tex_job, shader)) {
      pixman_region32_fini(&clip_region);
      return;
    }
  } else if (is_window_glass) {
    const enum fx_tex_shader_source source = texture->target != GL_TEXTURE_2D ? SHADER_SOURCE_TEXTURE_EXTERNAL
        : texture_alpha                                                     ? SHADER_SOURCE_TEXTURE_RGBA
                                                                            : SHADER_SOURCE_TEXTURE_RGBX;
    struct tex_shader* exact_shader = fx_renderer_select_window_glass(renderer, source, use_clamp, flares);
    struct blur2_composite_shader* composite_wait = pass->glass_composite_wait;
    const bool waiting_composite = composite_wait != NULL
        && atomic_load_explicit(&composite_wait->variant.state, memory_order_acquire) != PROGRAM_FAILED;
    struct tex_shader* ready_window = NULL;
    if (waiting_composite) {
      if (program_ready(&exact_shader->variant.state)) {
        ready_window = exact_shader;
      } else {
        fx_renderer_wait_program(renderer, pass, &clip_region, &composite_wait->variant.state);
        ready_window = select_ready_window_glass(renderer, source, use_clamp, flares);
      }
    } else if (renderer->split_blur_composite_for_test ? ensure_tex_program(exact_shader)
                                                       : fx_renderer_use_program(
                                                             renderer, pass, &clip_region, &exact_shader->variant.state,
                                                             ensure_tex_job, exact_shader
                                                         )) {
      ready_window = exact_shader;
    } else {
      ready_window = select_ready_window_glass(renderer, source, use_clamp, flares);
    }
    if (ready_window != NULL) {
      shader = ready_window;
      draw_glass = true;
    } else if (is_special_shape) {
      pixman_region32_fini(&clip_region);
      return;
    }
    if (!draw_glass
        && !fx_renderer_use_program(renderer, pass, &clip_region, &shader->variant.state, ensure_tex_job, shader)) {
      pixman_region32_fini(&clip_region);
      return;
    }
  } else if (!ensure_tex_program(shader)) {
    pixman_region32_fini(&clip_region);
    return;
  }

  src_fbox.x /= options->texture->width;
  src_fbox.y /= options->texture->height;
  src_fbox.width /= options->texture->width;
  src_fbox.height /= options->texture->height;

  // Texel centers of the first and last sampleable texel, so a clamped
  // coordinate lands on a texel rather than between two.
  const struct wlr_fbox sample_box = fx_options->sample_box;
  const float sample_bounds[4] = {
      (sample_box.x + 0.5) / options->texture->width,
      (sample_box.y + 0.5) / options->texture->height,
      (sample_box.x + sample_box.width - 0.5) / options->texture->width,
      (sample_box.y + sample_box.height - 0.5) / options->texture->height,
  };

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("dst_box (WxH, X, Y): %dx%d, %d, %d", dst_box.width, dst_box.height, dst_box.x, dst_box.y);
  TRACY_ZONE_TEXT_f("clip_box (WxH, X, Y): %dx%d, %d, %d", clip_box->width, clip_box->height, clip_box->x, clip_box->y);
  TRACY_ZONE_TEXT_f("src_box (WxH, X, Y): %lfx%lf, %lf, %lf", src_fbox.width, src_fbox.height, src_fbox.x, src_fbox.y);
  TRACY_ZONE_TEXT_f(
      "Shader Type: %s",
      curve != NULL ? "Curve"
      : use_effects ? (shader == &renderer->shaders.tex_effects_rgba       ? "Effects RGBA"
                         : shader == &renderer->shaders.tex_effects_rgbx ? "Effects RGBX"
                                                                         : "Effects EXT")
                  : (shader == &renderer->shaders.tex_rgba       ? "RGBA"
                         : shader == &renderer->shaders.tex_rgbx ? "RGBX"
                                                                 : "EXT")
  );
  push_fx_debug(renderer);

  if (options->wait_timeline != NULL
      && !fx_render_pass_wait_timeline(pass, options->wait_timeline, options->wait_point)) {
    pixman_region32_fini(&clip_region);
    TRACY_BOTH_ZONES_END_FAIL;
    return;
  }

  bool has_alpha = texture_alpha || alpha < 1.0 || use_effects;
  TRACY_ZONE_TEXT_f("Has Alpha: %d", has_alpha);
  setup_blending(!has_alpha ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode);
  if (fx_options->erase) {
    glEnable(GL_BLEND);
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
  }

  render_pass_mark_updated(pass, &dst_box, &clip_region);

  const struct tex_common_state common = {
      .sample_bounds = sample_bounds,
      .luminances = fx_options->luminances,
      .tint_mix = fx_options->tint_mix,
      .source_texture = fx_options->source_texture,
      .source_mix = fx_options->source_mix,
      .discard_transparent = fx_options->discard_transparent,
      .use_clamp = use_clamp,
      .map_hdr_to_sdr = fx_options->map_hdr_to_sdr,
      .curve = curve,
  };
  const bool source = bind_tex_common(pass, shader, texture, options, alpha, &common);
  if (content != NULL) {
    bind_content(shader, content, &dst_box);
  }

  if (use_effects) {
    struct fx_corner_fradii corners = fx_options->corners;
    const float* frac = fx_options->liquid_frac;
    const bool exact = liquid_outline_clips(
        fx_options->liquid_exact_clip, &fx_options->liquid_box, clip_box, frac, fx_options->liquid_rotation
    );
    const struct wlr_box* outline = exact ? &fx_options->liquid_box : clip_box;
    if (exact) {
      corners = (struct fx_corner_fradii){
          fx_options->liquid_radius, fx_options->liquid_radius, fx_options->liquid_radius, fx_options->liquid_radius};
    }
    glUniform2f(shader->effects.size, outline->width + (exact ? frac[2] : 0.0f),
                outline->height + (exact ? frac[3] : 0.0f));
    glUniform2f(shader->effects.position, outline->x + (exact ? frac[0] : 0.0f), outline->y + (exact ? frac[1] : 0.0f));
    glUniform1i(shader->effects.exact_outline, exact);
    uniform_corner_radii_set(&shader->effects.radius, &corners);
    if (shader->effects.flare_across >= 0) {
      glUniform1i(shader->effects.flare_across, fx_options->flare_across);
    }

    glUniform2f(shader->effects.clip_size, clipped_region_box.width, clipped_region_box.height);
    glUniform2f(shader->effects.clip_position, clipped_region_box.x, clipped_region_box.y);
    uniform_corner_radii_set(&shader->effects.clip_radius, &clipped_region_corners);
    if (draw_glass) {
      glUniform1f(shader->effects.liquid, fx_options->liquid);
      glUniform1f(shader->effects.rim, fx_options->rim);
      const bool liquid_shape = !wlr_box_empty(&fx_options->liquid_box);
      const struct wlr_box liquid_box = liquid_shape ? fx_options->liquid_box : *clip_box;
      const float* lfrac = liquid_shape ? fx_options->liquid_frac : (const float[4]){0.0f, 0.0f, 0.0f, 0.0f};
      glUniform2f(shader->effects.liquid_size, liquid_box.width + lfrac[2], liquid_box.height + lfrac[3]);
      glUniform2f(shader->effects.liquid_position, liquid_box.x + lfrac[0], liquid_box.y + lfrac[1]);
      glUniform1f(shader->effects.liquid_radius, liquid_shape ? fx_options->liquid_radius : -1.0f);
      const float effects_rotation = liquid_shape ? fx_options->liquid_rotation : 0.0f;
      glUniform2f(shader->effects.liquid_rotation, cosf(effects_rotation), sinf(effects_rotation));
      glUniform1f(shader->effects.liquid_scale, fx_options->liquid_scale > 0.0f ? fx_options->liquid_scale : 1.0f);
      glUniform4fv(shader->effects.light, 1, fx_options->light);
      set_liquid_merge(shader->effects.liquid_count, shader->effects.liquid_shapes, shader->effects.liquid_radii,
                       shader->effects.liquid_merge, shader->effects.liquid_size, &fx_options->merge);
      const int texel_size = fx_options->texel_size > 0 ? fx_options->texel_size : 1;
      glUniform2f(
          shader->effects.liquid_texel, 1.0f / (float)(texture->wlr_texture.width * texel_size),
          1.0f / (float)(texture->wlr_texture.height * texel_size)
      );
      // Unit 2: units 0 and 1 hold the source and the colour LUT.
      glUniform1i(shader->effects.lens_tex, 2);
      const bool lens = fx_options->lens_texture != NULL && fx_options->lens > 0.0f;
      glUniform1f(shader->effects.lens, lens ? fx_options->lens : 0.0f);
      float grade[16];
      blur_grade_matrix(lens ? fx_options->lens_grade : NULL, grade);
      glUniformMatrix4fv(shader->effects.lens_grade, 1, GL_FALSE, grade);
      glUniform1i(shader->effects.lens_grade_tf, linear_sdr_tf(pass));
      glUniform1i(shader->effects.bend_inside, fx_options->bend_inside);
      if (lens) {
        struct fx_texture* lens_texture = fx_get_texture(fx_options->lens_texture);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, lens_texture->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glActiveTexture(GL_TEXTURE0);
      }
    }
  }

  set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
  set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);

  render(&dst_box, &clip_region, shader->pos_attrib);
  if (fx_options->erase) {
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  }
  if (pass->optimized_source_parent != NULL
      && !use_effects
      && !has_alpha
      && texture_draw_copies_target(pass, fx_options, &dst_box, &clip_region)) {
    pass->optimized_source_copy = texture;
  }
  pixman_region32_fini(&clip_region);

  if (draw_glass && fx_options->lens_texture != NULL) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  if (source) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  if (content != NULL) {
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  glBindTexture(texture->target, 0);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// Copies the homography with the sign that gives the card centre a positive w; false when it is degenerate.
static bool persp_normalize(const float in[9], float out[9]) {
  const float center_w = in[6] * 0.5f + in[7] * 0.5f + in[8];
  if (fabsf(center_w) <= 1e-6f) {
    return false;
  }
  const float sign = center_w < 0.0f ? -1.0f : 1.0f;
  for (int i = 0; i < 9; i++) {
    out[i] = sign * in[i];
  }
  return true;
}

// Buffer-space bounds of the unit-card rectangle [u0, u1] x [v0, v1]; false when a corner reaches the eye plane.
static bool persp_project_bounds(const float h[9], float u0, float v0, float u1, float v1, struct wlr_box* box) {
  const float uv[4][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
  float min_x = INFINITY, min_y = INFINITY, max_x = -INFINITY, max_y = -INFINITY;
  for (int i = 0; i < 4; i++) {
    const float w = h[6] * uv[i][0] + h[7] * uv[i][1] + h[8];
    if (w <= 1e-4f) {
      return false;
    }
    const float sx = (h[0] * uv[i][0] + h[1] * uv[i][1] + h[2]) / w;
    const float sy = (h[3] * uv[i][0] + h[4] * uv[i][1] + h[5]) / w;
    min_x = fminf(min_x, sx);
    min_y = fminf(min_y, sy);
    max_x = fmaxf(max_x, sx);
    max_y = fmaxf(max_y, sy);
  }
  const int x0 = (int)floorf(min_x);
  const int y0 = (int)floorf(min_y);
  const int x1 = (int)ceilf(max_x);
  const int y1 = (int)ceilf(max_y);
  if (x1 <= x0 || y1 <= y0) {
    return false;
  }
  *box = (struct wlr_box){.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0};
  return true;
}

static void persp_mvp(float mvp[16], const float projection[9], const float h[9]) {
  float m3[9];
  wlr_matrix_multiply(m3, projection, h);
  const float out[16] = {
      m3[0], m3[1], 0.0f, m3[2], m3[3], m3[4], 0.0f, m3[5], 0.0f, 0.0f, 1.0f, 0.0f, m3[6], m3[7], 0.0f, m3[8],
  };
  memcpy(mvp, out, sizeof(out));
}

// Two target pixels in unit-card lengths along each axis, for edge antialiasing; false when a corner reaches the eye.
static bool persp_edge_margin(const float h[9], float* margin_u, float* margin_v) {
  static const float unit_uv[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
  float unpadded_x[4], unpadded_y[4];
  for (int i = 0; i < 4; i++) {
    const float u = unit_uv[i][0], v = unit_uv[i][1];
    const float w = h[6] * u + h[7] * v + h[8];
    if (w <= 1e-4f) {
      return false;
    }
    unpadded_x[i] = (h[0] * u + h[1] * v + h[2]) / w;
    unpadded_y[i] = (h[3] * u + h[4] * v + h[5]) / w;
  }

  const float min_buf_w = fminf(
      hypotf(unpadded_x[1] - unpadded_x[0], unpadded_y[1] - unpadded_y[0]),
      hypotf(unpadded_x[2] - unpadded_x[3], unpadded_y[2] - unpadded_y[3])
  );
  const float min_buf_h = fminf(
      hypotf(unpadded_x[3] - unpadded_x[0], unpadded_y[3] - unpadded_y[0]),
      hypotf(unpadded_x[2] - unpadded_x[1], unpadded_y[2] - unpadded_y[1])
  );
  *margin_u = 2.0f / fmaxf(min_buf_w, 1.0f);
  *margin_v = 2.0f / fmaxf(min_buf_h, 1.0f);
  return true;
}

// The padded unit-card rectangle the perspective texture draws (room for the ring and edge antialiasing) and its
// bounds; `h` is normalized.
static bool persp_texture_quad(
    const float h[9], float card_width, float card_height, float border_width, float uv[4], struct wlr_box* box
) {
  float margin_u, margin_v;
  if (!persp_edge_margin(h, &margin_u, &margin_v)) {
    return false;
  }
  const float border_px = fmaxf(border_width, 0.0f);
  const float pad_u = fminf((border_px / card_width) + margin_u, 0.45f);
  const float pad_v = fminf((border_px / card_height) + margin_v, 0.45f);

  uv[0] = -pad_u;
  uv[1] = -pad_v;
  uv[2] = 1.0f + pad_u;
  uv[3] = 1.0f + pad_v;
  return persp_project_bounds(h, uv[0], uv[1], uv[2], uv[3], box);
}

// The unit-card rectangle `inset` card pixels and the antialiasing margin inside every side; false when none is left.
static bool persp_body_quad(const float h[9], float card_width, float card_height, float inset, float uv[4]) {
  float margin_u, margin_v;
  if (!persp_edge_margin(h, &margin_u, &margin_v)) {
    return false;
  }
  const float inset_u = fmaxf(inset, 0.0f) / card_width + margin_u;
  const float inset_v = fmaxf(inset, 0.0f) / card_height + margin_v;
  if (inset_u >= 0.5f || inset_v >= 0.5f) {
    return false;
  }
  uv[0] = inset_u;
  uv[1] = inset_v;
  uv[2] = 1.0f - inset_u;
  uv[3] = 1.0f - inset_v;
  return true;
}

#define PERSP_QUAD_VERTS 6
#define PERSP_RING_VERTS 24

static void persp_quad_verts(const float uv[4], GLfloat verts[PERSP_QUAD_VERTS * 2]) {
  const GLfloat quad[PERSP_QUAD_VERTS * 2] = {
      uv[0], uv[1], uv[2], uv[1], uv[0], uv[3], uv[2], uv[1], uv[2], uv[3], uv[0], uv[3],
  };
  memcpy(verts, quad, sizeof(quad));
}

// `outer` without `hole`. Its triangles meet only at whole edges, so no pixel between two of them is missed or drawn
// twice.
static void persp_ring_verts(const float outer[4], const float hole[4], GLfloat verts[PERSP_RING_VERTS * 2]) {
  const GLfloat o[4][2] = {{outer[0], outer[1]}, {outer[2], outer[1]}, {outer[2], outer[3]}, {outer[0], outer[3]}};
  const GLfloat i[4][2] = {{hole[0], hole[1]}, {hole[2], hole[1]}, {hole[2], hole[3]}, {hole[0], hole[3]}};
  for (int side = 0; side < 4; side++) {
    const int next = (side + 1) % 4;
    const GLfloat* corners[PERSP_QUAD_VERTS] = {o[side], o[next], i[side], o[next], i[next], i[side]};
    for (int v = 0; v < PERSP_QUAD_VERTS; v++) {
      memcpy(&verts[(side * PERSP_QUAD_VERTS + v) * 2], corners[v], 2 * sizeof(GLfloat));
    }
  }
}

// Draws the whole mesh once per scissor box, so 1/w interpolation stays continuous across partial damage.
static void persp_draw(GLint pos_attrib, const GLfloat* verts, int count, const pixman_box32_t* rects, int rects_len) {
  glEnableVertexAttribArray(pos_attrib);
  glVertexAttribPointer(pos_attrib, 2, GL_FLOAT, GL_FALSE, 0, verts);
  glEnable(GL_SCISSOR_TEST);
  for (int i = 0; i < rects_len; i++) {
    const pixman_box32_t* r = &rects[i];
    glScissor(r->x1, r->y1, r->x2 - r->x1, r->y2 - r->y1);
    glDrawArrays(GL_TRIANGLES, 0, count);
  }
  glDisable(GL_SCISSOR_TEST);
  glDisableVertexAttribArray(pos_attrib);
}

// The rectangle the perspective shadow draws and its bounds: the caster shifted by the offset plus three sigma on
// every side; `h` is normalized.
static bool persp_shadow_quad(
    const float h[9], float card_width, float card_height, float offset_x, float offset_y, float blur_sigma,
    float uv[4], struct wlr_box* box
) {
  const float reach = 3.0f * blur_sigma;
  uv[0] = -fmaxf(reach - offset_x, 0.0f) / card_width;
  uv[1] = -fmaxf(reach - offset_y, 0.0f) / card_height;
  uv[2] = 1.0f + fmaxf(reach + offset_x, 0.0f) / card_width;
  uv[3] = 1.0f + fmaxf(reach + offset_y, 0.0f) / card_height;
  return persp_project_bounds(h, uv[0], uv[1], uv[2], uv[3], box);
}

bool fx_perspective_texture_bounds(
    const float homography[9], float card_width, float card_height, float border_width, struct wlr_box* box
) {
  float h[9], uv[4];
  return card_width > 0.0f
      && card_height > 0.0f
      && persp_normalize(homography, h)
      && persp_texture_quad(h, card_width, card_height, border_width, uv, box);
}

bool fx_perspective_shadow_bounds(
    const float homography[9], float card_width, float card_height, float offset_x, float offset_y, float blur_sigma,
    struct wlr_box* box
) {
  float h[9], uv[4];
  return card_width > 0.0f
      && card_height > 0.0f
      && blur_sigma > 0.0f
      && persp_normalize(homography, h)
      && persp_shadow_quad(h, card_width, card_height, offset_x, offset_y, blur_sigma, uv, box);
}

bool fx_perspective_solid_box(
    const float homography[9], float card_width, float card_height, float corner_radius, struct wlr_box* box
) {
  float h[9], uv[4];
  if (card_width <= 0.0f
      || card_height <= 0.0f
      || !persp_normalize(homography, h)
      || !persp_body_quad(h, card_width, card_height, corner_radius, uv)) {
    return false;
  }
  const float corner[4][2] = {{uv[0], uv[1]}, {uv[2], uv[1]}, {uv[2], uv[3]}, {uv[0], uv[3]}};
  float x[4], y[4];
  for (int i = 0; i < 4; i++) {
    const float w = h[6] * corner[i][0] + h[7] * corner[i][1] + h[8];
    if (w <= 1e-4f) {
      return false;
    }
    x[i] = (h[0] * corner[i][0] + h[1] * corner[i][1] + h[2]) / w;
    y[i] = (h[3] * corner[i][0] + h[4] * corner[i][1] + h[5]) / w;
  }
  // Between the inner ends of all four sides, so inside each of them; a mirrored or turned card gives an empty box.
  const int x0 = (int)ceilf(fmaxf(x[0], x[3]));
  const int y0 = (int)ceilf(fmaxf(y[0], y[1]));
  const int x1 = (int)floorf(fminf(x[1], x[2]));
  const int y1 = (int)floorf(fminf(y[2], y[3]));
  if (x1 <= x0 || y1 <= y0) {
    return false;
  }
  *box = (struct wlr_box){.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0};
  return true;
}

void fx_render_pass_add_perspective_texture(
    struct fx_gles_render_pass* pass, const struct fx_render_perspective_texture_options* options
) {
  if (pass == NULL
      || options == NULL
      || options->base.texture == NULL
      || options->card_width <= 0.0f
      || options->card_height <= 0.0f) {
    return;
  }

  float h[9];
  if (!persp_normalize(options->homography, h)) {
    return;
  }

  static const float unit_uv[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
  float pad_uv[4];
  struct wlr_box dst_box;
  const float border_px = fmaxf(options->border_width, 0.0f);
  const float halo_px = fmaxf(options->halo_width, 0.0f);
  if (!persp_texture_quad(h, options->card_width, options->card_height, border_px + halo_px, pad_uv, &dst_box)) {
    return;
  }
  const struct wlr_render_texture_options* base = &options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_texture* texture = texture_to_draw(base);
  struct tex_shader* shader = select_tex_shader(renderer, texture, texture->has_alpha, false, true, true, false);
  if (!ensure_tex_program(shader)) {
    return;
  }

  pixman_region32_t clip_region;
  pixman_region32_init_rect(&clip_region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  if (base->clip != NULL) {
    pixman_region32_intersect(&clip_region, &clip_region, base->clip);
  }
  int rects_len = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(&clip_region, &rects_len);
  if (rects_len == 0) {
    pixman_region32_fini(&clip_region);
    return;
  }

  struct wlr_fbox src_fbox;
  wlr_render_texture_options_get_src_box(base, &src_fbox);
  src_fbox.x /= base->texture->width;
  src_fbox.y /= base->texture->height;
  src_fbox.width /= base->texture->width;
  src_fbox.height /= base->texture->height;

  float tex_matrix[9];
  make_tex_matrix(tex_matrix, base->transform, &src_fbox);

  float sample_bounds[4];
  if (!wlr_fbox_empty(&options->sample_box)) {
    sample_bounds[0] = (options->sample_box.x + 0.5f) / base->texture->width;
    sample_bounds[1] = (options->sample_box.y + 0.5f) / base->texture->height;
    sample_bounds[2] = (options->sample_box.x + options->sample_box.width - 0.5f) / base->texture->width;
    sample_bounds[3] = (options->sample_box.y + options->sample_box.height - 0.5f) / base->texture->height;
  } else {
    float umin = INFINITY, vmin = INFINITY, umax = -INFINITY, vmax = -INFINITY;
    for (int i = 0; i < 4; i++) {
      const float tu = tex_matrix[0] * unit_uv[i][0] + tex_matrix[1] * unit_uv[i][1] + tex_matrix[2];
      const float tv = tex_matrix[3] * unit_uv[i][0] + tex_matrix[4] * unit_uv[i][1] + tex_matrix[5];
      umin = fminf(umin, tu);
      vmin = fminf(vmin, tv);
      umax = fmaxf(umax, tu);
      vmax = fmaxf(vmax, tv);
    }
    const float hx = 0.5f / (float)base->texture->width;
    const float hy = 0.5f / (float)base->texture->height;
    sample_bounds[0] = fminf(umin + hx, umax - hx);
    sample_bounds[1] = fminf(vmin + hy, vmax - hy);
    sample_bounds[2] = fmaxf(umin + hx, umax - hx);
    sample_bounds[3] = fmaxf(vmin + hy, vmax - hy);
  }

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("persp dst_box (WxH, X, Y): %dx%d, %d, %d", dst_box.width, dst_box.height, dst_box.x, dst_box.y);
  push_fx_debug(renderer);

  if (base->wait_timeline != NULL && !fx_render_pass_wait_timeline(pass, base->wait_timeline, base->wait_point)) {
    pixman_region32_fini(&clip_region);
    TRACY_BOTH_ZONES_END_FAIL;
    return;
  }

  float alpha = wlr_render_texture_options_get_alpha(base);
  setup_blending(base->blend_mode);
  render_pass_mark_updated(pass, &dst_box, &clip_region);

  static const float kNoTint[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  const struct tex_common_state common = {
      .sample_bounds = sample_bounds,
      .luminances = options->luminances,
      .tint_mix = kNoTint,
      .source_texture = NULL,
      .source_mix = 0.0f,
      .discard_transparent = options->discard_transparent,
      .use_clamp = true,
      .map_hdr_to_sdr = options->map_hdr_to_sdr,
  };
  bind_tex_common(pass, shader, texture, base, alpha, &common);
  glUniformMatrix3fv(shader->tex_proj, 1, GL_FALSE, tex_matrix);

  float mvp[16];
  persp_mvp(mvp, pass->projection_matrix, h);
  glUniformMatrix4fv(shader->mvp, 1, GL_FALSE, mvp);

  const struct wlr_render_color border_col = pass_color(pass, &options->border_color);
  const struct wlr_render_color halo_col = pass_color(pass, &options->halo_color);
  const struct wlr_render_color hairline_col = pass_color(pass, &options->hairline_color);
  glUniform2f(shader->persp.card_size, options->card_width, options->card_height);
  uniform_corner_radii_set(&shader->persp.radius, &options->corners);
  glUniform1f(shader->persp.border_width, border_px);
  glUniform4f(shader->persp.border_color, border_col.r, border_col.g, border_col.b, border_col.a);
  glUniform1f(shader->persp.halo_width, halo_px);
  glUniform4f(shader->persp.halo_color, halo_col.r, halo_col.g, halo_col.b, halo_col.a);
  glUniform1f(shader->persp.hairline_width, fmaxf(options->hairline_width, 0.0f));
  glUniform4f(shader->persp.hairline_color, hairline_col.r, hairline_col.g, hairline_col.b, hairline_col.a);

  // The edge work is for the rim: the body of an opaque card is its plain texture, and at full opacity it needs no
  // blending.
  const struct fx_corner_fradii* corners = &options->corners;
  const float rim = fmaxf(
      options->hairline_width,
      fmaxf(fmaxf(corners->top_left, corners->top_right), fmaxf(corners->bottom_left, corners->bottom_right))
  );
  struct tex_shader* body = &renderer->shaders.tex_persp_body_rgbx;
  float body_uv[4];
  const bool plain_body = !options->hollow && shader == &renderer->shaders.tex_persp_rgbx && ensure_tex_program(body);
  const bool split = (options->hollow || plain_body)
      && persp_body_quad(h, options->card_width, options->card_height, rim, body_uv);
  GLfloat verts[PERSP_RING_VERTS * 2];
  if (split) {
    persp_ring_verts(pad_uv, body_uv, verts);
    persp_draw(shader->pos_attrib, verts, PERSP_RING_VERTS, rects, rects_len);
  } else {
    persp_quad_verts(pad_uv, verts);
    persp_draw(shader->pos_attrib, verts, PERSP_QUAD_VERTS, rects, rects_len);
  }
  if (split && plain_body) {
    setup_blending(alpha == 1.0f ? WLR_RENDER_BLEND_MODE_NONE : base->blend_mode);
    bind_tex_common(pass, body, texture, base, alpha, &common);
    glUniformMatrix3fv(body->tex_proj, 1, GL_FALSE, tex_matrix);
    glUniformMatrix4fv(body->mvp, 1, GL_FALSE, mvp);
    persp_quad_verts(body_uv, verts);
    persp_draw(body->pos_attrib, verts, PERSP_QUAD_VERTS, rects, rects_len);
  }

  pixman_region32_fini(&clip_region);
  glBindTexture(texture->target, 0);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// A shadow fainter than half an 8-bit step changes no pixel: a deck that has just begun to open or is ending its close
// draws nothing for it.
static const float kShadowMinAlpha = 0.5f / 255.0f;

// Draws the shadow of a `size` box (it may end inside box's last pixel) into the bound target: the caster is that box
// shrunk by `inset` on every side. `mask` (may be NULL) is the baked shadow to read instead of integrating it.
struct shadow_mask;
static void draw_box_shadow(
    struct fx_renderer* renderer, const float projection[9], const struct wlr_box* box, const float size[2],
    const pixman_region32_t* clip, const struct wlr_render_color* color, float sigma, float inset, float corner_radius,
    const struct wlr_box* cut, const struct fx_corner_fradii* cut_corners, const struct shadow_mask* mask
);

// Measured in sigmas a blurred rounded box is the same at every scale, and four sigmas past its corners it no longer
// changes along a side. So one small mask holds the shadow of every box with the same ratio of radius to sigma,
// whatever its size (baked_shadow in shadow_integral.frag). A box with a side too short for that has a mask for the
// length of that side.
#define SHADOW_MASK_SIGMA 4.0f  // texels
#define SHADOW_MASK_REACH 12.0f // texels around the caster: three sigmas
// A radius that follows an animation walks a short set of masks: half a step moves no pixel by a level.
#define SHADOW_MASK_RADIUS_STEP 0.25f
#define SHADOW_MASK_MAX_TEXELS (192 * 1024)

struct shadow_mask {
  struct wlr_texture* texture; // released after the draw
  GLuint tex;
  float scale;         // texels per px
  float slice_half[2]; // px from a side to the mask's centre
  float extent[2];     // valid texels
  float buffer[2];     // texels of the texture
};

// The buffer size of a mask, in 64 px steps: a new one is an allocation and, on gen9, a CCS clear.
static void shadow_mask_buffer_size(const struct fx_shadow_key* key, int* width, int* height) {
  *width = ((int)ceilf(key->width + 2.0f * SHADOW_MASK_REACH) + 63) & ~63;
  *height = ((int)ceilf(key->height + 2.0f * SHADOW_MASK_REACH) + 63) & ~63;
}

static bool shadow_mask_fits(const struct fx_framebuffer* buffer, const struct fx_shadow_key* key) {
  int width, height;
  shadow_mask_buffer_size(key, &width, &height);
  return buffer != NULL
      && buffer->drm_format == key->format
      && buffer->buffer->width >= width
      && buffer->buffer->height >= height;
}

// The slot of `key`, or NULL when every slot is in use, or for the first use of a mask that is not `cheap`. `*fill` is
// set when the slot must be filled before it is read. A box that changes its size has a new key every frame, so a new
// key first takes an idle slot that one frame alone read and whose buffer it fits.
static struct fx_shadow_cache*
shadow_cache_acquire(struct fx_offscreen_buffers* fbos, const struct fx_shadow_key* key, bool cheap, bool* fill) {
  *fill = false;
  const uint64_t frame = fbos->frame;
  struct fx_shadow_cache* entry = NULL;
  struct fx_shadow_cache* oldest = NULL;
  struct fx_shadow_cache* passing = NULL;
  for (size_t i = 0; i < sizeof(fbos->shadows) / sizeof(fbos->shadows[0]) && entry == NULL; i++) {
    struct fx_shadow_cache* e = &fbos->shadows[i];
    if (e->last_used != 0 && memcmp(&e->key, key, sizeof(*key)) == 0) {
      entry = e;
      continue;
    }
    if (oldest == NULL || e->last_used < oldest->last_used) {
      oldest = e;
    }
    if (!e->held
        && e->last_used != 0
        && frame - e->last_used > 2
        && (passing == NULL || e->last_used < passing->last_used)
        && shadow_mask_fits(e->buffer, key)) {
      passing = e;
    }
  }
  const bool repeated = entry != NULL && frame != entry->last_used && frame - entry->last_used <= 2;
  if (entry == NULL) {
    if (oldest->last_used != 0 && frame - oldest->last_used <= 2) {
      return NULL;
    }
    entry = passing != NULL ? passing : oldest;
    entry->key = *key;
    entry->filled = false;
    entry->held = false;
  } else if (frame != entry->last_used) {
    entry->held = true;
  }
  entry->last_used = frame;
  *fill = !entry->filled;
  return entry->filled || cheap || repeated ? entry : NULL;
}

static bool shadow_cache_fill(struct fx_gles_render_pass* pass, struct fx_shadow_cache* entry) {
  const struct fx_shadow_key* key = &entry->key;
  const float size[2] = {key->width + 2.0f * SHADOW_MASK_REACH, key->height + 2.0f * SHADOW_MASK_REACH};
  const struct wlr_box box = {.width = (int)ceilf(size[0]), .height = (int)ceilf(size[1])};
  int width, height;
  shadow_mask_buffer_size(key, &width, &height);
  if (shadow_mask_fits(entry->buffer, key)) {
    width = entry->buffer->buffer->width;
    height = entry->buffer->buffer->height;
  }
  struct fx_framebuffer* target = ensure_offscreen_buffer_size(pass, &entry->buffer, true, width, height);
  if (target == NULL) {
    return false;
  }
  fx_framebuffer_bind(target);
  glViewport(0, 0, box.width, box.height);
  float projection[9];
  matrix_projection(projection, box.width, box.height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  setup_blending(WLR_RENDER_BLEND_MODE_NONE);
  draw_box_shadow(
      pass->buffer->renderer, projection, &box, size, NULL, &(struct wlr_render_color){.a = 1.0f},
      2.0f * SHADOW_MASK_SIGMA, SHADOW_MASK_REACH, key->radius, &(struct wlr_box){0}, &(struct fx_corner_fradii){0},
      NULL
  );
  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
  entry->filled = true;
  return true;
}

// The mask for the shadow of a `width` x `height` caster blurred by a Gaussian of `sigma`. False when the shader must
// integrate this time. The caller destroys mask->texture.
static bool baked_shadow(
    struct fx_gles_render_pass* pass, float width, float height, float radius, float sigma, struct shadow_mask* mask
) {
  if (pass->fx_offscreen_buffers == NULL || sigma <= 0.0f || width <= 0.0f || height <= 0.0f) {
    return false;
  }
  const float scale = SHADOW_MASK_SIGMA / sigma;
  struct fx_shadow_key key = {
      .radius = SHADOW_MASK_RADIUS_STEP * roundf(fmaxf(radius, 0.0f) * scale / SHADOW_MASK_RADIUS_STEP),
      .format = offscreen_buffer_format(pass, true),
  };
  const float slices = 2.0f * (key.radius + 4.0f * SHADOW_MASK_SIGMA);
  key.width = fminf(slices, width * scale);
  key.height = fminf(slices, height * scale);
  const float extent[2] = {key.width + 2.0f * SHADOW_MASK_REACH, key.height + 2.0f * SHADOW_MASK_REACH};
  const float texels = extent[0] * extent[1];
  if (texels > SHADOW_MASK_MAX_TEXELS) {
    return false;
  }

  bool fill;
  struct fx_shadow_cache* entry =
      shadow_cache_acquire(pass->fx_offscreen_buffers, &key, 2.0f * texels <= width * height, &fill);
  if (entry == NULL || (fill && !shadow_cache_fill(pass, entry))) {
    return false;
  }
  struct wlr_texture* texture = fx_texture_from_buffer(&pass->buffer->renderer->wlr_renderer, entry->buffer->buffer);
  if (texture == NULL) {
    return false;
  }
  const struct fx_texture* fx_tex = fx_get_texture(texture);
  if (fx_tex->target != GL_TEXTURE_2D) {
    wlr_texture_destroy(texture);
    return false;
  }
  *mask = (struct shadow_mask){
      .texture = texture,
      .tex = fx_tex->tex,
      .scale = scale,
      .slice_half = {0.5f * key.width / scale, 0.5f * key.height / scale},
      .extent = {extent[0], extent[1]},
      .buffer = {(float)entry->buffer->buffer->width, (float)entry->buffer->buffer->height},
  };
  return true;
}

static void bind_shadow_mask(const struct shadow_mask_uniforms* uniforms, const struct shadow_mask* mask) {
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, mask->tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glUniform1i(uniforms->texture, 0);
  glUniform1f(uniforms->scale, mask->scale);
  glUniform2fv(uniforms->slice_half, 1, mask->slice_half);
  glUniform1f(uniforms->reach, SHADOW_MASK_REACH);
  glUniform2fv(uniforms->extent, 1, mask->extent);
  glUniform2fv(uniforms->buffer, 1, mask->buffer);
}

void fx_render_pass_add_perspective_box_shadow(
    struct fx_gles_render_pass* pass, const struct fx_render_perspective_shadow_options* options
) {
  if (pass == NULL
      || options == NULL
      || options->card_width <= 0.0f
      || options->card_height <= 0.0f
      || options->blur_sigma <= 0.0f
      || options->color.a < kShadowMinAlpha) {
    return;
  }

  float h[9];
  if (!persp_normalize(options->homography, h)) {
    return;
  }

  float quad[4];
  struct wlr_box box;
  if (!persp_shadow_quad(
          h, options->card_width, options->card_height, options->offset_x, options->offset_y, options->blur_sigma, quad,
          &box
      )) {
    return;
  }
  pixman_region32_t clip_region;
  pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
  if (options->clip != NULL) {
    pixman_region32_intersect(&clip_region, &clip_region, options->clip);
  }
  int rects_len = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(&clip_region, &rects_len);
  if (rects_len == 0) {
    pixman_region32_fini(&clip_region);
    return;
  }

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct box_shadow_persp_shader* shader = &renderer->shaders.box_shadow_persp;
  if (shader->program == 0 && !link_box_shadow_persp_program(shader)) {
    wlr_log(WLR_ERROR, "Could not link perspective box shadow shader");
    pixman_region32_fini(&clip_region);
    return;
  }
  const struct wlr_render_color color = pass_color(pass, &options->color);
  struct shadow_mask mask = {0};
  const bool baked =
      baked_shadow(pass, options->card_width, options->card_height, options->corner_radius, options->blur_sigma, &mask);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("persp shadow box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  push_fx_debug(renderer);

  render_pass_mark_updated(pass, &box, &clip_region);
  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  glUseProgram(shader->program);
  float mvp[16];
  persp_mvp(mvp, pass->projection_matrix, h);
  glUniformMatrix4fv(shader->mvp, 1, GL_FALSE, mvp);
  glUniform4f(shader->color, color.r, color.g, color.b, color.a);
  glUniform2f(shader->card_size, options->card_width, options->card_height);
  glUniform2f(shader->shadow_offset, options->offset_x, options->offset_y);
  glUniform1f(shader->blur_sigma, options->blur_sigma);
  glUniform1f(shader->corner_radius, options->corner_radius);
  if (baked) {
    bind_shadow_mask(&shader->mask, &mask);
  } else {
    glUniform1f(shader->mask.scale, 0.0f);
  }

  GLfloat verts[PERSP_RING_VERTS * 2];
  float under[4];
  if (persp_body_quad(h, options->card_width, options->card_height, options->corner_radius, under)) {
    persp_ring_verts(quad, under, verts);
    persp_draw(shader->pos_attrib, verts, PERSP_RING_VERTS, rects, rects_len);
  } else {
    persp_quad_verts(quad, verts);
    persp_draw(shader->pos_attrib, verts, PERSP_QUAD_VERTS, rects, rects_len);
  }
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  if (baked) {
    glBindTexture(GL_TEXTURE_2D, 0);
    wlr_texture_destroy(mask.texture);
  }

  pixman_region32_fini(&clip_region);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// Backdrop blur inside a captured group must see the scene beneath the group,
// plus already rendered siblings in every enclosing capture, not transparent
// scratch storage. Build that view without applying the pending parent effects.
// `bounds` (may be NULL = whole buffer) limits the rebuild to what the caller reads: a full-output clear and copy per
// glass node per frame costs more than the blur itself on a low-end GPU.
static struct fx_framebuffer* animation_backdrop(struct fx_gles_render_pass* pass, const pixman_region32_t* bounds) {
  if (pass->animation_depth == 0) {
    return pass->buffer;
  }
  struct fx_framebuffer* saved = pass->buffer;
  struct fx_framebuffer* target = ensure_offscreen_buffer(pass, &target_buffers(pass)->animation_backdrop, true);
  if (target == NULL) {
    return saved;
  }
  pass->buffer = target;
  fx_framebuffer_bind(target);
  frame_stats.backdrop_rebuilds++;
  frame_stats.backdrop_px += bounds != NULL ? region_area(bounds)
                                            : (uint64_t)target->buffer->width * (uint64_t)target->buffer->height;
  if (bounds != NULL) {
    struct wlr_render_rect_options clear = {
        .box = {.width = target->buffer->width, .height = target->buffer->height},
        .color = {0, 0, 0, 0},
        .clip = bounds,
        .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
    };
    struct fx_render_rect_options fx_clear = fx_render_rect_options_default(&clear);
    fx_render_pass_add_rect(pass, &fx_clear);
  } else {
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  for (unsigned i = pass->isolation_depth; i <= pass->animation_depth; i++) {
    struct fx_framebuffer* layer = i == pass->animation_depth ? saved : pass->animation_parents[i];
    struct wlr_box layer_box = {.width = layer->buffer->width, .height = layer->buffer->height};
    for (unsigned j = i; j < pass->animation_depth; j++) {
      layer_box.x -= pass->animation_boxes[j].x;
      layer_box.y -= pass->animation_boxes[j].y;
    }
    struct wlr_texture* texture = fx_texture_from_buffer(&target->renderer->wlr_renderer, layer->buffer);
    if (texture == NULL) {
      pass->animation_failed = true;
      continue;
    }
    fx_framebuffer_bind(target);
    struct wlr_render_texture_options options = {
        .texture = texture,
        .dst_box = layer_box,
        .clip = bounds,
        .transfer_function =
            pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : WLR_COLOR_TRANSFER_FUNCTION_SRGB,
        .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
    };
    struct fx_render_texture_options fx_options = fx_render_texture_options_default(&options);
    fx_render_pass_add_texture(pass, &fx_options);
    wlr_texture_destroy(texture);
  }
  pass->buffer = saved;
  fx_framebuffer_bind(saved);
  return target;
}

void fx_render_pass_add_rect(struct fx_gles_render_pass* pass, const struct fx_render_rect_options* fx_options) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  const struct wlr_render_color converted_color = pass_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);

  const bool should_clip = clipped_fregion_is_valid(&fx_options->clipped_region);

  enum wlr_render_blend_mode blend_mode =
      (color->a == 1.0 && !should_clip) ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode;
  const bool use_fast_clear = blend_mode == WLR_RENDER_BLEND_MODE_NONE
      && // includes check for `should_clip`
      options->clip == NULL
      && box.x == 0
      && box.y == 0
      && box.width == wlr_buffer->width
      && box.height == wlr_buffer->height;

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f("Color RGBA: %f, %f, %f, %f", color->r, color->g, color->b, color->a);
  TRACY_ZONE_TEXT_f("Use fast clear optimization: %d", use_fast_clear);

  push_fx_debug(renderer);
  if (use_fast_clear) {
    render_pass_mark_updated(pass, &box, NULL);
    glClearColor(color->r, color->g, color->b, color->a);
    glClear(GL_COLOR_BUFFER_BIT);
  } else {
    const struct wlr_box* clipped_region_box = &fx_options->clipped_region.area;
    const struct fx_corner_fradii* clipped_region_corners = &fx_options->clipped_region.corners;

    TRACY_ZONE_TEXT_f(
        "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box->width, clipped_region_box->height,
        clipped_region_box->x, clipped_region_box->y
    );
    TRACY_ZONE_TEXT_f(
        "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left,
        clipped_region_corners->top_right, clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
    );

    pixman_region32_t clip_region;
    if (options->clip) {
      pixman_region32_init(&clip_region);
      pixman_region32_copy(&clip_region, options->clip);
    } else {
      pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
    }

    apply_clip_region(&clip_region, clipped_region_box, clipped_region_corners);
    render_pass_mark_updated(pass, &box, &clip_region);
    frame_stats.rects += pixman_region32_n_rects(&clip_region);
    frame_stats.rect_px += region_area(&clip_region);

    setup_blending(blend_mode);
    struct quad_shader* shader = should_clip ? &renderer->shaders.quad_clip : &renderer->shaders.quad;
    glUseProgram(shader->program);
    set_proj_matrix(shader->proj, pass->projection_matrix, &box);
    glUniform4f(shader->color, color->r, color->g, color->b, color->a);
    if (should_clip) {
      glUniform2f(shader->effects.clip_size, clipped_region_box->width, clipped_region_box->height);
      glUniform2f(shader->effects.clip_position, clipped_region_box->x, clipped_region_box->y);
      uniform_corner_radii_set(&shader->effects.clip_radius, clipped_region_corners);
    }
    render(&box, &clip_region, shader->pos_attrib);

    pixman_region32_fini(&clip_region);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rect_grad(
    struct fx_gles_render_pass* pass, const struct fx_render_rect_grad_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  if (renderer->shaders.quad_grad.max_len <= fx_options->gradient.count) {
    const int max_len = fx_options->gradient.count < GRADIENT_MIN_COLORS ? GRADIENT_MIN_COLORS : fx_options->gradient.count + 1;
    glDeleteProgram(renderer->shaders.quad_grad.program);
    if (!link_quad_grad_program(&renderer->shaders.quad_grad, max_len)) {
      wlr_log(WLR_ERROR, "Could not link gradient shader for %d colors. Aborting renderer", max_len);
      abort();
    }
  }

  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);
  float* gradient_colors = pass_gradient_colors(pass, &fx_options->gradient);
  if (gradient_colors == NULL) {
    return;
  }
  render_pass_mark_updated(pass, &box, options->clip);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f("Gradient:");
  TRACY_ZONE_TEXT_f("\tNum Colors: %d", fx_options->gradient.count);
  TRACY_ZONE_TEXT_f("\tBlend: %d", fx_options->gradient.blend);
  TRACY_ZONE_TEXT_f("\tDegree: %f", fx_options->gradient.degree);
  TRACY_ZONE_TEXT_f(
      "\tType: %s",
      fx_options->gradient.linear == 1       ? "Linear"
          : fx_options->gradient.linear == 2 ? "Conic"
                                             : "Unknown"
  );
  TRACY_ZONE_TEXT_f("\tOrigin: %fx%f", fx_options->gradient.origin[0], fx_options->gradient.origin[1]);
  TRACY_ZONE_TEXT_f(
      "\tRange (WxH, X, Y): %dx%d, %d, %d", fx_options->gradient.range.width, fx_options->gradient.range.height,
      fx_options->gradient.range.x, fx_options->gradient.range.y
  );
  // TODO: Display Colors (not really sure how it works without a scene example...)
  push_fx_debug(renderer);

  setup_blending(options->blend_mode);

  struct quad_grad_shader shader = renderer->shaders.quad_grad;
  glUseProgram(shader.program);

  set_proj_matrix(shader.proj, pass->projection_matrix, &box);
  glUniform4fv(shader.colors, fx_options->gradient.count, gradient_colors);
  glUniform1i(shader.count, fx_options->gradient.count);
  glUniform2f(shader.size, fx_options->gradient.range.width, fx_options->gradient.range.height);
  glUniform1f(shader.degree, fx_options->gradient.degree);
  glUniform1f(shader.linear, fx_options->gradient.linear);
  glUniform1f(shader.blend, fx_options->gradient.blend);
  glUniform2f(shader.grad_box, fx_options->gradient.range.x, fx_options->gradient.range.y);
  glUniform2f(shader.origin, fx_options->gradient.origin[0], fx_options->gradient.origin[1]);

  render(&box, options->clip, shader.pos_attrib);
  if (gradient_colors != fx_options->gradient.colors) {
    free(gradient_colors);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rounded_rect(
    struct fx_gles_render_pass* pass, const struct fx_render_rounded_rect_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  const struct wlr_render_color converted_color = pass_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
  }
  const struct wlr_box* clipped_region_box = &fx_options->clipped_region.area;
  const struct fx_corner_fradii* clipped_region_corners = &fx_options->clipped_region.corners;
  apply_clip_region(&clip_region, clipped_region_box, clipped_region_corners);
  render_pass_mark_updated(pass, &box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box->width, clipped_region_box->height,
      clipped_region_box->x, clipped_region_box->y
  );
  TRACY_ZONE_TEXT_f(
      "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left,
      clipped_region_corners->top_right, clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
  );
  TRACY_ZONE_TEXT_f("Color RGBA: %f, %f, %f, %f", color->r, color->g, color->b, color->a);
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left, clipped_region_corners->top_right,
      clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
  );
  push_fx_debug(renderer);

  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct quad_round_shader shader = renderer->shaders.quad_round;

  glUseProgram(shader.program);

  set_proj_matrix(shader.proj, pass->projection_matrix, &box);
  glUniform4f(shader.color, color->r, color->g, color->b, color->a);

  glUniform2f(shader.size, box.width, box.height);
  glUniform2f(shader.position, box.x, box.y);
  glUniform2f(shader.clip_size, clipped_region_box->width, clipped_region_box->height);
  glUniform2f(shader.clip_position, clipped_region_box->x, clipped_region_box->y);
  uniform_corner_radii_set(&shader.clip_radius, clipped_region_corners);

  struct fx_corner_fradii corners = fx_options->corners;
  uniform_corner_radii_set(&shader.radius, &corners);
  glUniform1f(shader.fade, fx_options->fade);
  glUniform2f(shader.fade_from, fx_options->fade_from[0], fx_options->fade_from[1]);
  glUniform2f(shader.fade_to, fx_options->fade_to[0], fx_options->fade_to[1]);

  render(&box, &clip_region, renderer->shaders.quad_round.pos_attrib);
  pixman_region32_fini(&clip_region);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_border(struct fx_gles_render_pass* pass, const struct fx_render_border_options* options) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct wlr_render_color inner_color = pass_color(pass, &options->inner_color);
  const struct wlr_render_color outer_color = pass_color(pass, &options->outer_color);

  pixman_region32_t clip_region;
  if (options->clip != NULL) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, options->box.x, options->box.y, options->box.width, options->box.height);
  }
  apply_clip_region(&clip_region, &options->clipped_region.area, &options->clipped_region.corners);
  render_pass_mark_updated(pass, &options->box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);
  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct border_shader shader = renderer->shaders.border;
  glUseProgram(shader.program);
  set_proj_matrix(shader.proj, pass->projection_matrix, &options->box);
  glUniform4f(shader.color, outer_color.r, outer_color.g, outer_color.b, outer_color.a);
  glUniform4f(shader.inner_color, inner_color.r, inner_color.g, inner_color.b, inner_color.a);
  glUniform2f(shader.clip_size, options->clipped_region.area.width, options->clipped_region.area.height);
  glUniform2f(shader.clip_position, options->clipped_region.area.x, options->clipped_region.area.y);
  uniform_corner_radii_set(&shader.inner_radius, &options->clipped_region.corners);
  uniform_corner_radii_set(&shader.seam_radius, &options->seam_corners);
  uniform_corner_radii_set(&shader.outer_radius, &options->outer_corners);
  glUniform1f(shader.inner_width, options->inner_width);
  glUniform1f(shader.outer_width, options->outer_width);

  render(&options->box, &clip_region, shader.pos_attrib);
  pixman_region32_fini(&clip_region);
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rounded_rect_grad(
    struct fx_gles_render_pass* pass, const struct fx_render_rounded_rect_grad_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  if (renderer->shaders.quad_grad_round.max_len <= fx_options->gradient.count) {
    const int max_len = fx_options->gradient.count < GRADIENT_MIN_COLORS ? GRADIENT_MIN_COLORS : fx_options->gradient.count + 1;
    glDeleteProgram(renderer->shaders.quad_grad_round.program);
    if (!link_quad_grad_round_program(&renderer->shaders.quad_grad_round, max_len)) {
      wlr_log(WLR_ERROR, "Could not link gradient shader for %d colors. Aborting renderer", max_len);
      abort();
    }
  }

  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);
  float* gradient_colors = pass_gradient_colors(pass, &fx_options->gradient);
  if (gradient_colors == NULL) {
    return;
  }
  render_pass_mark_updated(pass, &box, options->clip);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", fx_options->corners.top_left, fx_options->corners.top_right,
      fx_options->corners.bottom_left, fx_options->corners.bottom_right
  );
  TRACY_ZONE_TEXT_f("Gradient:");
  TRACY_ZONE_TEXT_f("\tNum Colors: %d", fx_options->gradient.count);
  TRACY_ZONE_TEXT_f("\tBlend: %d", fx_options->gradient.blend);
  TRACY_ZONE_TEXT_f("\tDegree: %f", fx_options->gradient.degree);
  TRACY_ZONE_TEXT_f(
      "\tType: %s",
      fx_options->gradient.linear == 1       ? "Linear"
          : fx_options->gradient.linear == 2 ? "Conic"
                                             : "Unknown"
  );
  TRACY_ZONE_TEXT_f("\tOrigin: %fx%f", fx_options->gradient.origin[0], fx_options->gradient.origin[1]);
  TRACY_ZONE_TEXT_f(
      "\tRange (WxH, X, Y): %dx%d, %d, %d", fx_options->gradient.range.width, fx_options->gradient.range.height,
      fx_options->gradient.range.x, fx_options->gradient.range.y
  );
  // TODO: Display Colors (not really sure how it works without a scene example...)
  push_fx_debug(renderer);

  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct quad_grad_round_shader shader = renderer->shaders.quad_grad_round;
  glUseProgram(shader.program);

  set_proj_matrix(shader.proj, pass->projection_matrix, &box);

  glUniform2f(shader.size, box.width, box.height);
  glUniform2f(shader.position, box.x, box.y);

  glUniform4fv(shader.colors, fx_options->gradient.count, gradient_colors);
  glUniform1i(shader.count, fx_options->gradient.count);
  glUniform2f(shader.grad_size, fx_options->gradient.range.width, fx_options->gradient.range.height);
  glUniform1f(shader.degree, fx_options->gradient.degree);
  glUniform1f(shader.linear, fx_options->gradient.linear);
  glUniform1f(shader.blend, fx_options->gradient.blend);
  glUniform2f(shader.grad_box, fx_options->gradient.range.x, fx_options->gradient.range.y);
  glUniform2f(shader.origin, fx_options->gradient.origin[0], fx_options->gradient.origin[1]);

  struct fx_corner_fradii corners = fx_options->corners;
  uniform_corner_radii_set(&shader.radius, &corners);

  render(&box, options->clip, shader.pos_attrib);
  if (gradient_colors != fx_options->gradient.colors) {
    free(gradient_colors);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

static void draw_box_shadow(
    struct fx_renderer* renderer, const float projection[9], const struct wlr_box* box, const float size[2],
    const pixman_region32_t* clip, const struct wlr_render_color* color, float sigma, float inset, float corner_radius,
    const struct wlr_box* cut, const struct fx_corner_fradii* cut_corners, const struct shadow_mask* mask
) {
  const struct box_shadow_shader* shader =
      mask != NULL ? &renderer->shaders.box_shadow_baked : &renderer->shaders.box_shadow;
  glUseProgram(shader->program);
  set_proj_matrix(shader->proj, projection, box);
  glUniform4f(shader->color, color->r, color->g, color->b, color->a);
  glUniform1f(shader->inset, inset);
  glUniform2f(shader->size, size[0], size[1]);
  glUniform2f(shader->position, box->x, box->y);
  if (mask != NULL) {
    bind_shadow_mask(&shader->mask, mask);
  } else {
    glUniform1f(shader->blur_sigma, sigma);
    glUniform1f(shader->corner_radius, corner_radius);
  }
  uniform_corner_radii_set(&shader->clip_radius, cut_corners);
  glUniform2f(shader->clip_position, cut->x, cut->y);
  glUniform2f(shader->clip_size, cut->width, cut->height);
  render(box, clip, shader->pos_attrib);
}

void fx_render_pass_add_box_shadow(
    struct fx_gles_render_pass* pass, const struct fx_render_box_shadow_options* options
) {
  struct fx_renderer* renderer = pass->buffer->renderer;

  struct wlr_box box = options->box;
  assert(box.width > 0 && box.height > 0);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
  }
  const struct wlr_box clipped_region_box = options->clipped_region.area;
  struct fx_corner_fradii clipped_region_corners = options->clipped_region.corners;
  apply_clip_region(&clip_region, &clipped_region_box, &clipped_region_corners);
  render_pass_mark_updated(pass, &box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box.width, clipped_region_box.height, clipped_region_box.x,
      clipped_region_box.y
  );
  TRACY_ZONE_TEXT_f(
      "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners.top_left,
      clipped_region_corners.top_right, clipped_region_corners.bottom_left, clipped_region_corners.bottom_right
  );
  TRACY_ZONE_TEXT_f("Shadow Options:");
  TRACY_ZONE_TEXT_f(
      "\tColor RGBA: %f, %f, %f, %f", options->color.r, options->color.g, options->color.b, options->color.a
  );
  TRACY_ZONE_TEXT_f("\tBlur Sigma: %f", options->blur_sigma);
  push_fx_debug(renderer);

  const struct wlr_render_color converted_color = pass_color(pass, &options->color);
  // The caster is the box shrunk by the blur, which is two sigmas wide.
  const float inset = options->blur_sigma;
  const float size[2] = {box.width, box.height};
  struct shadow_mask mask;
  const bool baked = baked_shadow(
      pass, size[0] - 2.0f * inset, size[1] - 2.0f * inset, options->corner_radius, 0.5f * options->blur_sigma, &mask
  );
  // The shader writes straight colour: blend it by its alpha.
  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  draw_box_shadow(
      renderer, pass->projection_matrix, &box, size, &clip_region, &converted_color, options->blur_sigma, inset,
      options->corner_radius, &clipped_region_box, &clipped_region_corners, baked ? &mask : NULL
  );
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  if (baked) {
    glBindTexture(GL_TEXTURE_2D, 0);
    wlr_texture_destroy(mask.texture);
  }
  pixman_region32_fini(&clip_region);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// Renders the blur for each damaged rect and swaps the buffer. A non-NULL
// blur_with_effects_shader also applies the blur effects when they are enabled.
// The last upsample reads the half-resolution level once per pixel: its kernel holds 8 % of the blur's variance after two
// passes and 2 % after three, for eight reads at full resolution. blur_widen_for_single_read puts it into the others.
static bool blur_reads_once(const struct blur_data* blur_data) { return blur_data->num_passes >= 2; }

static void blur_widen_for_single_read(struct blur_data* blur_data) {
  if (blur_reads_once(blur_data)) {
    // The kernels' variance in radius^2 (blur_data_sigma), and the last upsample's share of it.
    const float all = (powf(4.0f, (float)blur_data->num_passes) - 1.0f) * 5.0f / 18.0f;
    blur_data->radius *= sqrtf(all / (all - 1.0f / 3.0f));
  }
}

// The colours of role glass, for a glass program in use.
static void set_glass_tone(
    const struct fx_gles_render_pass* pass, const struct glass_shader* shader, const struct fx_glass* glass
) {
  glUniform4fv(shader->white, 1, glass->white);
  glUniform4fv(shader->black, 1, glass->black);
  glUniform2f(shader->state, glass->ink, glass->appear);
  glUniform1i(shader->linear, linear_sdr_tf(pass));
}

// The upsample of blur2 that also gives its result the colours of `glass`.
static struct blur_shader use_toned_upsample(const struct fx_gles_render_pass* pass, const struct fx_glass* glass) {
  const struct glass_shader* shader = &pass->buffer->renderer->shaders.glass[GLASS_INTERIOR];
  glUseProgram(shader->program);
  glUniform1i(shader->reads, GLASS_LEVEL);
  glUniform1f(shader->alpha, 1.0f);
  set_glass_tone(pass, shader, glass);
  return (struct blur_shader){
      .program = shader->program,
      .proj = shader->proj,
      .tex_proj = shader->tex_proj,
      .tex = shader->tex,
      .pos_attrib = shader->pos_attrib,
      .radius = shader->radius,
      .halfpixel = shader->halfpixel,
      .sample_bounds = shader->sample_bounds,
      .level_scale = shader->level_scale,
      .single_tap = shader->single_tap,
  };
}

// The uniforms of a program that draws the last upsample of `blur` into the pass target from its half-resolution level.
static void set_last_upsample(
    const struct fx_gles_render_pass* pass, GLint sample_bounds, GLint halfpixel, GLint level_scale, GLint single_tap,
    GLint radius, const struct fx_texture* level, const struct blur_data* blur
) {
  const float width = level->wlr_texture.width;
  const float height = level->wlr_texture.height;
  glUniform4f(sample_bounds, 0.5f / width, 0.5f / height, 1.0f - 0.5f / width, 1.0f - 0.5f / height);
  glUniform2f(halfpixel, 0.25f / width, 0.25f / height);
  glUniform2f(level_scale, 0.5f * pass->buffer->buffer->width / width, 0.5f * pass->buffer->buffer->height / height);
  glUniform1i(single_tap, blur_reads_once(blur));
  glUniform1f(radius, blur->radius);
}

// Level k of a blur has 1/2^k of the pass target's width and height. Level 0 fills a texture of its own; the others lie
// in the top-left of textures the size of level 1.
static int blur_level_size(int size, int level) { return (size + (1 << level) - 1) >> level; }

// Draws the blur level above or below `level`, the one fx_options current_buffer holds, into `target` (NULL: the other
// scratch texture). `tone` set: an upsample whose result takes the colours of that glass.
static void render_blur_segments(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, struct blur_shader* blur_shader,
    struct blur2_with_effects_shader* blur_with_effects_shader, const struct fx_glass* tone, int level,
    struct fx_framebuffer* target
) {
  struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  struct wlr_render_texture_options* options = &tex_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct blur_data* blur_data = fx_options->blur_data;

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  if (target == NULL) {
    struct fx_target_buffers* buffers = target_buffers(pass);
    target = fx_options->current_buffer == buffers->effects_buffer
        ? buffers->effects_buffer_swapped : buffers->effects_buffer;
  }
  fx_framebuffer_bind(target);
  const struct wlr_box dst_box = {.width = target->buffer->width, .height = target->buffer->height};
  float projection[9];
  matrix_projection(projection, dst_box.width, dst_box.height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  glViewport(0, 0, dst_box.width, dst_box.height);

  options->texture = fx_texture_from_buffer(&renderer->wlr_renderer, fx_options->current_buffer->buffer);
  struct fx_texture* texture = fx_get_texture(options->texture);
  const float width = options->texture->width;
  const float height = options->texture->height;

  glDisable(GL_BLEND);
  glDisable(GL_STENCIL_TEST);

  struct blur_shader* shader = blur_shader;
  struct blur_shader toned;
  if (tone != NULL) {
    toned = use_toned_upsample(pass, tone);
    shader = &toned;
  } else if (blur_with_effects_shader && blur_data_should_parameters_blur_effects(blur_data)) {
    shader = &blur_with_effects_shader->base;

    glUseProgram(shader->program);

    glUniform1f(blur_with_effects_shader->noise, blur_data->noise);
    glUniform1f(blur_with_effects_shader->brightness, blur_data->brightness);
    glUniform1f(blur_with_effects_shader->contrast, blur_data->contrast);
    glUniform1f(blur_with_effects_shader->saturation, blur_data->saturation);
    glUniform1i(blur_with_effects_shader->linear, linear_sdr_tf(pass));
  } else {
    glUseProgram(shader->program);
  }

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);

  switch (options->filter_mode) {
  case WLR_SCALE_FILTER_BILINEAR:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    break;
  case WLR_SCALE_FILTER_NEAREST:
    abort();
  }

  glUniform1i(shader->tex, 0);
  glUniform1f(shader->radius, blur_data->radius);
  // Clamp to the level's edge texels, so the kernel never samples the unused rest of its texture.
  const int level_width = blur_level_size(pass->buffer->buffer->width, level);
  const int level_height = blur_level_size(pass->buffer->buffer->height, level);
  glUniform4f(
      shader->sample_bounds, 0.5f / width, 0.5f / height, (level_width - 0.5f) / width, (level_height - 0.5f) / height
  );

  if (shader == &renderer->shaders.blur1) {
    glUniform2f(shader->halfpixel, 1.0f / width, 1.0f / height);
    glUniform2f(shader->level_scale, 2.0f * dst_box.width / width, 2.0f * dst_box.height / height);
  } else {
    glUniform2f(shader->halfpixel, 0.25f / width, 0.25f / height);
    glUniform2f(shader->level_scale, 0.5f * dst_box.width / width, 0.5f * dst_box.height / height);
    glUniform1i(shader->single_tap, level == 1 && blur_reads_once(blur_data));
  }

  set_proj_matrix(shader->proj, projection, &dst_box);
  set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &(struct wlr_fbox){.width = 1, .height = 1});

  render(&dst_box, options->clip, shader->pos_attrib);

  glBindTexture(texture->target, 0);
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;

  wlr_texture_destroy(options->texture);

  fx_options->current_buffer = target;
}

// The GPU gets the pass's commands each time this much blur is recorded (about 1.5 ms of an HD 520), so that it draws
// while the rest is recorded. A pass with less is one submit, made by the render thread.
#define BLUR_PX_PER_FLUSH 400000

// Blurs the fx_options current_buffer content and returns the blurred framebuffer.
// Returns NULL when the blur parameters reach 0. A non-NULL final_upsample
// leaves the last upsample to the caller: the returned framebuffer then holds
// the half-resolution level, and final_upsample receives the blur parameters
// with the strength applied; `tone` then gives that level the colours of a glass. With a `store`, of the size of the
// finished blur or of its half-resolution level, the result is that store or a scratch image to copy into it.
static struct fx_framebuffer* get_main_buffer_blur(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, struct blur_data* final_upsample,
    const struct fx_glass* tone, struct fx_framebuffer* store
) {
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping getting blur...");
    return NULL;
  }

  struct fx_render_blur_pass_options local_options = *fx_options;
  fx_options = &local_options;

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_box buffer_bounds = {
      0, 0, fx_options->current_buffer->buffer->width, fx_options->current_buffer->buffer->height
  };

  // We don't want to affect the reference blur_data
  struct blur_data blur_data = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
  if (fx_options->blur_strength <= 0 || !is_scene_blur_enabled(&blur_data)) {
    return NULL;
  }
  blur_widen_for_single_read(&blur_data);
  fx_options->blur_data = &blur_data;

  const pixman_region32_t* clip = fx_options->tex_options.base.clip;
  const bool half_store = store != NULL && store->buffer->width != buffer_bounds.width;
  // A single scissor protects a rectangular full-size store. Keep the filtered copy for FP16 and disjoint updates.
  if (store != NULL
      && !half_store
      && (store->drm_format != DRM_FORMAT_XBGR8888 || pixman_region32_n_rects(clip) != 1)) {
    store = NULL;
  }
  const int result_level = final_upsample != NULL || half_store ? 1 : 0;
  struct fx_target_buffers* buffers = target_buffers(pass);
  const int level_width = blur_level_size(buffer_bounds.width, 1);
  const int level_height = blur_level_size(buffer_bounds.height, 1);
  if (ensure_offscreen_buffer_size(pass, &buffers->effects_buffer, true, level_width, level_height) == NULL
      || (blur_data.num_passes > 1
          && ensure_offscreen_buffer_size(pass, &buffers->effects_buffer_swapped, true, level_width, level_height)
              == NULL)
      || (result_level == 0 && store == NULL && ensure_offscreen_buffer(pass, &buffers->finished_blur, true) == NULL)) {
    return NULL;
  }
  struct fx_framebuffer* result = store != NULL ? store : result_level == 0 ? buffers->finished_blur : NULL;

  // The clip and current buffer are already in physical render-target
  // coordinates. The incoming transform belongs to the optional surface mask
  // and must not rotate either the full-framebuffer samples or their damage.
  fx_options->tex_options.base.transform = WL_OUTPUT_TRANSFORM_NORMAL;

  pixman_region32_t damage;
  pixman_region32_init(&damage);
  pixman_region32_copy(&damage, clip);

  wlr_region_expand(&damage, &damage, blur_data_reach(&blur_data));
  // Make sure that the region doesn't expand past the buffer bounds
  pixman_region32_intersect_rect(&damage, &damage, 0, 0, buffer_bounds.width, buffer_bounds.height);
  frame_stats.blurs++;
  const uint64_t blur_px = region_area(&damage);
  frame_stats.blur_px += blur_px;

  // damage region will be scaled, make a temp
  pixman_region32_t scaled_damage;
  pixman_region32_init(&scaled_damage);

  fx_options->tex_options.base.src_box = (struct wlr_fbox){
      0,
      0,
      buffer_bounds.width,
      buffer_bounds.height,
  };
  fx_options->tex_options.base.dst_box = buffer_bounds;
  // Clip the blur to the damage
  fx_options->tex_options.base.clip = &scaled_damage;
  // Artifacts with NEAREST filter
  fx_options->tex_options.base.filter_mode = WLR_SCALE_FILTER_BILINEAR;

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f(
      "dst_box (WxH, X, Y): %dx%d, %d, %d", fx_options->tex_options.base.dst_box.width,
      fx_options->tex_options.base.dst_box.height, fx_options->tex_options.base.dst_box.x,
      fx_options->tex_options.base.dst_box.y
  );
  // clip_box is optional: a shared blur has none.
  const struct wlr_box tracy_clip =
      fx_options->tex_options.clip_box != NULL ? *fx_options->tex_options.clip_box : (struct wlr_box){0};
  TRACY_ZONE_TEXT_f(
      "clip_box (WxH, X, Y): %dx%d, %d, %d", tracy_clip.width, tracy_clip.height, tracy_clip.x, tracy_clip.y
  );
  (void)tracy_clip;
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", fx_options->corners.top_left, fx_options->corners.top_right,
      fx_options->corners.bottom_left, fx_options->corners.bottom_right
  );
  TRACY_ZONE_TEXT_f(
      "src_box (WxH, X, Y): %lfx%lf, %lf, %lf", fx_options->tex_options.base.src_box.width,
      fx_options->tex_options.base.src_box.height, fx_options->tex_options.base.src_box.x,
      fx_options->tex_options.base.src_box.y
  );
  TRACY_ZONE_TEXT_f("Ignore Alpha: %f", fx_options->ignore_alpha);
  TRACY_ZONE_TEXT_f("Discard Transparent: %f", fx_options->tex_options.discard_transparent);
  TRACY_ZONE_TEXT_f("Use Optimized Blur: %d", fx_options->use_optimized_blur);
  TRACY_ZONE_TEXT_f("Blur Options:");
  TRACY_ZONE_TEXT_f("\tNum Blur Passes: %d", fx_options->blur_data->num_passes);
  TRACY_ZONE_TEXT_f("\tBlur Radius: %f", fx_options->blur_data->radius);
  TRACY_ZONE_TEXT_f("\tBrightness: %f", fx_options->blur_data->brightness);
  TRACY_ZONE_TEXT_f("\tContrast: %f", fx_options->blur_data->contrast);
  TRACY_ZONE_TEXT_f("\tNoise: %f", fx_options->blur_data->noise);
  TRACY_ZONE_TEXT_f("\tSaturation: %f", fx_options->blur_data->saturation);
  push_fx_debug(renderer);

  // Downscale
  for (int i = 0; i < blur_data.num_passes; ++i) {
    wlr_region_scale(&scaled_damage, &damage, 1.0f / (1 << (i + 1)));
    render_blur_segments(pass, fx_options, &renderer->shaders.blur1, NULL, NULL, i, NULL);
  }

  // Upscale
  for (int i = blur_data.num_passes - 1; i >= result_level; --i) {
    // when upsampling we make the region twice as big; the final pass also applies the blur effects, except for a
    // probe-only node: it measures the backdrop itself, not the glass look
    wlr_region_scale(&scaled_damage, &damage, 1.0f / (1 << i));
    struct fx_framebuffer* target = i == result_level ? result : NULL;
    if (target != NULL && half_store) {
      // Draws that read the clip with a bilinear filter also read the texels around it.
      wlr_region_expand(&scaled_damage, clip, 2);
      pixman_region32_intersect_rect(&scaled_damage, &scaled_damage, 0, 0, buffer_bounds.width, buffer_bounds.height);
      wlr_region_scale(&scaled_damage, &scaled_damage, 0.5f);
    }
    const bool scissor = store != NULL && !half_store && i == 0 && !pixman_region32_equal(clip, &damage);
    if (scissor) {
      // Keep the expanded quad's interpolated UVs (including noise), but never overwrite adjacent cached pixels.
      const pixman_box32_t* box = pixman_region32_extents(clip);
      glEnable(GL_SCISSOR_TEST);
      glScissor(box->x1, box->y1, box->x2 - box->x1, box->y2 - box->y1);
    }
    render_blur_segments(
        pass, fx_options, &renderer->shaders.blur2,
        target != NULL && !fx_options->probe_only ? &renderer->shaders.blur2_with_effects : NULL,
        i == result_level ? tone : NULL, i + 1, target
    );
    if (scissor) {
      glDisable(GL_SCISSOR_TEST);
    }
  }
  if (final_upsample != NULL) {
    *final_upsample = blur_data;
  }

  pixman_region32_fini(&scaled_damage);

  pixman_region32_fini(&damage);

  // Between two targets: a tiled GPU has nothing of the pass target to store here.
  pass->unflushed_blur_px += blur_px;
  if (pass->unflushed_blur_px >= BLUR_PX_PER_FLUSH) {
    pass->unflushed_blur_px = 0;
    glFlush();
  }

  // Bind back to the default buffer
  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;

  return fx_options->current_buffer;
}

// Draws the half-resolution level `half` of get_main_buffer_blur again, inside `clip`, in the colours of the options'
// glass. The blur has two passes or more, so the other scratch texture still holds the quarter-resolution level.
static void tone_blur_level(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options,
    const struct blur_data* applied, struct fx_framebuffer* half, const pixman_region32_t* clip
) {
  const struct fx_target_buffers* buffers = target_buffers(pass);
  const int width = pass->buffer->buffer->width;
  const int height = pass->buffer->buffer->height;
  // The glass reads the level with a bilinear filter, so also the texels around the clip.
  pixman_region32_t region;
  pixman_region32_init(&region);
  wlr_region_expand(&region, clip, 2);
  pixman_region32_intersect_rect(&region, &region, 0, 0, width, height);
  wlr_region_scale(&region, &region, 0.5f);

  struct fx_render_blur_pass_options options = *fx_options;
  options.blur_data = applied;
  options.current_buffer = half == buffers->effects_buffer ? buffers->effects_buffer_swapped : buffers->effects_buffer;
  options.tex_options.base.clip = &region;
  options.tex_options.base.filter_mode = WLR_SCALE_FILTER_BILINEAR;
  render_blur_segments(pass, &options, &pass->buffer->renderer->shaders.blur2, NULL, &fx_options->glass, 2, half);
  pixman_region32_fini(&region);

  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, width, height);
}

// Whether an optimized blur buffer has the size and format this pass uses.
static bool optimized_buffer_fits(const struct fx_gles_render_pass* pass, const struct fx_framebuffer* buffer) {
  return buffer != NULL
      && buffer->buffer->width == pass->buffer->buffer->width
      && buffer->buffer->height == pass->buffer->buffer->height
      && buffer->drm_format == offscreen_buffer_format(pass, false);
}

// Whether this blur (strength applied) is stored as its half-resolution level: the last upsample reads that level once
// per pixel, so the draw that samples the stored blur does it. In linear light the grade does not commute with that
// read, so a graded blur keeps the full level there.
static bool blur_stores_half(const struct fx_gles_render_pass* pass, const struct blur_data* applied) {
  return blur_data_fits_half_size(applied)
      && !(pass->has_color_transform && blur_data_should_parameters_blur_effects(applied))
      && pass->buffer->buffer->width % 2 == 0
      && pass->buffer->buffer->height % 2 == 0;
}

static bool stored_blur_fits(const struct fx_gles_render_pass* pass, const struct fx_framebuffer* buffer, bool half) {
  return buffer != NULL
      && buffer->buffer->width == pass->buffer->buffer->width / (half ? 2 : 1)
      && buffer->buffer->height == pass->buffer->buffer->height / (half ? 2 : 1)
      && buffer->drm_format == offscreen_buffer_format(pass, false);
}

static struct fx_framebuffer*
ensure_stored_blur(struct fx_gles_render_pass* pass, struct fx_framebuffer** slot, bool half) {
  const int divisor = half ? 2 : 1;
  return ensure_offscreen_buffer_size(
      pass, slot, false, pass->buffer->buffer->width / divisor, pass->buffer->buffer->height / divisor
  );
}

static bool blur_data_equal(const struct blur_data* a, const struct blur_data* b) {
  return a->num_passes == b->num_passes && a->radius == b->radius && a->noise == b->noise
      && a->brightness == b->brightness && a->contrast == b->contrast && a->saturation == b->saturation;
}

// Buffer px kept ready around a node that outgrows or leaves the stored part of its strength.
#define STRENGTH_BLUR_MARGIN 128

// The optimized backdrop blurred at the node's strength over the node box (or a margin more), reused while the backdrop
// and strength stay the same; NULL when the draw has to blur it itself: a strength that is not settled yet or takes one
// pass, one that cannot be rendered, or one that is not stored while render is false.
static struct fx_framebuffer* strength_blur(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options, bool render,
    const struct fx_framebuffer* keep
) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  struct wlr_box box = fx_options->tex_options.base.dst_box;
  const struct wlr_box output = {0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height};
  if (fx_options->blur_data == NULL || !wlr_box_intersection(&box, &box, &output)) {
    return NULL;
  }
  // Full strength never fades through other strengths, and its opaque draw (fade_from_source) needs the stored blur.
  const bool full = fx_options->blur_strength >= 1.0f;
  const struct blur_data applied = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
  // One pass is stored at full size, which only a shape is worth: a clock covers most of an output and keeps its strength.
  const bool shaped = fx_options->shape_spread > 0.0f;
  if (!is_scene_blur_enabled(&applied) || (!full && !shaped && !blur_reads_once(&applied))) {
    return NULL;
  }
  // The slot of this strength (kept while its boxes are pruned away), else the least recently used one, which then
  // switches to this strength. A fade passes a new strength every frame, so a new strength takes a slot that was never
  // held first: else the fade evicts the settled strength's stored blur and every open renders it again.
  const size_t slots = sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]);
  struct fx_strength_blur* slot = NULL;
  for (size_t i = 0; i < slots && slot == NULL; i++) {
    struct fx_strength_blur* s = &fbos->strength_blurs[i];
    if (s->last_used > 0 && s->strength == fx_options->blur_strength && blur_data_equal(&s->data, fx_options->blur_data)) {
      slot = s;
    }
  }
  if (slot == NULL && !render) {
    return NULL;
  }
  if (slot == NULL) {
    for (size_t i = 0; i < slots; i++) {
      struct fx_strength_blur* s = &fbos->strength_blurs[i];
      // The half-strength lookup runs before the draw samples the full
      // level. A new full level can be the only unheld slot: do not evict it.
      if (keep != NULL && s->buffer == keep) {
        continue;
      }
      if (slot == NULL || (s->held == slot->held ? s->last_used < slot->last_used : !s->held)) {
        slot = s;
      }
    }
    if (slot == NULL) {
      return NULL;
    }
    pixman_region32_clear(&slot->valid);
    slot->strength = fx_options->blur_strength;
    slot->data = *fx_options->blur_data;
    slot->since = fbos->frame;
    slot->held = full;
  } else if (slot->since < fbos->frame) {
    slot->held = true;
  }
  slot->last_used = ++fbos->strength_blur_clock;
  if (slot->buffer != NULL) {
    slot->buffer->used_ms = get_current_time_msec();
  }
  // A strength new in this frame can be one step of a fade, which never comes back: storing it would cost a buffer.
  if (!slot->held) {
    return NULL;
  }
  const bool stores_half = blur_stores_half(pass, &applied);
  if (!stored_blur_fits(pass, slot->buffer, stores_half) || slot->generation != fbos->optimized_blur_generation) {
    pixman_region32_clear(&slot->valid);
  }
  const pixman_box32_t extents = {box.x, box.y, box.x + box.width, box.y + box.height};
  if (pixman_region32_contains_rectangle(&slot->valid, &extents) == PIXMAN_REGION_IN) {
    return slot->buffer;
  }
  if (!render) {
    return NULL;
  }
  // A moving backdrop can invalidate a whole strength between fade steps. Keep
  // each key's hold history, but reuse its now-empty plane before allocating
  // another. A non-empty slot may still be sampled by the other fade level.
  if (slot->buffer == NULL && offscreen_buffer_format(pass, false) == DRM_FORMAT_XBGR8888) {
    for (size_t i = 0; i < slots; i++) {
      struct fx_strength_blur* other = &fbos->strength_blurs[i];
      if (other->buffer != NULL
          && !pixman_region32_not_empty(&other->valid)
          && stored_blur_fits(pass, other->buffer, stores_half)) {
        slot->buffer = other->buffer;
        other->buffer = NULL;
        break;
      }
    }
  }
  struct fx_framebuffer* target = ensure_stored_blur(pass, &slot->buffer, stores_half);
  if (target == NULL) {
    pixman_region32_clear(&slot->valid);
    return NULL;
  }
  // A miss at a strength that already holds a part means several or moving nodes use it: blur a margin around the
  // box too, so a growing or moving node misses once per margin instead of every frame. The whole output at once would
  // cost 6 ms of GPU on an HD 520 in the middle of an opening. A backdrop rebuilt in this or the last frame may change
  // again: that renders only the box.
  const bool backdrop_still = fbos->optimized_blur_rebuilt_frame + 1 < fbos->frame;
  if (pixman_region32_not_empty(&slot->valid) && backdrop_still) {
    box.x -= STRENGTH_BLUR_MARGIN;
    box.y -= STRENGTH_BLUR_MARGIN;
    box.width += 2 * STRENGTH_BLUR_MARGIN;
    box.height += 2 * STRENGTH_BLUR_MARGIN;
    wlr_box_intersection(&box, &box, &output);
  }
  pixman_region32_t region;
  pixman_region32_init_rect(&region, box.x, box.y, box.width, box.height);
  pixman_region32_subtract(&region, &region, &slot->valid);
  struct fx_render_blur_pass_options blur_options = *fx_options;
  blur_options.current_buffer = fbos->optimized_no_blur_buffer;
  blur_options.tex_options.base.clip = &region;
  struct fx_framebuffer* blurred = get_main_buffer_blur(pass, &blur_options, NULL, NULL, target);
  const bool rendered =
      blurred == target || (blurred != NULL && fx_render_pass_read_to_buffer(pass, &region, target, blurred));
  fx_framebuffer_bind(pass->buffer);
  slot->generation = fbos->optimized_blur_generation;
  if (rendered) {
    pixman_region32_union(&slot->valid, &slot->valid, &region);
  }
  pixman_region32_fini(&region);
  return rendered ? target : NULL;
}

void fx_render_pass_store_full_blur(struct fx_gles_render_pass* pass, const struct blur_data* blur_data) {
  if (pass->fx_offscreen_buffers == NULL || !fx_render_pass_optimized_blur_reusable(pass)) {
    return;
  }
  struct blur_data full = *blur_data;
  const struct fx_render_blur_pass_options options = {
      .tex_options.base.dst_box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height},
      .blur_data = &full,
      .blur_strength = 1.0f,
  };
  strength_blur(pass, &options, true, NULL);
}

// ANDROMEDA_GLASS_FUSE=0 draws glass through the stored full-resolution level, for A/B runs.
static bool glass_fuse_enabled(void) {
  static int enabled = -1;
  if (enabled < 0) {
    const char* env = getenv("ANDROMEDA_GLASS_FUSE");
    enabled = env == NULL || strcmp(env, "0") != 0;
  }
  return enabled;
}

// True when fx_render_pass_add_texture would draw the full-resolution blur
// level with nothing beyond the alpha, corners, clipped region and blending
// that render_blur_composite reproduces.
static bool
blur_composite_is_copy(const struct fx_gles_render_pass* pass, const struct fx_render_texture_options* options) {
  const struct wlr_render_texture_options* base = &options->base;
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  return !pass->buffer->renderer->split_blur_composite_for_test
      && options->discard_transparent <= 0.0f
      && wlr_fbox_empty(&options->sample_box)
      && base->wait_timeline == NULL
      && (pass->has_color_transform
          || base->transfer_function == 0
          || base->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB)
      && (base->primaries == NULL || color_primaries_equal(base->primaries, &srgb))
      && (base->luminance_multiplier == NULL || *base->luminance_multiplier == 1.0f);
}

// Draws the final blur upsample from the half-resolution level straight into
// the pass target, with what fx_render_pass_add_texture would apply when
// compositing the full-resolution level: alpha, corners, clipped region,
// blending and the clip.
static void render_blur_composite(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, struct fx_framebuffer* level,
    struct fx_texture* texture, struct blur_data* blur_data, bool glass, struct wlr_texture* lens_texture,
    struct blur2_composite_shader* composite_wait, struct blur2_composite_shader* composite_fallback
) {
  const struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  const struct wlr_render_texture_options* options = &tex_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;

  const bool effects = blur_data_should_parameters_blur_effects(blur_data);
  // The glass variants always carry the corner uniforms, as the tex draw they replace does.
  const bool corners = glass || fx_options->liquid_exact_clip
      || !fx_corner_fradii_is_empty(&tex_options->corners) || clipped_fregion_is_valid(&fx_options->clipped_region);
  const bool flares = corners_flared(&tex_options->corners);
  struct blur2_composite_shader* shader = glass ? fx_renderer_select_blur2_glass_composite(renderer, effects, flares)
      : effects                                 ? (flares    ? &renderer->shaders.blur2_with_effects_composite_flares
                                                     : corners ? &renderer->shaders.blur2_with_effects_composite_corners
                                                               : &renderer->shaders.blur2_with_effects_composite)
                                                : (flares    ? &renderer->shaders.blur2_composite_flares
                                                     : corners ? &renderer->shaders.blur2_composite_corners
                                                               : &renderer->shaders.blur2_composite);

  const int width = pass->buffer->buffer->width;
  const int height = pass->buffer->buffer->height;
  const struct wlr_box dst_box = {.width = width, .height = height};
  const struct wlr_box* clip_box = wlr_box_empty(tex_options->clip_box) ? &dst_box : tex_options->clip_box;

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  const struct wlr_box clipped_region_box = fx_options->clipped_region.area;
  struct fx_corner_fradii clipped_region_corners = fx_options->clipped_region.corners;
  apply_clip_region(&clip_region, &clipped_region_box, &clipped_region_corners);

  if (glass && composite_wait != NULL) {
    fx_renderer_wait_program(renderer, pass, &clip_region, &composite_wait->variant.state);
    if (composite_fallback == NULL) {
      pixman_region32_fini(&clip_region);
      return;
    }
    shader = composite_fallback;
  } else if (glass
                 ? !fx_renderer_use_program(
                       renderer, pass, NULL, &shader->variant.state, ensure_blur2_composite_job, shader
                   )
                 : !ensure_blur2_composite_program(shader)) {
    pixman_region32_fini(&clip_region);
    return;
  }

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  setup_blending(options->blend_mode);
  render_pass_mark_updated(pass, &dst_box, &clip_region);

  // The glass interior draws with a variant that skips the rim band and corner terms; the rest with the full one.
  struct blur2_composite_shader* interior_shader = effects
      ? &renderer->shaders.blur2_with_effects_glass_composite_interior
      : &renderer->shaders.blur2_glass_composite_interior;
  pixman_region32_t interior;
  pixman_region32_init(&interior);
  const struct glass_interior_shape interior_shape = {
      .liquid = fx_options->liquid,
      .rim = fx_options->rim,
      .corners = &tex_options->corners,
      .clipped_region = &fx_options->clipped_region,
      .merge_count = fx_options->merge.count,
      .rotation = fx_options->liquid_rotation,
      .clip_box = clip_box,
      .liquid_box = &fx_options->liquid_box,
      .liquid_frac = fx_options->liquid_frac,
      .liquid_radius = fx_options->liquid_radius,
      .liquid_scale = fx_options->liquid_scale,
  };
  pixman_region32_t plain;
  if (glass && !renderer->whole_corner_textures_for_test && glass_interior(&plain, &interior_shape)) {
    if (fx_renderer_use_program(
            renderer, pass, NULL, &interior_shader->variant.state, ensure_blur2_composite_job, interior_shader
        )) {
      pixman_region32_intersect(&interior, &plain, &clip_region);
      pixman_region32_subtract(&clip_region, &clip_region, &interior);
    }
    pixman_region32_fini(&plain);
  }
  const struct {
    struct blur2_composite_shader* shader;
    const pixman_region32_t* region;
  } parts[] = {{interior_shader, &interior}, {shader, &clip_region}};
  for (size_t part = 0; part < sizeof(parts) / sizeof(parts[0]); ++part) {
    if (pixman_region32_empty(parts[part].region)) {
      continue;
    }
    shader = parts[part].shader;
    struct blur_shader* blur = &shader->blur.base;
    glUseProgram(blur->program);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(texture->target, texture->tex);
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glUniform1i(blur->tex, 0);
    set_last_upsample(
        pass, blur->sample_bounds, blur->halfpixel, blur->level_scale, blur->single_tap, blur->radius, texture,
        blur_data
    );
    if (effects) {
      glUniform1f(shader->blur.noise, blur_data->noise);
      glUniform1f(shader->blur.brightness, blur_data->brightness);
      glUniform1f(shader->blur.contrast, blur_data->contrast);
      glUniform1f(shader->blur.saturation, blur_data->saturation);
      glUniform1i(shader->blur.linear, linear_sdr_tf(pass));
    }

    glUniform1f(shader->alpha, wlr_render_texture_options_get_alpha(options));
    // The full-resolution level would share the half-resolution level's format.
    glUniform1i(shader->clamp_level, level->drm_format != DRM_FORMAT_ABGR16161616F);
    if (corners) {
      const float* frac = fx_options->liquid_frac;
      const bool exact = liquid_outline_clips(
          fx_options->liquid_exact_clip, &fx_options->liquid_box, clip_box, frac, fx_options->liquid_rotation
      );
      const struct wlr_box* outline = exact ? &fx_options->liquid_box : clip_box;
      const float r = fx_options->liquid_radius;
      const struct fx_corner_fradii exact_corners = {r, r, r, r};
      glUniform2f(
          shader->corners.size, outline->width + (exact ? frac[2] : 0.0f), outline->height + (exact ? frac[3] : 0.0f)
      );
      glUniform2f(
          shader->corners.position, outline->x + (exact ? frac[0] : 0.0f), outline->y + (exact ? frac[1] : 0.0f)
      );
      glUniform1i(shader->corners.exact_outline, exact);
      uniform_corner_radii_set(&shader->corners.radius, exact ? &exact_corners : &tex_options->corners);
      if (shader->corners.flare_across >= 0) {
        glUniform1i(shader->corners.flare_across, fx_options->flare_across);
      }

      glUniform2f(shader->corners.clip_size, clipped_region_box.width, clipped_region_box.height);
      glUniform2f(shader->corners.clip_position, clipped_region_box.x, clipped_region_box.y);
      uniform_corner_radii_set(&shader->corners.clip_radius, &clipped_region_corners);
    }
    const bool lens = glass && shader != interior_shader && lens_texture != NULL && fx_options->lens > 0.0f;
    if (glass) {
      glUniform1f(shader->glass.liquid, fx_options->liquid);
      glUniform1f(shader->glass.rim, fx_options->rim);
      const bool liquid_shape = !wlr_box_empty(&fx_options->liquid_box);
      const struct wlr_box liquid_box = liquid_shape ? fx_options->liquid_box : *clip_box;
      const float* lfrac = liquid_shape ? fx_options->liquid_frac : (const float[4]){0.0f, 0.0f, 0.0f, 0.0f};
      glUniform2f(shader->glass.liquid_size, liquid_box.width + lfrac[2], liquid_box.height + lfrac[3]);
      glUniform2f(shader->glass.liquid_position, liquid_box.x + lfrac[0], liquid_box.y + lfrac[1]);
      glUniform1f(shader->glass.liquid_radius, liquid_shape ? fx_options->liquid_radius : -1.0f);
      const float glass_rotation = liquid_shape ? fx_options->liquid_rotation : 0.0f;
      glUniform2f(shader->glass.liquid_rotation, cosf(glass_rotation), sinf(glass_rotation));
      glUniform1f(shader->glass.liquid_scale, fx_options->liquid_scale > 0.0f ? fx_options->liquid_scale : 1.0f);
      glUniform4fv(shader->glass.light, 1, fx_options->light);
      set_liquid_merge(
          shader->glass.liquid_count, shader->glass.liquid_shapes, shader->glass.liquid_radii,
          shader->glass.liquid_merge, shader->glass.liquid_size, &fx_options->merge
      );
      glUniform2f(shader->glass.liquid_texel, 1.0f / (float)width, 1.0f / (float)height);
      glUniform4f(
          shader->glass.tint_mix, fx_options->tint_mix[0], fx_options->tint_mix[1], fx_options->tint_mix[2],
          fx_options->tint_mix[3]
      );
      glUniform1f(shader->glass.lens, lens ? fx_options->lens : 0.0f);
      glUniform1i(shader->glass.lens_tex, 2);
      if (lens) {
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, fx_get_texture(lens_texture)->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glActiveTexture(GL_TEXTURE0);
      }
    }

    set_proj_matrix(blur->proj, pass->projection_matrix, &dst_box);
    set_tex_matrix(blur->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &(struct wlr_fbox){.width = 1, .height = 1});

    render(&dst_box, parts[part].region, blur->pos_attrib);

    if (lens) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, 0);
      glActiveTexture(GL_TEXTURE0);
    }
    glBindTexture(texture->target, 0);
  }
  pixman_region32_fini(&interior);
  pixman_region32_fini(&clip_region);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

static float glass_smoothstep(float low, float high, float v) {
  const float x = fminf(fmaxf((v - low) / (high - low), 0.0f), 1.0f);
  return x * x * (3.0f - 2.0f * x);
}

// The tone role glass has over a middle backdrop, for when its shader cannot draw.
static struct wlr_render_color glass_plain_color(const struct fx_glass* glass, float alpha) {
  const float white = glass->white[0] + (glass->white[1] - glass->white[0]) * (1.0f - powf(0.8f, glass->white[2]));
  const float black = glass->black[1] - (glass->black[1] - glass->black[0]) * (1.0f - powf(0.9f, glass->black[2]));
  const float a = alpha * glass->appear;
  const float tone = (white + (black - white) * glass->ink) * a;
  return (struct wlr_render_color){tone, tone, tone, a};
}

static void set_glass_shape(const struct glass_shader* shader, const struct fx_render_blur_pass_options* fx_options) {
  const struct wlr_render_texture_options* options = &fx_options->tex_options.base;
  const struct fx_texture* shape = fx_get_texture(options->texture);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, shape->tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glActiveTexture(GL_TEXTURE0);
  glUniform1i(shader->shape_tex, 1);
  glUniform4f(shader->shape_box, options->dst_box.x, options->dst_box.y, options->dst_box.width, options->dst_box.height);
  float turn[9];
  make_tex_matrix(turn, options->transform, &(struct wlr_fbox){.width = 1, .height = 1});
  glUniformMatrix3fv(shader->shape_proj, 1, GL_FALSE, turn);
  glUniformMatrix2fv(shader->shape_turn, 1, GL_FALSE, (float[]){turn[0], turn[1], turn[3], turn[4]});
  glUniform1f(shader->shape_spread, fx_options->shape_spread);
  if (fx_options->shape_front != NULL) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(fx_options->shape_front)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(shader->front_tex, 3);
    glUniform1f(shader->front_strength, fx_options->shape_front_strength);
  } else {
    glUniform1f(shader->front_strength, 0.0f);
  }
}

// Half floats step by 1/32 px at a bend of 32 px, which shows in a sharp backdrop.
#define GLASS_OUTLINE_FORMAT DRM_FORMAT_ABGR16161616

// No outline of `key` bends further, render px: `turn` in glass_bend (glass.frag) stays under tan(90 - asin(1 / 1.5)).
static float glass_outline_reach(const struct fx_glass_outline_key* key) {
  return (1.12f * key->bend + key->bezel + 1.0f) * key->scale;
}

// Draws the outline of `entry`'s key into its map.
static bool glass_outline_fill(struct fx_gles_render_pass* pass, struct fx_glass_outline* entry) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct fx_glass_outline_key* key = &entry->key;
  const struct glass_shader* shader = &renderer->shaders.glass[GLASS_OUTLINE];
  const struct wlr_box local = {.width = 2 * key->width, .height = key->height};
  bool failed = false;
  fx_framebuffer_get_or_create_custom(
      renderer, pass->fx_offscreen_buffers->allocator, (local.width + 31) & ~31, (local.height + 31) & ~31,
      GLASS_OUTLINE_FORMAT, &entry->buffer, &failed
  );
  if (!failed) {
    fx_framebuffer_bind(entry->buffer);
    glViewport(0, 0, local.width, local.height);
    setup_blending(WLR_RENDER_BLEND_MODE_NONE);
    glUseProgram(shader->program);
    glUniform1f(shader->scale, key->scale);
    glUniform4f(shader->edge, key->bezel, key->bend, 0.0f, 0.0f);
    glUniform2f(shader->line, key->line_width, key->side);
    glUniform2f(shader->up, key->up[0], key->up[1]);
    glUniform1i(shader->count, 1);
    glUniform4fv(shader->shapes, 1, key->shape);
    glUniform1fv(shader->radii, 1, &key->radius);
    glUniform2f(shader->rotation, 1.0f, 0.0f);
    glUniform1f(shader->outline_width, (float)key->width);
    glUniform1f(shader->outline_reach, glass_outline_reach(key));
    float projection[9];
    matrix_projection(projection, local.width, local.height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
    set_proj_matrix(shader->proj, projection, &local);
    set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &(struct wlr_fbox){.width = 1, .height = 1});
    pixman_region32_t whole;
    pixman_region32_init_rect(&whole, 0, 0, local.width, local.height);
    render(&local, &whole, shader->pos_attrib);
    pixman_region32_fini(&whole);
    glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
    entry->filled = true;
    pass->fx_offscreen_buffers->glass_outline_fills++;
  }
  fx_framebuffer_bind(pass->buffer);
  return entry->filled;
}

// A map of the outline of `shape` (render px) and in `box` what it covers, or NULL when the outline is drawn directly
// this time (glass_outlines). Its programs are asked for when a map is first due.
static struct fx_glass_outline*
glass_outline_map(struct fx_gles_render_pass* pass, const struct fx_glass_outline_key* shape, struct wlr_box* box) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  struct fx_renderer* renderer = pass->buffer->renderer;
  if (fbos == NULL
      || !renderer->exts.EXT_texture_norm16
      || wlr_drm_format_set_get(wlr_egl_get_dmabuf_render_formats(renderer->egl), GLASS_OUTLINE_FORMAT) == NULL) {
    return NULL;
  }
  struct fx_glass_outline_key key;
  memset(&key, 0, sizeof(key)); // memcmp compares the padding too
  key.radius = shape->radius;
  key.scale = shape->scale;
  key.bezel = shape->bezel;
  key.bend = shape->bend;
  key.side = shape->side;
  key.line_width = shape->line_width;
  key.up[0] = shape->up[0] + 0.0f; // -0 becomes 0
  key.up[1] = shape->up[1] + 0.0f;
  // The dark line fades below 1/1000 in 2.7 of its half widths.
  const int reach = (int)ceilf((0.2f + 2.7f * key.line_width) * key.scale) + 1;
  const float extent = fminf(
      key.radius * (1.0f + 0.88f * (float)TOKEN_RADIUS_SMOOTHING), fminf(shape->shape[2], shape->shape[3]) * 0.5f
  );
  const int edge = reach + (int)ceilf(fmaxf(extent, fmaxf(key.bezel, 11.0f) * key.scale)) + 2;
  int* const map_size[2] = {&key.width, &key.height};
  int start[2], length[2];
  for (int i = 0; i < 2; ++i) {
    const float at = shape->shape[i], size = shape->shape[2 + i];
    start[i] = (int)floorf(at) - reach;
    length[i] = (int)ceilf(at + size) + reach - start[i];
    *map_size[i] = length[i] < 2 * edge + 1 ? length[i] : 2 * edge + 1;
    // Whole 1/1024 px, so a shape finds its map wherever on the output it lies.
    key.shape[i] = roundf((at - (float)start[i]) * 1024.0f) / 1024.0f;
    key.shape[2 + i] = roundf((size - (float)(length[i] - *map_size[i])) * 1024.0f) / 1024.0f;
  }
  *box = (struct wlr_box){start[0], start[1], length[0], length[1]};

  const uint64_t frame = fbos->frame;
  struct fx_glass_outline* entry = NULL;
  struct fx_glass_outline* oldest = &fbos->glass_outlines[0];
  for (size_t i = 0; i < sizeof(fbos->glass_outlines) / sizeof(fbos->glass_outlines[0]) && entry == NULL; i++) {
    struct fx_glass_outline* e = &fbos->glass_outlines[i];
    if (e->last_used != 0 && memcmp(&e->key, &key, sizeof(key)) == 0) {
      entry = e;
    } else if (e->last_used < oldest->last_used) {
      oldest = e;
    }
  }
  if (entry == NULL) {
    if (oldest->last_used == 0 || frame - oldest->last_used > 2) {
      oldest->key = key;
      oldest->filled = false;
      oldest->last_used = frame;
    }
    return NULL;
  }
  const bool repeated = frame != entry->last_used && frame - entry->last_used <= 2;
  entry->last_used = frame;
  if (entry->filled) {
    return entry;
  }
  if (!repeated) {
    return NULL;
  }
  struct glass_shader* mapped = &renderer->shaders.glass[GLASS_MAPPED];
  struct glass_shader* map = &renderer->shaders.glass[GLASS_OUTLINE];
  const bool reads = fx_renderer_use_program(renderer, pass, NULL, &mapped->variant.state, ensure_glass_job, mapped);
  const bool draws = fx_renderer_use_program(renderer, pass, NULL, &map->variant.state, ensure_glass_job, map);
  return reads && draws && glass_outline_fill(pass, entry) ? entry : NULL;
}

// Draws role glass from `texture`: a blur to read once per pixel, or the half-resolution level of the blur `level` (its
// last upsample happens in glass.frag).
static void render_glass(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options, struct fx_texture* texture,
    enum glass_source reads, const struct blur_data* level, struct wlr_texture* source, float source_mix, float alpha
) {
  const struct fx_glass* glass = &fx_options->glass;
  const struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  const struct wlr_render_texture_options* options = &tex_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  // A stored blur can be half the size of the target; its coordinates are normalized either way.
  const int width = pass->buffer->buffer->width;
  const int height = pass->buffer->buffer->height;
  const struct wlr_box dst_box = {.width = width, .height = height};
  const struct wlr_box* clip_box = wlr_box_empty(tex_options->clip_box) ? &dst_box : tex_options->clip_box;
  const float scale = fx_options->liquid_scale > 0.0f ? fx_options->liquid_scale : 1.0f;

  const int merge_count = fx_options->merge.count >= 2 ? fx_options->merge.count : 0;
  const bool own_shape = merge_count > 0 || !wlr_box_empty(&fx_options->liquid_box);
  const bool exact = own_shape
      && (merge_count > 0
          || liquid_outline_clips(fx_options->liquid_exact_clip, &fx_options->liquid_box, clip_box,
                                  fx_options->liquid_frac, fx_options->liquid_rotation));
  float shapes[FX_LIQUID_MERGE_MAX * 4] = {0};
  float radii[FX_LIQUID_MERGE_MAX] = {-1.0f};
  float short_side = fminf(clip_box->width, clip_box->height);
  if (merge_count > 0) {
    short_side = INFINITY;
    for (int i = 0; i < merge_count; ++i) {
      const struct wlr_fbox* box = &fx_options->merge.boxes[i];
      shapes[i * 4 + 0] = (float)box->x;
      shapes[i * 4 + 1] = (float)box->y;
      shapes[i * 4 + 2] = (float)box->width;
      shapes[i * 4 + 3] = (float)box->height;
      radii[i] = fx_options->merge.radii[i];
      short_side = fminf(short_side, (float)fmin(box->width, box->height));
    }
  } else if (own_shape) {
    const struct wlr_box* box = &fx_options->liquid_box;
    const float* frac = fx_options->liquid_frac;
    shapes[0] = (float)box->x + frac[0];
    shapes[1] = (float)box->y + frac[1];
    shapes[2] = (float)box->width + frac[2];
    shapes[3] = (float)box->height + frac[3];
    radii[0] = fmaxf(fx_options->liquid_radius, 0.0f);
    short_side = fminf(shapes[2], shapes[3]);
  }
  const bool shaped = fx_options->shape_spread > 0.0f;
  if (shaped) {
    radii[0] = 0.0f;
    short_side = fx_options->shape_thickness;
  }
  const float side = short_side / scale;
  const float bezel = glass_bezel(glass, side);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  const struct wlr_box cut_box = fx_options->clipped_region.area;
  const struct fx_corner_fradii cut_corners = fx_options->clipped_region.corners;
  apply_clip_region(&clip_region, &cut_box, &cut_corners);

  struct glass_shader* flat = &renderer->shaders.glass[GLASS_INTERIOR];
  struct glass_shader* whole = &renderer->shaders.glass[shaped ? GLASS_SHAPED : GLASS_EDGE];
  if (!fx_renderer_use_program(renderer, pass, &clip_region, &whole->variant.state, ensure_glass_job, whole)) {
    pixman_region32_fini(&clip_region);
    if (shaped) {
      return;
    }
    const struct wlr_box box = own_shape && merge_count == 0 ? fx_options->liquid_box : *clip_box;
    const float r = fmaxf(radii[0], 0.0f);
    fx_render_pass_add_rounded_rect(pass, &(struct fx_render_rounded_rect_options){
        .base = {.box = box, .color = glass_plain_color(glass, alpha), .clip = options->clip},
        .corners = own_shape ? (struct fx_corner_fradii){r, r, r, r} : tex_options->corners,
        .clipped_region = fx_options->clipped_region,
    });
    return;
  }

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  render_pass_mark_updated(pass, &dst_box, &clip_region);

  const struct fx_corner_fradii quad_corners = exact ? (struct fx_corner_fradii){0} : tex_options->corners;
  pixman_region32_t interior;
  pixman_region32_init(&interior);
  const struct glass_interior_shape interior_shape = {
      // The glow behind the light line ends 11 logical px in (glass.frag).
      .band = fmaxf(bezel, 11.0f) * scale,
      .corners = &quad_corners,
      .clipped_region = &fx_options->clipped_region,
      .merge_count = merge_count,
      .rotation = fx_options->liquid_rotation,
      .clip_box = clip_box,
      .liquid_box = &fx_options->liquid_box,
      .liquid_frac = fx_options->liquid_frac,
      .liquid_radius = fx_options->liquid_radius,
      .liquid_scale = scale,
  };
  pixman_region32_t plain;
  if (!shaped && !renderer->whole_corner_textures_for_test && glass_interior(&plain, &interior_shape)) {
    if (fx_renderer_use_program(renderer, pass, NULL, &flat->variant.state, ensure_glass_job, flat)) {
      pixman_region32_intersect(&interior, &plain, &clip_region);
      pixman_region32_subtract(&clip_region, &clip_region, &interior);
    }
    pixman_region32_fini(&plain);
  }

  // A drop shadow and a large face mark the edge on their own: the dark line halves. Its width follows the pixel grid
  // and its strength makes up for it, so every scale shows the same line.
  const float marked = fmaxf(glass_smoothstep(140.0f, 220.0f, side), glass_smoothstep(0.12f, 0.26f, glass->shadow));
  const float line_width = fmaxf(0.36f, 0.56f / scale);
  // Shaped glass draws its soft shadow where other glass draws the line.
  const float hairline = shaped ? glass->shadow : (0.48f + (0.20f - 0.48f) * marked) * 0.36f / line_width * glass->rim;
  const bool upright = fx_options->glass_up[0] == 0.0f && fx_options->glass_up[1] == 0.0f;
  const float up[2] = {fx_options->glass_up[0], upright ? 1.0f : fx_options->glass_up[1]};
  const float rotation = own_shape ? fx_options->liquid_rotation : 0.0f;

  const struct fx_glass_outline* outline = NULL;
  struct wlr_box outline_box;
  GLuint outline_texture = 0;
  // One upright shape that only the outline clips.
  if (own_shape
      && !shaped
      && fx_corner_fradii_is_empty(&quad_corners)
      && merge_count == 0
      && rotation == 0.0f
      && wlr_box_empty(&cut_box)
      && options->blend_mode == WLR_RENDER_BLEND_MODE_PREMULTIPLIED
      && !renderer->whole_corner_textures_for_test
      && pixman_region32_not_empty(&clip_region)) {
    outline = glass_outline_map(
        pass,
        &(struct fx_glass_outline_key){
            .shape = {shapes[0], shapes[1], shapes[2], shapes[3]},
            .radius = radii[0],
            .scale = scale,
            .bezel = bezel,
            .bend = glass->bend,
            .side = side,
            .line_width = line_width,
            .up = {up[0], up[1]},
        },
        &outline_box
    );
    outline_texture = outline != NULL ? fx_framebuffer_get_texture(outline->buffer) : 0;
  }
  if (outline_texture != 0) {
    whole = &renderer->shaders.glass[GLASS_MAPPED];
    pixman_region32_intersect_rect(
        &clip_region, &clip_region, outline_box.x, outline_box.y, outline_box.width, outline_box.height
    );
    pixman_region32_intersect_rect(
        &clip_region, &clip_region, clip_box->x, clip_box->y, clip_box->width, clip_box->height
    );
  }

  const struct {
    struct glass_shader* shader;
    const pixman_region32_t* region;
  } parts[] = {{flat, &interior}, {whole, &clip_region}};
  for (size_t part = 0; part < sizeof(parts) / sizeof(parts[0]); ++part) {
    if (pixman_region32_empty(parts[part].region)) {
      continue;
    }
    const struct glass_shader* shader = parts[part].shader;
    const bool replaces = shader != whole && alpha >= 1.0f && !texture->has_alpha;
    setup_blending(replaces ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode);
    glUseProgram(shader->program);
    glUniform1i(shader->reads, reads);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(texture->target, texture->tex);
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glUniform1i(shader->tex, 0);
    glUniform1f(shader->alpha, alpha);
    if (reads != GLASS_FINISHED) {
      set_last_upsample(
          pass, shader->sample_bounds, shader->halfpixel, shader->level_scale, shader->single_tap, shader->radius,
          texture, level
      );
    } else {
      glUniform1i(shader->source_tex, 2);
      glUniform1f(shader->source_mix, source != NULL ? source_mix : 0.0f);
      if (source != NULL) {
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, fx_get_texture(source)->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glActiveTexture(GL_TEXTURE0);
      }
    }
    set_glass_tone(pass, shader, glass);
    if (shaped) {
      set_glass_shape(shader, fx_options);
    }

    if (shader == whole) {
      glUniform2f(shader->texel, 1.0f / (float)width, 1.0f / (float)height);
      glUniform1f(shader->scale, scale);
      glUniform4f(shader->edge, bezel, glass->bend, glass->rim, hairline);
      glUniform2f(shader->line, line_width, side);
      glUniform2f(shader->up, up[0], up[1]);
      glUniform4fv(shader->light, 1, fx_options->light);
      glUniform1i(shader->count, merge_count > 0 ? merge_count : 1);
      glUniform4fv(shader->shapes, FX_LIQUID_MERGE_MAX, shapes);
      glUniform1fv(shader->radii, FX_LIQUID_MERGE_MAX, radii);
      glUniform1f(shader->merge, fmaxf(fx_options->merge.reach, 1e-3f));
      glUniform2f(shader->rotation, cosf(rotation), sinf(rotation));
      glUniform2f(shader->size, clip_box->width, clip_box->height);
      glUniform2f(shader->position, clip_box->x, clip_box->y);
      uniform_corner_radii_set(&shader->corners, &quad_corners);
      glUniform1i(shader->exact_outline, false);
      if (shader->flare_across >= 0) {
        glUniform1i(shader->flare_across, fx_options->flare_across);
      }
      glUniform2f(shader->clip_size, cut_box.width, cut_box.height);
      glUniform2f(shader->clip_position, cut_box.x, cut_box.y);
      uniform_corner_radii_set(&shader->clip_corners, &cut_corners);
      if (outline_texture != 0) {
        const struct fx_glass_outline_key* key = &outline->key;
        const struct wlr_box* box = &outline_box;
        glUniform2f(
            shader->outline_texel, 1.0f / (float)outline->buffer->buffer->width,
            1.0f / (float)outline->buffer->buffer->height
        );
        glUniform4f(
            shader->outline_place, box->x, box->y, box->x + box->width - key->width, box->y + box->height - key->height
        );
        glUniform3f(shader->outline_size, key->width * 0.5f, key->height * 0.5f, key->width);
        glUniform1f(shader->outline_reach, glass_outline_reach(key));
        glUniform1i(shader->outline_map, 1);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, outline_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glActiveTexture(GL_TEXTURE0);
      }
    }
    set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
    set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &(struct wlr_fbox){.width = 1, .height = 1});
    render(&dst_box, parts[part].region, shader->pos_attrib);
    if (shader == whole && outline_texture != 0) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, 0);
      glActiveTexture(GL_TEXTURE0);
    }
    if (source != NULL && reads == GLASS_FINISHED) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, 0);
      glActiveTexture(GL_TEXTURE0);
    }
    if (shaped) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, 0);
      if (fx_options->shape_front != NULL) {
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, 0);
      }
      glActiveTexture(GL_TEXTURE0);
    }
    glBindTexture(texture->target, 0);
  }
  pixman_region32_fini(&interior);
  pixman_region32_fini(&clip_region);
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// fx_glass_flat for the role glass of these options, `shape` being its lens box (blur_lens_reach). Empty when the outline
// is not a plain rounded rectangle.
static void blur_options_flat(
    pixman_region32_t* flat, const struct fx_render_blur_pass_options* options, const struct wlr_box* shape
) {
  const struct fx_corner_fradii* c = &options->tex_options.corners;
  if (corners_flared(c) || options->merge.count > 0 || options->liquid_rotation != 0.0f || options->shape_spread > 0.0f) {
    pixman_region32_init(flat);
    return;
  }
  const float corners = fmaxf(fmaxf(c->top_left, c->top_right), fmaxf(c->bottom_left, c->bottom_right));
  fx_glass_flat(
      flat, &options->glass, shape, wlr_box_empty(&options->liquid_box) ? corners : options->liquid_radius,
      options->liquid_scale
  );
}

// The pixels whose blur a draw of these options reads: its clip and, for role glass, what the bent edge reads.
static void blur_options_reads(
    pixman_region32_t* reads, const struct fx_render_blur_pass_options* options, const struct wlr_box* shape
) {
  pixman_region32_init(reads);
  pixman_region32_copy(reads, options->tex_options.base.clip);
  if (!options->glass.on) {
    return;
  }
  const float side = options->shape_spread > 0.0f ? options->shape_thickness
                                                  : fminf((float)shape->width, (float)shape->height);
  pixman_region32_t flat;
  blur_options_flat(&flat, options, shape);
  fx_glass_expand_reads(reads, &flat, fx_glass_reach(&options->glass, side, options->liquid_scale),
                        &options->tex_options.base.dst_box);
  pixman_region32_fini(&flat);
}

// Whether the CONTENT programs draw this window over this glass as two draws would: its texels need no conversion, and
// its corners are the glass's or none.
static bool glass_takes_content(
    const struct fx_gles_render_pass* pass, const struct fx_render_texture_options* glass,
    const struct fx_render_texture_options* content
) {
  const struct wlr_render_texture_options* options = &content->base;
  const struct fx_texture* blur = fx_get_texture(glass->base.texture);
  const struct fx_texture* window = fx_get_texture(options->texture);
  const float glass_alpha = wlr_render_texture_options_get_alpha(&glass->base);
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  if (blur->has_alpha
      || blur->target != GL_TEXTURE_2D
      || window->target != GL_TEXTURE_2D
      || corners_flared(&glass->corners)
      || glass_alpha <= 0.0f
      || wlr_render_texture_options_get_alpha(options) > glass_alpha
      || pass->has_color_transform
      || (options->transfer_function != 0 && options->transfer_function != pass->sdr_tf)
      || (options->primaries != NULL && !color_primaries_equal(options->primaries, &srgb))
      || (options->luminance_multiplier != NULL && *options->luminance_multiplier != 1.0f)
      || content->map_hdr_to_sdr
      || content->tint_mix[3] > 0.0f
      || !wlr_fbox_empty(&content->sample_box)) {
    return false;
  }
  if (!fx_corner_fradii_is_empty(&content->corners)) {
    const struct fx_corner_fradii *a = &content->corners, *b = &glass->corners;
    if (a->top_left != b->top_left
        || a->top_right != b->top_right
        || a->bottom_left != b->bottom_left
        || a->bottom_right != b->bottom_right
        || !wlr_box_equal(content->clip_box, glass->clip_box)
        || liquid_outline_clips(
            glass->liquid_exact_clip, &glass->liquid_box, glass->clip_box, glass->liquid_frac, glass->liquid_rotation
        )) {
      return false;
    }
  }
  if (pass->glass_composite_wait != NULL) {
    return false;
  }
  struct fx_renderer* renderer = pass->buffer->renderer;
  return fx_renderer_use_program(
             renderer, NULL, NULL, &renderer->shaders.tex_content_rgbx.variant.state, ensure_tex_job,
             &renderer->shaders.tex_content_rgbx
         )
      && fx_renderer_use_program(
             renderer, NULL, NULL, &renderer->shaders.tex_content_effects_rgbx.variant.state, ensure_tex_job,
             &renderer->shaders.tex_content_effects_rgbx
         );
}

// Draws finished glass, and the window over it in the same draw where both show (fx_render_blur_pass_options.content).
static void render_glass_with_content(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options,
    const struct fx_render_texture_options* glass
) {
  const struct fx_render_texture_options* window = fx_options->content;
  pixman_region32_t both;
  pixman_region32_init(&both);
  if (window != NULL && glass_takes_content(pass, glass, window)) {
    pixman_region32_intersect(&both, glass->base.clip, window->base.clip);
  }
  if (!pixman_region32_not_empty(&both)
      || (window->base.wait_timeline != NULL
          && !fx_render_pass_wait_timeline(pass, window->base.wait_timeline, window->base.wait_point))) {
    pixman_region32_fini(&both);
    fx_render_pass_add_texture(pass, glass);
    return;
  }
  const float within =
      wlr_render_texture_options_get_alpha(&window->base) / wlr_render_texture_options_get_alpha(&glass->base);
  struct fx_render_texture_options content = *window;
  content.base.alpha = &within;
  struct fx_render_texture_options part = *glass;
  part.base.clip = &both;
  part.content = &content;
  fx_render_pass_add_texture(pass, &part);
  pixman_region32_union(fx_options->content_drawn, fx_options->content_drawn, &both);

  pixman_region32_t rest;
  pixman_region32_init(&rest);
  pixman_region32_subtract(&rest, glass->base.clip, &both);
  if (pixman_region32_not_empty(&rest)) {
    part = *glass;
    part.base.clip = &rest;
    fx_render_pass_add_texture(pass, &part);
  }
  pixman_region32_fini(&rest);
  pixman_region32_fini(&both);
}

void fx_render_pass_add_blur(struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options) {
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping blur...");
    return;
  }

  struct fx_renderer* renderer = pass->buffer->renderer;
  // Role glass sets its own colour: every blur made for it is ungraded.
  struct fx_render_blur_pass_options role_options;
  struct blur_data role_data;
  if (fx_options->glass.on) {
    role_options = *fx_options;
    role_data = blur_data_ungraded(fx_options->blur_data);
    role_options.blur_data = &role_data;
    fx_options = &role_options;
  }
  struct fx_render_texture_options* tex_options = &fx_options->tex_options;

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  const bool has_strength = fx_options->blur_strength < 1.0;
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  // The saved backdrop only holds content once an optimized blur node has
  // rendered on this output at the current size. Without that, blur the live
  // pass target rather than an empty buffer.
  // Not in a group capture; the stale check covers size, format, curve and validity.
  const bool use_optimized = fx_options->use_optimized_blur && fx_render_pass_optimized_blur_reusable(pass);
  struct fx_framebuffer* buffer = NULL;
  // The unblurred backdrop the blur reads; the lens samples a copy of it.
  struct fx_framebuffer* sharp = use_optimized ? fbos->optimized_no_blur_buffer : NULL;
  // The final upsample draws straight into the pass target unless the blur is stored or the composite would do more
  // than copy it. Glass fuses through the glass composite variants.
  // A rotated shape's outline is its coverage, which only the glass composite draws.
  const bool glass = fx_options->glass.on || fx_options->liquid > 0.0f || fx_options->rim > 0.0f || fx_options->tint_mix[3] > 0.0f
      || fx_options->liquid_rotation != 0.0f;
  struct wlr_box lens_box;
  const int lens_reach = blur_lens_reach(fx_options, &lens_box);
  // The probe reads the blur, which is fresh only inside this frame's damage: a partial redraw (a caret blink) that
  // does not hold the whole shown glass captures nothing.
  const struct wlr_box probe_box = fx_options->probe_box;
  const struct fx_backdrop_probe_source probe_source = {
      .cache = use_optimized,
      .cache_generation = use_optimized ? fbos->optimized_blur_generation : 0,
      .box = probe_box,
      .strength = fx_options->blur_strength,
      .linear = pass->has_color_transform,
  };
  // A redraw of an unchanged backdrop asks for no capture: a stale probe's redraw is drawn again by the next frames,
  // into their older buffers, and would ask for the next one for as long as anything on the output moves.
  const bool probing = fx_options->backdrop_probe != NULL && pass->group_depth == 0 && !wlr_box_empty(&probe_box);
  if (probing && !use_optimized) {
    switch (fx_options->probe_change) {
    case FX_BACKDROP_SAME:
      break;
    case FX_BACKDROP_CHANGED_PARTLY:
      fx_backdrop_probe_mark_part(fx_options->backdrop_probe, fx_options->probe_changed, &probe_box);
      break;
    case FX_BACKDROP_CHANGED:
      fx_backdrop_probe_mark_outdated(fx_options->backdrop_probe);
      break;
    }
  }
  // The glass moved, its blur changed or the cache re-rendered.
  const bool probe_elsewhere = probing && !fx_backdrop_probe_sampled(fx_options->backdrop_probe, &probe_source);
  const bool probe_wanted =
      probe_elsewhere || (probing && !use_optimized && fx_backdrop_probe_outdated(fx_options->backdrop_probe));
  const bool probe_due = probe_wanted && fx_options->probe_redrawn && fx_backdrop_probe_due(fx_options->backdrop_probe);
  // A probe-only node widens no damage, so a partial redraw over it counts too: a poll redraws it whole.
  if (probe_wanted && !probe_due && (fx_options->probe_only || fx_options->probe_redrawn)) {
    const bool changed = fx_options->probe_change == FX_BACKDROP_CHANGED
        || (fx_options->probe_only && fx_options->probe_change == FX_BACKDROP_CHANGED_PARTLY);
    // The glass is where it was: only what lies behind it changed.
    if (probe_elsewhere ? fx_backdrop_probe_sampled_older(fx_options->backdrop_probe, &probe_source) : changed) {
      fx_backdrop_probe_mark_changing(fx_options->backdrop_probe);
    } else if (probe_elsewhere || fx_options->probe_only) {
      fx_backdrop_probe_mark_stale(fx_options->backdrop_probe);
    }
  }
  // A probe-only node draws nothing: it blurs only on the frames its probe samples.
  if (fx_options->probe_only && !probe_due) {
    goto finish;
  }
  const bool glass_fuse = glass_fuse_enabled();
  struct blur_data applied = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
  // A shape (a clock's digits) looks the same whether it reads the cache or the live scene.
  const bool lightest = fx_options->glass.on && (!use_optimized || fx_options->shape_spread > 0.0f)
      && !is_scene_blur_enabled(&applied);
  if (lightest) {
    applied = role_data = blur_data_role_glass_live(&applied);
    role_options.blur_strength = 1.0f;
  }
  // Glass whose strength leaves no blur pass (clear Liquid) tints and bends the sharp backdrop.
  const bool sharp_glass = glass && !is_scene_blur_enabled(&applied);
  // A run of live nodes blurred together (fx_render_pass_begin_shared_blur); a probe reads the shared blur.
  bool shared = pass->shared_blur.active
      && !use_optimized
      && !lightest
      && !sharp_glass
      && !fx_options->probe_only
      && fx_options->blur_strength == pass->shared_blur.strength
      && pass->group_depth == 0
      && pass->animation_depth == 0
      && (!pass->shared_blur.fused || blur_composite_is_copy(pass, tex_options));
  if (shared) {
    sharp = pass->shared_blur.sharp;
  } else if (pass->shared_blur.active) {
    // This node's own blur reuses the scratch buffers that hold the shared one.
    fx_render_pass_end_shared_blur(pass);
  }
  // A fade (strength below full_strength) mixes two stored levels, sharp, half and full strength, instead of
  // blurring each frame at a new strength; only while the backdrop holds still.
  struct fx_framebuffer* buffer_cached = NULL;
  struct fx_framebuffer* fade_source = NULL;
  float fade_mix = 0.0f;
  const bool fading = has_strength && fx_options->blur_full_strength > fx_options->blur_strength;
  // The stored blurs carry the grade that a probe-only node leaves out.
  const struct blur_data ungraded = blur_data_ungraded(fx_options->blur_data);
  const bool stored =
      use_optimized && !sharp_glass && !(fx_options->probe_only && !blur_data_equal(fx_options->blur_data, &ungraded));
  if (stored && fading) {
    struct fx_render_blur_pass_options level = *fx_options;
    level.blur_strength = fx_options->blur_full_strength;
    // A backdrop that changes each frame (video) would blur both levels each frame: keep the single blur then.
    const bool backdrop_still = fbos->optimized_blur_rebuilt_frame + 1 < fbos->frame;
    struct fx_framebuffer* full = strength_blur(pass, &level, backdrop_still, NULL);
    const float fade = fx_options->blur_strength / fx_options->blur_full_strength;
    level.blur_strength = fx_options->blur_full_strength * 0.5f;
    // A light blur has no stored level at half strength (strength_blur): mix full with sharp then.
    const struct blur_data half_data = blur_data_apply_strength(fx_options->blur_data, level.blur_strength);
    const bool has_half = is_scene_blur_enabled(&half_data) && blur_reads_once(&half_data);
    struct fx_framebuffer* half = full != NULL && has_half ? strength_blur(pass, &level, true, full) : NULL;
    if (full != NULL && !has_half) {
      buffer_cached = full;
      fade_source = fbos->optimized_no_blur_buffer;
      fade_mix = 1.0f - fade;
    } else if (half != NULL && fade >= 0.5f) {
      buffer_cached = full;
      fade_source = half;
      fade_mix = (1.0f - fade) * 2.0f;
    } else if (half != NULL) {
      buffer_cached = half;
      fade_source = fbos->optimized_no_blur_buffer;
      fade_mix = 1.0f - fade * 2.0f;
    }
  }
  // A step of a fade takes no slot from the two levels the next steps mix.
  if (stored && !fading) {
    buffer_cached = strength_blur(pass, fx_options, true, NULL);
  }
  // Fading in from the sharp source: one opaque draw, so nothing under the node needs drawing.
  const bool fades_in = fx_options->fade_from_source && buffer_cached != NULL && !has_strength;
  bool fuse = shared ? pass->shared_blur.fused
                     : buffer_cached == NULL
          && !(glass && !glass_fuse)
          && !sharp_glass
          && !fx_options->probe_only
          && blur_composite_is_copy(pass, tex_options);
  struct blur2_composite_shader* composite_wait = NULL;
  struct blur2_composite_shader* composite_fallback = NULL;
  if (fuse && !fx_options->glass.on && glass) {
    const bool effects = blur_data_should_parameters_blur_effects(&applied);
    const bool flares = corners_flared(&tex_options->corners);
    struct blur2_composite_shader* composite =
        fx_renderer_select_blur2_glass_composite(renderer, effects, flares);
    if (!fx_renderer_use_program(
            renderer, pass, NULL, &composite->variant.state, ensure_blur2_composite_job, composite
        )) {
      composite_wait = composite;
      if (flares) {
        struct blur2_composite_shader* plain =
            fx_renderer_select_blur2_glass_composite(renderer, effects, false);
        if (program_ready(&plain->variant.state)) {
          composite_fallback = plain;
        }
      }
      if (composite_fallback == NULL) {
        fuse = false;
        if (shared) {
          shared = false;
          fx_render_pass_end_shared_blur(pass);
          sharp = NULL;
        }
      }
    }
  }
  // A blur no other node reads takes the glass's colours on its half-resolution level, a quarter of the pixels.
  const bool shaped = fx_options->shape_spread > 0.0f;
  const bool toned = fuse
      && !shared
      && fx_options->glass.on
      && blur_reads_once(&applied)
      && fx_renderer_use_program(
          renderer, pass, NULL, &renderer->shaders.glass[GLASS_INTERIOR].variant.state, ensure_glass_job,
          &renderer->shaders.glass[GLASS_INTERIOR]
      )
      && fx_renderer_use_program(
          renderer, pass, NULL, &renderer->shaders.glass[shaped ? GLASS_SHAPED : GLASS_EDGE].variant.state,
          ensure_glass_job, &renderer->shaders.glass[shaped ? GLASS_SHAPED : GLASS_EDGE]
      );
  struct blur_data final_upsample = shared ? pass->shared_blur.final_upsample : (struct blur_data){0};
  TRACY_ZONE_TEXT_f("Use Optimized Blur: %d", fx_options->use_optimized_blur);
  TRACY_ZONE_TEXT_f("Fused Composite: %d", fuse);
  if (shared) {
    buffer = pass->shared_blur.blur;
  } else if (buffer_cached != NULL) {
    buffer = buffer_cached;
  } else if (use_optimized && sharp_glass) {
    // The saved backdrop is not the pass target, so the glass samples it in place.
    buffer = sharp;
  } else {
    struct fx_render_blur_pass_options blur_options = *fx_options;
    if (use_optimized) {
      blur_options.current_buffer = sharp;
    } else {
      // The blur reads the clip expanded by its kernel size; the lens reads the node box.
      pixman_region32_t reads;
      pixman_region32_init_rect(&reads, fx_options->tex_options.base.dst_box.x, fx_options->tex_options.base.dst_box.y,
                                fx_options->tex_options.base.dst_box.width, fx_options->tex_options.base.dst_box.height);
      if (fx_options->tex_options.base.clip != NULL) {
        pixman_region32_intersect(&reads, &reads, fx_options->tex_options.base.clip);
      }
      // The blur reads its kernel around the clip; the sharp copies read the lens reach around the box.
      wlr_region_expand(&reads, &reads, blur_data_reach(&applied));
      const struct wlr_box* box = &fx_options->tex_options.base.dst_box;
      pixman_region32_union_rect(&reads, &reads, box->x - lens_reach, box->y - lens_reach,
                                 box->width + 2 * lens_reach, box->height + 2 * lens_reach);
      blur_options.current_buffer = animation_backdrop(pass, pass->animation_depth > 0 ? &reads : NULL);
      pixman_region32_fini(&reads);
    }
    sharp = blur_options.current_buffer;
    if (sharp_glass) {
      // The live target cannot be sampled while it is drawn into: copy the node's rectangle, and the lens reach
      // only for the lens layer, which samples this copy too.
      buffer = ensure_offscreen_buffer(pass, &target_buffers(pass)->lens_source, true);
      const struct wlr_box* box = &fx_options->tex_options.base.dst_box;
      const int reach = fx_options->lens > 0.0f ? lens_reach : 0;
      pixman_region32_t region;
      pixman_region32_init_rect(&region, box->x - reach, box->y - reach, box->width + 2 * reach,
                                box->height + 2 * reach);
      if (buffer != NULL && !fx_render_pass_read_to_buffer(pass, &region, buffer, sharp)) {
        buffer = NULL;
      }
      pixman_region32_fini(&region);
      fx_framebuffer_bind(pass->buffer);
    } else {
      pixman_region32_t blurred;
      blur_options_reads(&blurred, fx_options, &lens_box);
      blur_options.tex_options.base.clip = &blurred;
      // A probe averages the half-resolution level, in the backdrop's own colours.
      buffer = get_main_buffer_blur(
          pass, &blur_options, fuse || fx_options->probe_only ? &final_upsample : NULL,
          toned && !probe_due ? &fx_options->glass : NULL, NULL
      );
      pixman_region32_fini(&blurred);
    }
  }
  TRACY_ZONE_TEXT_f("Optimized Blur Successfully Used: %d", buffer && use_optimized);
  if (!buffer) {
    pass->animation_failed = true;
    goto finish;
  }
  struct wlr_texture* wlr_texture = fx_texture_from_buffer(&renderer->wlr_renderer, buffer->buffer);
  if (wlr_texture == NULL) {
    pass->animation_failed = true;
    goto finish;
  }
  struct fx_texture* blur_texture = fx_get_texture(wlr_texture);

  // A fallback from an unready glass composite draws from a full-size buffer; wait so the probe samples the half-res level.
  const bool probe_wait = probe_due
      && !fuse
      && composite_wait != NULL
      && atomic_load_explicit(&composite_wait->variant.state, memory_order_acquire) != PROGRAM_FAILED;
  if (probe_wait) {
    fx_backdrop_probe_mark_stale(fx_options->backdrop_probe);
    fx_renderer_wait_program(renderer, pass, tex_options->base.clip, &composite_wait->variant.state);
  }
  if (probe_due && !probe_wait) {
    // The half-resolution level holds the probe's box at half the coordinates.
    const int texel = buffer->buffer->width < pass->buffer->buffer->width ? 2 : 1;
    const int left = probe_box.x / texel, top = probe_box.y / texel;
    const struct wlr_box level_box = {
        left, top, (probe_box.x + probe_box.width + texel - 1) / texel - left,
        (probe_box.y + probe_box.height + texel - 1) / texel - top
    };
    if (!shared) {
      fx_backdrop_probe_capture(
          fx_options->backdrop_probe, blur_texture->tex, blur_texture->target, buffer->buffer->width,
          buffer->buffer->height, &level_box, pass->has_color_transform, &probe_source
      );
      fx_framebuffer_bind(pass->buffer);
    } else if (!fx_backdrop_probe_queue(fx_options->backdrop_probe, &level_box, pass->has_color_transform, &probe_source)) {
      // The run's end draws every probe queued in it at once.
      fx_backdrop_probe_mark_stale(fx_options->backdrop_probe);
    }
  }
  if (toned && probe_due) {
    // Through the 8-bit level as on every other frame, so a probe leaves the picture as it is.
    pixman_region32_t reads;
    blur_options_reads(&reads, fx_options, &lens_box);
    tone_blur_level(pass, fx_options, &final_upsample, buffer, &reads);
    pixman_region32_fini(&reads);
  }
  if (fx_options->probe_only) {
    wlr_texture_destroy(&blur_texture->wlr_texture);
    goto finish;
  }

  // Get a stencil of the window ignoring transparent regions
  bool masked = false;
  // A copy: the non-fused path below overwrites dst_box with the whole buffer.
  const struct wlr_box mask_box = fx_options->tex_options.base.dst_box;
  if (fx_options->ignore_alpha > 0.0f && fx_options->tex_options.base.texture) {
    masked = stencil_mask_init(pass, &mask_box);
  }
  if (masked) {
    struct fx_render_texture_options tex_options = fx_options->tex_options;
    tex_options.discard_transparent = fx_options->ignore_alpha;
    // The stencil is the surface's shape: test its own alpha, not the blur fade, or a fading surface loses its whole
    // blur at once when fade x pixel alpha drops below the threshold.
    tex_options.base.alpha = NULL;
    tex_options.clipped_region = fx_options->clipped_region;
    fx_render_pass_add_texture(pass, &tex_options);

    stencil_mask_close(true);
  }

  // Lens: a copy of the sharp backdrop, only the shape's rectangle. The live target cannot be sampled while it is
  // drawn into, and the blur buffers hold only the blurred image.
  struct wlr_texture* lens = NULL;
  static int lens_enabled = -1;
  if (lens_enabled < 0) {
    const char* env = getenv("ANDROMEDA_LENS");
    lens_enabled = env == NULL || strcmp(env, "0") != 0;
  }
  if (sharp_glass && fx_options->lens > 0.0f) {
    lens = wlr_texture;
  } else if (lens_enabled && glass && fx_options->lens > 0.0f && sharp != NULL
             && (sharp == fbos->optimized_no_blur_buffer || shared) && !wlr_box_empty(&lens_box)) {
    // The cached or shared backdrop is not the pass target, so the lens samples it in place.
    lens = fx_texture_from_buffer(&renderer->wlr_renderer, sharp->buffer);
  } else if (lens_enabled && glass && fx_options->lens > 0.0f && sharp != NULL && !wlr_box_empty(&lens_box)) {
    struct fx_framebuffer* copy = ensure_offscreen_buffer(pass, &target_buffers(pass)->lens_source, true);
    if (copy != NULL) {
      pixman_region32_t region;
      const struct wlr_box read = {lens_box.x - lens_reach, lens_box.y - lens_reach, lens_box.width + 2 * lens_reach,
                                   lens_box.height + 2 * lens_reach};
      pixman_region32_init_rect(&region, read.x, read.y, read.width, read.height);
      frame_stats.lens++;
      frame_stats.lens_px += (uint64_t)read.width * (uint64_t)read.height;
      if (fx_render_pass_read_to_buffer(pass, &region, copy, sharp)) {
        lens = fx_texture_from_buffer(&renderer->wlr_renderer, copy->buffer);
      }
      pixman_region32_fini(&region);
      fx_framebuffer_bind(pass->buffer);
    }
  }

  if (fx_options->glass.on) {
    float alpha = wlr_render_texture_options_get_alpha(&tex_options->base);
    struct fx_framebuffer* source_buffer = buffer == buffer_cached ? fade_source : NULL;
    float source_mix = fade_mix;
    if (fades_in && alpha < 1.0f) {
      source_buffer = sharp;
      source_mix = 1.0f - alpha;
      alpha = 1.0f;
    }
    struct wlr_texture* source =
        source_buffer != NULL ? fx_texture_from_buffer(&renderer->wlr_renderer, source_buffer->buffer) : NULL;
    tex_options->clipped_region = fx_options->clipped_region;
    const enum glass_source reads = toned ? GLASS_TONED : fuse ? GLASS_LEVEL : GLASS_FINISHED;
    render_glass(pass, fx_options, blur_texture, reads, &final_upsample, source, source_mix, alpha);
    if (source != NULL) {
      wlr_texture_destroy(source);
    }
  } else if (fuse) {
    render_blur_composite(
        pass, fx_options, buffer, blur_texture, &final_upsample, glass, lens, composite_wait, composite_fallback
    );
  } else {
    // Draw the blurred texture
    tex_options->base.dst_box = (struct wlr_box){
        .x = 0,
        .y = 0,
        .width = pass->buffer->buffer->width,
        .height = pass->buffer->buffer->height,
    };
    tex_options->base.src_box = (struct wlr_fbox){
        .x = 0,
        .y = 0,
        .width = buffer->buffer->width,
        .height = buffer->buffer->height,
    };
    tex_options->base.texture = &blur_texture->wlr_texture;
    tex_options->texel_size = pass->buffer->buffer->width / buffer->buffer->width;
    if (pass->has_color_transform) {
      tex_options->base.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
    }
    // since we're capturing from the fbo, transform will always be normal
    tex_options->base.transform = WL_OUTPUT_TRANSFORM_NORMAL;
    tex_options->clipped_region = fx_options->clipped_region;
    tex_options->liquid = fx_options->liquid;
    tex_options->rim = fx_options->rim;
    tex_options->lens = fx_options->lens;
    memcpy(tex_options->tint_mix, fx_options->tint_mix, sizeof(tex_options->tint_mix));
    tex_options->liquid_box = fx_options->liquid_box;
    memcpy(tex_options->liquid_frac, fx_options->liquid_frac, sizeof(tex_options->liquid_frac));
    tex_options->liquid_exact_clip = fx_options->liquid_exact_clip;
    tex_options->liquid_radius = fx_options->liquid_radius;
    tex_options->liquid_rotation = fx_options->liquid_rotation;
    tex_options->flare_across = fx_options->flare_across;
    tex_options->liquid_scale = fx_options->liquid_scale;
    tex_options->merge = fx_options->merge;
    memcpy(tex_options->light, fx_options->light, sizeof(tex_options->light));
    tex_options->lens_texture = lens;
    // The bezel takes the body's grade: none over the sharp copy, else the blur's at this strength.
    tex_options->lens_grade = sharp_glass ? NULL : &applied;
    tex_options->bend_inside = true;
    const float* alpha = tex_options->base.alpha;
    const float opaque = 1.0f;
    struct wlr_texture* source = NULL;
    if (fade_source != NULL && buffer == buffer_cached && fade_mix > 0.0f) {
      source = fx_texture_from_buffer(&renderer->wlr_renderer, fade_source->buffer);
      if (source != NULL) {
        tex_options->source_texture = source;
        tex_options->source_mix = fade_mix;
      }
    } else if (fades_in && alpha != NULL && *alpha < 1.0f) {
      source = fx_texture_from_buffer(&renderer->wlr_renderer, sharp->buffer);
      if (source != NULL) {
        tex_options->source_texture = source;
        tex_options->source_mix = 1.0f - *alpha;
        tex_options->base.alpha = &opaque;
      }
    }
    pass->glass_composite_wait = composite_wait;
    if (source == NULL && !masked) {
      render_glass_with_content(pass, fx_options, tex_options);
    } else {
      fx_render_pass_add_texture(pass, tex_options);
    }
    pass->glass_composite_wait = NULL;
    if (source != NULL) {
      wlr_texture_destroy(source);
      tex_options->source_texture = NULL;
      tex_options->source_mix = 0.0f;
      tex_options->base.alpha = alpha;
    }
    tex_options->lens_texture = NULL;
    tex_options->lens_grade = NULL;
    tex_options->bend_inside = false;
  }
  if (lens != NULL && lens != wlr_texture) {
    wlr_texture_destroy(lens);
  }

  wlr_texture_destroy(&blur_texture->wlr_texture);

  // Finish stenciling
  if (masked) {
    stencil_mask_fini(&mask_box);
  }

finish:
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

bool fx_render_pass_begin_shared_blur(
    struct fx_gles_render_pass* pass, const pixman_region32_t* clip, const struct blur_data* blur_data, float strength,
    pixman_region32_t* lens_region
) {
  fx_render_pass_end_shared_blur(pass);
  if (pass->fx_offscreen_buffers == NULL || pass->group_depth != 0 || pass->animation_depth != 0) {
    return false;
  }
  struct fx_render_blur_pass_options options = {
      .tex_options.base.clip = clip,
      .blur_data = blur_data,
      .blur_strength = strength,
      .current_buffer = pass->buffer,
  };
  const bool fused = glass_fuse_enabled();
  struct blur_data final_upsample = {0};
  struct fx_framebuffer* blur = get_main_buffer_blur(pass, &options, fused ? &final_upsample : NULL, NULL, NULL);
  if (blur == NULL) {
    fx_framebuffer_bind(pass->buffer);
    return false;
  }
  struct fx_framebuffer* sharp = NULL;
  if (pixman_region32_not_empty(lens_region)) {
    // The lens bends the sharp backdrop; the pass target cannot be sampled while the run draws into it.
    sharp = ensure_offscreen_buffer(pass, &target_buffers(pass)->lens_source, true);
    if (sharp == NULL || !fx_render_pass_read_to_buffer(pass, lens_region, sharp, pass->buffer)) {
      fx_framebuffer_bind(pass->buffer);
      return false;
    }
    frame_stats.lens++;
    frame_stats.lens_px += region_area(lens_region);
  }
  fx_framebuffer_bind(pass->buffer);
  pass->shared_blur.active = true;
  pass->shared_blur.strength = strength;
  pass->shared_blur.blur = blur;
  pass->shared_blur.sharp = sharp;
  pass->shared_blur.fused = fused;
  pass->shared_blur.final_upsample = final_upsample;
  return true;
}

void fx_render_pass_end_shared_blur(struct fx_gles_render_pass* pass) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  if (pass->shared_blur.active && fx_backdrop_probes_queued(renderer)) {
    struct wlr_buffer* source = pass->shared_blur.blur->buffer;
    struct wlr_texture* texture = fx_texture_from_buffer(&renderer->wlr_renderer, source);
    const struct fx_texture* blur = texture != NULL ? fx_get_texture(texture) : NULL;
    fx_backdrop_probes_flush(
        renderer, blur != NULL ? blur->tex : 0, blur != NULL ? blur->target : 0, source->width, source->height
    );
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    fx_framebuffer_bind(pass->buffer);
  }
  pass->shared_blur.active = false;
  pass->shared_blur.blur = NULL;
  pass->shared_blur.sharp = NULL;
}

bool fx_render_pass_optimized_blur_stale(const struct fx_gles_render_pass* pass) {
  const struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  // A group capture neither draws the output blur nor can render it.
  return pass->group_depth == 0
      && fbos != NULL
      && fbos->optimized_no_blur_buffer != NULL
      && (!fbos->optimized_blur_valid
          || fbos->optimized_blur_sdr_tf != linear_sdr_tf(pass)
          || !optimized_buffer_fits(pass, fbos->optimized_no_blur_buffer));
}

bool fx_render_pass_optimized_blur_reusable(const struct fx_gles_render_pass* pass) {
  const struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  return pass->group_depth == 0
      && fbos != NULL
      && fbos->optimized_no_blur_buffer != NULL
      && !fx_render_pass_optimized_blur_stale(pass);
}

bool fx_render_pass_optimized_blur_lost(const struct fx_gles_render_pass* pass) {
  const struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  return pass->group_depth == 0
      && fbos != NULL
      && (fbos->optimized_no_blur_buffer == NULL || fx_render_pass_optimized_blur_stale(pass));
}

// The sharp buffer to render the backdrop into. One that a live texture still samples stays with that texture; its
// pixels move to a new buffer, since a partial render keeps the rest.
static struct fx_framebuffer* optimized_source_target(struct fx_gles_render_pass* pass) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  struct fx_framebuffer* shown = fbos->optimized_no_blur_buffer;
  const bool shared =
      shown != NULL && fbos->optimized_source_copy != NULL && fbos->optimized_source_copy->buffer == shown;
  fbos->optimized_source_copy = NULL;
  if (!shared) {
    return ensure_offscreen_buffer(pass, &fbos->optimized_no_blur_buffer, false);
  }
  fbos->optimized_no_blur_buffer = NULL;
  struct fx_framebuffer* target = ensure_offscreen_buffer(pass, &fbos->optimized_no_blur_buffer, false);
  if (target != NULL && fbos->optimized_blur_valid && optimized_buffer_fits(pass, shown)) {
    pixman_region32_t whole;
    pixman_region32_init_rect(&whole, 0, 0, shown->buffer->width, shown->buffer->height);
    fbos->optimized_blur_valid = fx_render_pass_read_to_buffer(pass, &whole, target, shown);
    pixman_region32_fini(&whole);
  } else {
    fbos->optimized_blur_valid = false;
  }
  wlr_buffer_drop(shown->buffer);
  return target;
}

struct fx_framebuffer* fx_render_pass_begin_optimized_source(struct fx_gles_render_pass* pass) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  if (fbos == NULL || pass->animation_depth != 0 || pass->optimized_source_parent != NULL) {
    return NULL;
  }
  if (!optimized_buffer_fits(pass, fbos->optimized_no_blur_buffer)) {
    fbos->optimized_blur_valid = false;
  }
  struct fx_framebuffer* target = optimized_source_target(pass);
  if (target == NULL) {
    return NULL;
  }
  pass->optimized_source_copy = NULL;
  pass->optimized_source_parent = pass->buffer;
  pass->optimized_source_suppress = pass->suppress_updated;
  pass->buffer = target;
  pass->suppress_updated = true;
  fx_framebuffer_bind(target);
  return target;
}

void fx_render_pass_end_optimized_source(struct fx_gles_render_pass* pass) {
  if (pass->optimized_source_parent == NULL) {
    return;
  }
  pass->buffer = pass->optimized_source_parent;
  pass->suppress_updated = pass->optimized_source_suppress;
  pass->optimized_source_parent = NULL;
  fx_framebuffer_bind(pass->buffer);
}

bool fx_render_pass_add_optimized_blur(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options
) {
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping optimized blur...");
    return false;
  }
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_box dst_box = fx_options->tex_options.base.dst_box;

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f(
      "dst_box (WxH, X, Y): %dx%d, %d, %d", fx_options->tex_options.base.dst_box.width,
      fx_options->tex_options.base.dst_box.height, fx_options->tex_options.base.dst_box.x,
      fx_options->tex_options.base.dst_box.y
  );
  // clip_box is optional: a shared blur has none.
  const struct wlr_box tracy_clip =
      fx_options->tex_options.clip_box != NULL ? *fx_options->tex_options.clip_box : (struct wlr_box){0};
  TRACY_ZONE_TEXT_f(
      "clip_box (WxH, X, Y): %dx%d, %d, %d", tracy_clip.width, tracy_clip.height, tracy_clip.x, tracy_clip.y
  );
  (void)tracy_clip;
  TRACY_ZONE_TEXT_f(
      "src_box (WxH, X, Y): %lfx%lf, %lf, %lf", fx_options->tex_options.base.src_box.width,
      fx_options->tex_options.base.src_box.height, fx_options->tex_options.base.src_box.x,
      fx_options->tex_options.base.src_box.y
  );
  TRACY_ZONE_TEXT_f("Ignore Alpha: %f", fx_options->ignore_alpha);
  TRACY_ZONE_TEXT_f("Discard Transparent: %f", fx_options->tex_options.discard_transparent);
  TRACY_ZONE_TEXT_f("Use Optimized Blur: %d", fx_options->use_optimized_blur);
  TRACY_ZONE_TEXT_f("Blur Options:");
  TRACY_ZONE_TEXT_f("\tNum Blur Passes: %d", fx_options->blur_data->num_passes);
  TRACY_ZONE_TEXT_f("\tBlur Radius: %f", fx_options->blur_data->radius);
  TRACY_ZONE_TEXT_f("\tBrightness: %f", fx_options->blur_data->brightness);
  TRACY_ZONE_TEXT_f("\tContrast: %f", fx_options->blur_data->contrast);
  TRACY_ZONE_TEXT_f("\tNoise: %f", fx_options->blur_data->noise);
  TRACY_ZONE_TEXT_f("\tSaturation: %f", fx_options->blur_data->saturation);
  push_fx_debug(renderer);

  pixman_region32_t clip;
  pixman_region32_init_rect(&clip, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  if (fx_options->tex_options.base.clip != NULL) {
    pixman_region32_intersect(&clip, &clip, fx_options->tex_options.base.clip);
  }

  // Save the backdrop; the glass that reads it blurs what it needs (strength_blur). A buffer that does not fit is
  // replaced below and holds nothing yet; one that fits keeps its last render until a new one is written.
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  if (!optimized_buffer_fits(pass, fbos->optimized_no_blur_buffer)) {
    fbos->optimized_blur_valid = false;
    fbos->optimized_blur_generation++;
    fbos->optimized_blur_rebuilt_frame = fbos->frame;
    if (getenv("ANDROMEDA_BLUR_DEBUG") != NULL) {
      wlr_log(WLR_INFO, "blur cache buffers replaced (size or format change); cache invalid");
    }
  }
  struct fx_framebuffer* no_blur_buffer = optimized_source_target(pass);
  struct fx_framebuffer* backdrop =
      fx_options->current_buffer != NULL ? fx_options->current_buffer : animation_backdrop(pass, NULL);
  bool rendered = false;
  if (no_blur_buffer != NULL && backdrop != NULL) {
    rendered = backdrop == no_blur_buffer || fx_render_pass_read_to_buffer(pass, &clip, no_blur_buffer, backdrop);
    fbos->optimized_blur_valid = rendered;
    fbos->optimized_source_copy = backdrop == no_blur_buffer ? pass->optimized_source_copy : NULL;
    fbos->optimized_blur_sdr_tf = linear_sdr_tf(pass);
    // A strength blur reads the backdrop within its reach: a rebuild removes only that reach from each valid region.
    const uint64_t previous = fbos->optimized_blur_generation++;
    fbos->optimized_blur_rebuilt_frame = fbos->frame;
    for (size_t s = 0; s < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); s++) {
      struct fx_strength_blur* slot = &fbos->strength_blurs[s];
      if (slot->generation != previous) {
        continue;
      }
      const int reach = blur_data_reach(&slot->data);
      pixman_region32_t reads;
      pixman_region32_init(&reads);
      wlr_region_expand(&reads, &clip, reach);
      pixman_region32_subtract(&slot->valid, &slot->valid, &reads);
      pixman_region32_fini(&reads);
      slot->generation = fbos->optimized_blur_generation;
    }
    if (rendered) {
      int rects = 0;
      const pixman_box32_t* boxes = pixman_region32_rectangles(&clip, &rects);
      for (int i = 0; i < rects; i++) {
        fbos->optimized_blur_pixels += (uint64_t)(boxes[i].x2 - boxes[i].x1) * (boxes[i].y2 - boxes[i].y1);
      }
    }
  }

  pixman_region32_fini(&clip);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
  return rendered;
}

bool fx_render_pass_read_to_buffer(
    struct fx_gles_render_pass* pass, pixman_region32_t* _region, struct fx_framebuffer* dst_buffer,
    struct fx_framebuffer* src_buffer
) {
  if (!_region || !pixman_region32_not_empty(_region)) {
    return true;
  }
  bool copied = false;
  TRACY_BOTH_ZONES_START(pass->buffer->renderer);

  pixman_region32_t region;
  pixman_region32_init(&region);
  pixman_region32_copy(&region, _region);

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_texture* src_tex = renderer->fail_target_copies_for_test
      ? NULL
      : fx_texture_from_buffer(&renderer->wlr_renderer, src_buffer->buffer);
  if (src_tex == NULL) {
    goto done;
  }

  // These buffers hold whatever the pass target holds, so the copy must not
  // convert anything. In two-pass mode that is linear light: leaving the
  // transfer function unset would make the texture path treat the source as
  // sRGB-encoded and decode it, darkening the copied region on every hop.
  // EXT_LINEAR selects the identity conversion.
  struct wlr_render_texture_options options = {
      .texture = src_tex,
      .clip = &region,
      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
      .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      .dst_box =
          (struct wlr_box){
              .x = 0,
              .y = 0,
              .width = dst_buffer->buffer->width,
              .height = dst_buffer->buffer->height,
          },
      .src_box = (struct wlr_fbox){
          .x = 0,
          .y = 0,
          .width = src_buffer->buffer->width,
          .height = src_buffer->buffer->height,
      },
  };
  if (pass->has_color_transform) {
    options.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
  }

  // Draw onto the dst_buffer. Only the pass target feeds the output
  // transform, so a copy into an offscreen buffer must not extend the
  // region that gets copied out at submit time.
  const bool suppress_updated = pass->suppress_updated;
  pass->suppress_updated = suppress_updated || dst_buffer != pass->buffer;
  fx_framebuffer_bind(dst_buffer);
  wlr_render_pass_add_texture(&pass->base, &options);
  pass->suppress_updated = suppress_updated;
  wlr_texture_destroy(src_tex);

  // Bind back to the main WLR buffer
  fx_framebuffer_bind(pass->buffer);
  copied = true;

done:
  pass->animation_failed |= !copied;
  TRACY_BOTH_ZONES_END;

  pixman_region32_fini(&region);
  return copied;
}

// The tiles lie one below the other, in the order of the region's boxes.
static struct wlr_box tiles_extent(const pixman_region32_t* region) {
  struct wlr_box extent = {0};
  int count = 0;
  const pixman_box32_t* boxes = pixman_region32_rectangles(region, &count);
  for (int i = 0; i < count; i++) {
    const int width = boxes[i].x2 - boxes[i].x1;
    extent.width = width > extent.width ? width : extent.width;
    extent.height += boxes[i].y2 - boxes[i].y1;
  }
  return extent;
}

bool fx_render_pass_save_tiles(
    struct fx_gles_render_pass* pass, struct wlr_texture** tiles, const pixman_region32_t* region
) {
  struct fx_framebuffer* source = pass->buffer;
  struct fx_renderer* renderer = source->renderer;
  if (*tiles != NULL) {
    wlr_texture_destroy(*tiles);
    *tiles = NULL;
  }
  if (pass->has_color_transform || source != pass->output_buffer) {
    return false;
  }
  // Deeper formats would lose bits.
  switch (source->drm_format) {
  case DRM_FORMAT_ARGB8888:
  case DRM_FORMAT_XRGB8888:
  case DRM_FORMAT_ABGR8888:
  case DRM_FORMAT_XBGR8888:
    break;
  default:
    return false;
  }
  const struct wlr_box extent = tiles_extent(region);
  struct fx_texture* texture = fx_texture_create(renderer, extent.width, extent.height);
  if (texture == NULL) {
    return false;
  }
  texture->target = GL_TEXTURE_2D;
  texture->has_alpha = pixel_format_has_alpha(source->drm_format);
  texture->drm_format = DRM_FORMAT_INVALID;

  push_fx_debug(renderer);
  while (glGetError() != GL_NO_ERROR) {
  }
  fx_framebuffer_bind(source);
  glGenTextures(1, &texture->tex);
  glBindTexture(GL_TEXTURE_2D, texture->tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  // GLES refuses a copy that would have to make up an alpha channel.
  const GLenum format = texture->has_alpha ? GL_RGBA : GL_RGB;
  glTexImage2D(GL_TEXTURE_2D, 0, format, extent.width, extent.height, 0, format, GL_UNSIGNED_BYTE, NULL);
  int count = 0, top = 0;
  const pixman_box32_t* boxes = pixman_region32_rectangles(region, &count);
  for (int i = 0; i < count; i++) {
    const int height = boxes[i].y2 - boxes[i].y1;
    glCopyTexSubImage2D(
        GL_TEXTURE_2D, 0, 0, top, boxes[i].x1, boxes[i].y1, boxes[i].x2 - boxes[i].x1, height
    );
    top += height;
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  const bool ok = glGetError() == GL_NO_ERROR;
  pop_fx_debug(renderer);
  if (!ok) {
    wlr_texture_destroy(&texture->wlr_texture);
    return false;
  }
  *tiles = &texture->wlr_texture;
  return true;
}

void fx_render_pass_draw_tiles(
    struct fx_gles_render_pass* pass, struct wlr_texture* tiles, const pixman_region32_t* region,
    const pixman_region32_t* clip
) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_texture* texture = fx_get_texture(tiles);
  struct tex_shader* shader =
      select_tex_shader(renderer, texture, texture->has_alpha, false, false, false, false);
  if (!ensure_tex_program(shader)) {
    return;
  }
  push_fx_debug(renderer);
  setup_blending(WLR_RENDER_BLEND_MODE_NONE);
  const struct wlr_render_texture_options options = {.texture = tiles, .filter_mode = WLR_SCALE_FILTER_NEAREST};
  const struct tex_common_state common = {.tint_mix = (const float[4]){0}};
  bind_tex_common(pass, shader, texture, &options, 1.0f, &common);
  int count = 0, top = 0;
  const pixman_box32_t* boxes = pixman_region32_rectangles(region, &count);
  for (int i = 0; i < count; i++) {
    const struct wlr_box box = {
        .x = boxes[i].x1, .y = boxes[i].y1, .width = boxes[i].x2 - boxes[i].x1, .height = boxes[i].y2 - boxes[i].y1,
    };
    const struct wlr_fbox source = {
        .y = (double)top / tiles->height,
        .width = (double)box.width / tiles->width,
        .height = (double)box.height / tiles->height,
    };
    set_proj_matrix(shader->proj, pass->projection_matrix, &box);
    set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &source);
    render(&box, clip, shader->pos_attrib);
    render_pass_mark_updated(pass, &box, clip);
    top += box.height;
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  pop_fx_debug(renderer);
  frame_stats.tile_draws++;
}

bool fx_render_pass_save_effect_capture(struct fx_gles_render_pass* pass) {
  struct fx_framebuffer* output = pass->output_buffer;
  struct fx_renderer* renderer = output->renderer;
  struct fx_framebuffer** capture = &output->effect_capture_buffer;
  const int width = output->buffer->width, height = output->buffer->height;
  if (*capture != NULL && (*capture)->buffer->n_locks > 0) {
    // A reader still holds the previous copy; it keeps that one.
    fx_framebuffer_release_effect_capture(output);
  }
  struct wlr_allocator* allocator =
      pass->fx_offscreen_buffers != NULL ? pass->fx_offscreen_buffers->allocator : renderer->allocator;
  bool failed = allocator == NULL || renderer->fail_effect_capture_for_test, ok = false;
  fx_framebuffer_get_or_create_custom(renderer, allocator, width, height, output->drm_format, capture, &failed);
  if (!failed && *capture != NULL) {
    (*capture)->effect_capture_parent = output;
    if (!pass->has_color_transform) {
      ok = fx_framebuffer_copy(
          *capture, pass->buffer, WLR_COLOR_TRANSFER_FUNCTION_SRGB, WLR_COLOR_TRANSFER_FUNCTION_SRGB
      );
    } else if (output->capture_sdr) {
      // The SDR view of a transformed output: its linear blend buffer,
      // encoded with the curve its SDR content was decoded with.
      ok = fx_framebuffer_copy(*capture, pass->buffer, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, pass->sdr_tf);
    } else {
      pass->output_buffer = *capture;
      ok = pixman_region32_not_empty(&pass->updated_region) && render_pass_apply_output_transform(pass);
      pass->output_buffer = output;
    }
  }
  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
  pass->effect_capture_saved = ok;
  if (!ok && !renderer->effect_capture_failure_logged) {
    renderer->effect_capture_failure_logged = true;
    wlr_log(
        WLR_ERROR,
        "Cannot save an effect capture: frames show without in-place effects, excluded surfaces turn captures black"
    );
  }
  return ok;
}

bool fx_render_pass_copy_out(struct fx_gles_render_pass* pass, struct wlr_buffer* destination) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_texture* texture = NULL;
  struct fx_framebuffer* target = NULL;
  bool ok = false;
  if (pass->has_color_transform) {
    target = fx_framebuffer_get_or_create(renderer, destination);
    if (target != NULL) {
      struct fx_framebuffer* output = pass->output_buffer;
      const GLuint lut = pass->output_lut;
      pass->output_buffer = target;
      pass->output_lut = 0;
      ok = pixman_region32_not_empty(&pass->updated_region) && render_pass_apply_output_transform(pass);
      pass->output_buffer = output;
      pass->output_lut = lut;
    }
  } else {
    texture = fx_texture_from_buffer(&renderer->wlr_renderer, pass->buffer->buffer);
    ok = texture != NULL;
  }
  // A buffer pass of its own attaches the fence another process waits on before it reads `destination`.
  struct wlr_render_pass* copy =
      ok ? wlr_renderer_begin_buffer_pass(&renderer->wlr_renderer, destination, NULL) : NULL;
  if (copy != NULL && texture != NULL) {
    fx_get_render_pass(copy)->sdr_tf = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
    wlr_render_pass_add_texture(
        copy,
        &(struct wlr_render_texture_options){
            .texture = texture,
            .dst_box = {.width = destination->width, .height = destination->height},
            .filter_mode = WLR_SCALE_FILTER_NEAREST,
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
            .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_SRGB,
        }
    );
  }
  ok = copy != NULL && wlr_render_pass_submit(copy);
  if (texture != NULL) {
    wlr_texture_destroy(texture);
  }
  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
  return ok;
}

bool fx_render_pass_keep_capture_copy(struct wlr_render_pass* pass) {
  return fx_render_pass_save_effect_capture(fx_get_render_pass(pass));
}

void fx_renderer_fail_target_copies_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_target_copies_for_test = fail;
}

void fx_renderer_fail_new_buffers_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_new_buffers_for_test = fail;
}

void fx_renderer_fail_animation_capture_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_animation_capture_for_test = fail;
}

void fx_renderer_fail_effect_capture_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_effect_capture_for_test = fail;
}

uint64_t fx_output_optimized_blur_pixels_for_test(struct wlr_output* output) {
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(output);
  return fbos != NULL ? fbos->optimized_blur_pixels : 0;
}

void fx_renderer_split_blur_composite_for_test(struct wlr_renderer* renderer, bool split) {
  fx_get_renderer(renderer)->split_blur_composite_for_test = split;
}

void fx_renderer_whole_corner_textures_for_test(struct wlr_renderer* renderer, bool whole) {
  fx_get_renderer(renderer)->whole_corner_textures_for_test = whole;
}

#ifndef GL_PURGED_CONTEXT_RESET_NV
#define GL_PURGED_CONTEXT_RESET_NV 0x92BB
#endif

static const char* reset_status_str(GLenum status) {
  switch (status) {
  case GL_GUILTY_CONTEXT_RESET_KHR:
    return "guilty";
  case GL_INNOCENT_CONTEXT_RESET_KHR:
    return "innocent";
  case GL_UNKNOWN_CONTEXT_RESET_KHR:
    return "unknown";
  case GL_PURGED_CONTEXT_RESET_NV:
    return "video memory purged";
  default:
    return "<invalid>";
  }
}

// With the renderer's context current. NVIDIA reports a purge once.
static bool context_lost(struct fx_renderer* renderer) {
  const GLenum status = renderer->procs.glGetGraphicsResetStatusKHR();
  if (status == GL_NO_ERROR) {
    return false;
  }
  wlr_log(WLR_ERROR, "GPU reset (%s)", reset_status_str(status));
  return true;
}

bool fx_renderer_context_lost(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  struct wlr_egl_context previous;
  if (renderer->procs.glGetGraphicsResetStatusKHR == NULL
      || !fx_renderer_context_home(wlr_renderer)
      || !wlr_egl_make_current(renderer->egl, &previous)) {
    return false;
  }
  const bool lost = context_lost(renderer);
  wlr_egl_restore_context(&previous);
  return lost;
}

struct fx_gles_render_pass* fx_begin_buffer_pass(
    struct fx_framebuffer* buffer, struct wlr_egl_context* prev_ctx, struct fx_render_timer* timer,
    struct wlr_drm_syncobj_timeline* signal_timeline, uint64_t signal_point,
    struct wlr_color_transform* color_transform, struct fx_offscreen_buffers* output_buffers,
    enum wlr_color_transfer_function pq_sdr_transfer
) {
  struct fx_renderer* renderer = buffer->renderer;
  struct wlr_buffer* wlr_buffer = buffer->buffer;
  bool has_color_transform = color_transform != NULL;
  buffer->capture_sdr = false;
  buffer->sdr_capture_valid = false;
  buffer->effect_capture_valid = false;
  buffer->output_buffers = output_buffers;
  buffer->output_generation = 0;

  if (renderer->procs.glGetGraphicsResetStatusKHR) {
    if (context_lost(renderer)) {
      wl_signal_emit_mutable(&renderer->wlr_renderer.events.lost, NULL);
      return NULL;
    }
  }

  struct fx_gles_render_pass* pass = calloc(1, sizeof(*pass));
  if (pass == NULL) {
    return NULL;
  }

  struct fx_framebuffer* target = buffer;
  // The transform takes encoded color: the content blends in the output's own format and encoding, as without one.
  bool encoded = false;
  enum wlr_color_transfer_function sdr_tf = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
  struct output_transform_state state = {
      .tf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR,
  };
  struct fx_output_lut *output_lut = NULL, *output_lut_3d = NULL;
  wlr_matrix_identity(state.matrix);
  if (has_color_transform) {
    const bool supported = output_transform_collect(&state, color_transform);
    if (supported && state.lut != NULL) {
      output_lut = get_or_create_output_lut(renderer, &state.lut->base);
    }
    if (supported && state.lut_3d != NULL) {
      output_lut_3d = get_or_create_output_lut(renderer, &state.lut_3d->base);
    }
    if (!supported || (state.lut != NULL && output_lut == NULL) || (state.lut_3d != NULL && output_lut_3d == NULL)) {
      log_unsupported_output_transform();
      if (state.lut_3d == NULL) {
        free(pass);
        return NULL;
      }
      // A display profile only corrects color: without it the display still shows the desktop, and a refused pass
      // would leave it without frames.
      has_color_transform = false;
      color_transform = NULL;
      if (output_buffers != NULL) {
        output_buffers->blend_valid = false;
        output_buffers->sdr_capture_generation = 0;
        output_buffers = NULL;
      }
    }
  }
  if (has_color_transform) {
    encoded = state.lut_3d != NULL;
    const uint32_t blend_format = encoded ? buffer->drm_format : DRM_FORMAT_ABGR16161616F;
    if (state.tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) {
      sdr_tf = pq_sdr_transfer;
    } else if (state.tf == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22) {
      sdr_tf = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
    }
    struct wlr_allocator* allocator = output_buffers != NULL ? output_buffers->allocator : renderer->allocator;
    if (allocator == NULL) {
      wlr_log(WLR_ERROR, "No allocator available for the blend buffer");
      free(pass);
      return NULL;
    }

    struct fx_framebuffer** blend_buffer =
        output_buffers != NULL ? &output_buffers->blend_buffer : &buffer->blend_buffer;
    const bool needs_full_damage = output_buffers != NULL
        && (*blend_buffer == NULL
            || (*blend_buffer)->buffer == NULL
            || (*blend_buffer)->buffer->width != wlr_buffer->width
            || (*blend_buffer)->buffer->height != wlr_buffer->height
            || (*blend_buffer)->drm_format != blend_format
            || !output_buffers->blend_valid
            || output_buffers->blend_sdr_tf != sdr_tf);
    bool failed = false;
    fx_framebuffer_get_or_create_custom(
        renderer, allocator, wlr_buffer->width, wlr_buffer->height, blend_format, blend_buffer, &failed
    );
    if (failed || *blend_buffer == NULL) {
      if (output_buffers != NULL) {
        output_buffers->blend_valid = false;
      }
      free(pass);
      return NULL;
    }
    if (output_buffers != NULL) {
      if (needs_full_damage) {
        output_buffers->blend_valid = false;
        output_buffers->sdr_capture_generation = 0;
      }
      output_buffers->blend_sdr_tf = sdr_tf;
      pass->needs_full_damage = needs_full_damage;
    } else {
      (*blend_buffer)->blend_parent = buffer;
    }
    target = *blend_buffer;
    if (!encoded) {
      frame_stats.fp16_passes++;
    }
    memcpy(pass->output_matrix, state.matrix, sizeof(pass->output_matrix));
    pass->output_tf = state.tf;
    if (output_lut != NULL) {
      pass->output_lut = output_lut->texture;
      pass->output_lut_dim = output_lut->dim;
    }
    if (output_lut_3d != NULL) {
      pass->output_lut_3d = output_lut_3d->texture;
      pass->output_lut_3d_dim = output_lut_3d->dim;
    }
  }

  GLint fbo = fx_framebuffer_get_fbo(target);
  if (!fbo) {
    free(pass);
    return NULL;
  }

  wlr_render_pass_init(&pass->base, &render_pass_impl);
  wlr_buffer_lock(wlr_buffer);
  pass->buffer = target;
  pass->output_buffer = buffer;
  pass->timer = timer;
  pass->prev_ctx = *prev_ctx;
  pass->has_color_transform = has_color_transform && !encoded;
  pass->sdr_tf = sdr_tf;
  buffer->sdr_capture_tf = sdr_tf;
  buffer->blend_tf = encoded ? sdr_tf : WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
  pass->color_transform = has_color_transform ? wlr_color_transform_ref(color_transform) : NULL;
  pass->output_buffers = output_buffers;
  if (signal_timeline != NULL) {
    pass->signal_timeline = wlr_drm_syncobj_timeline_ref(signal_timeline);
    pass->signal_point = signal_point;
  }

  pass->fx_offscreen_buffers = NULL;
  pixman_region32_init(&pass->blur_padding_region);
  pixman_region32_init(&pass->updated_region);
  pass->has_blur = false;
  wl_list_init(&pass->animation_history_updates);

  matrix_projection(pass->projection_matrix, wlr_buffer->width, wlr_buffer->height, WL_OUTPUT_TRANSFORM_FLIPPED_180);

  push_fx_debug(renderer);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);

  glViewport(0, 0, wlr_buffer->width, wlr_buffer->height);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_SCISSOR_TEST);

  pop_fx_debug(renderer);
  return pass;
}
