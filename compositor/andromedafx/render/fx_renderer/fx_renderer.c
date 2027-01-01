/*
        The original wlr_renderer was heavily referenced in making this project
        https://gitlab.freedesktop.org/wlroots/wlroots/-/tree/master/render/gles2
*/

#include "render/fx_renderer/backdrop_probe.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/fx_render_thread.h"

#include "render/egl.h"
#include "render/fx_renderer/program_warmup.h"
#include "render/fx_renderer/shaders.h"
#include "render/fx_renderer/util.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "andromedafx/render/fx_renderer/fx_offscreen_buffers.h"
#include "andromedafx/render/fx_renderer/fx_renderer.h"
#include "andromedafx/render/pass.h"
#include "util/time.h"

#include <GLES2/gl2.h>
#include <assert.h>
#include <drm_fourcc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <andromedafx/render/effect.h>
#include <unistd.h>
#include <wlr/backend.h>
#include <wlr/render/allocator.h>
#include <wlr/render/egl.h>
#include <wlr/render/interface.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <xf86drm.h>

static const struct wlr_renderer_impl renderer_impl;
static const struct wlr_render_timer_impl render_timer_impl;

bool wlr_renderer_is_fx(struct wlr_renderer* wlr_renderer) { return wlr_renderer->impl == &renderer_impl; }

struct fx_renderer* fx_get_renderer(struct wlr_renderer* wlr_renderer) {
  assert(wlr_renderer_is_fx(wlr_renderer));
  struct fx_renderer* renderer = wl_container_of(wlr_renderer, renderer, wlr_renderer);
  return renderer;
}

void fx_renderer_set_allocator(struct wlr_renderer* wlr_renderer, struct wlr_allocator* allocator) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  renderer->allocator = allocator;
}

bool wlr_render_timer_is_fx(struct wlr_render_timer* timer) { return timer->impl == &render_timer_impl; }

struct fx_render_timer* fx_get_render_timer(struct wlr_render_timer* wlr_timer) {
  assert(wlr_render_timer_is_fx(wlr_timer));
  struct fx_render_timer* timer = wl_container_of(wlr_timer, timer, base);
  return timer;
}

static const struct wlr_drm_format_set*
fx_get_texture_formats(struct wlr_renderer* wlr_renderer, uint32_t buffer_caps) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (buffer_caps & WLR_BUFFER_CAP_DMABUF) {
    return wlr_egl_get_dmabuf_texture_formats(renderer->egl);
  } else if (buffer_caps & WLR_BUFFER_CAP_DATA_PTR) {
    return &renderer->shm_texture_formats;
  } else {
    return NULL;
  }
}

static const struct wlr_drm_format_set* fx_get_render_formats(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  return wlr_egl_get_dmabuf_render_formats(renderer->egl);
}

static int fx_get_drm_fd(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);

  if (renderer->drm_fd < 0) {
    renderer->drm_fd = wlr_egl_dup_drm_fd(renderer->egl);
  }

  return renderer->drm_fd;
}

static bool drm_driver_is(int fd, const char* name) {
  drmVersion* version = fd >= 0 ? drmGetVersion(fd) : NULL;
  const bool same = version != NULL && strcmp(version->name, name) == 0;
  drmFreeVersion(version);
  return same;
}

static inline void free_shaders(struct fx_renderer* renderer) {
  push_fx_debug(renderer);
  glDeleteProgram(renderer->shaders.quad.program);
  glDeleteProgram(renderer->shaders.quad_clip.program);
  glDeleteProgram(renderer->shaders.quad_round.program);
  glDeleteProgram(renderer->shaders.border.program);
  glDeleteProgram(renderer->shaders.quad_grad.program);
  glDeleteProgram(renderer->shaders.quad_grad_round.program);
  glDeleteProgram(renderer->shaders.tex_rgba.program);
  glDeleteProgram(renderer->shaders.tex_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_ext.program);
  glDeleteProgram(renderer->shaders.tex_rgba_curve.program);
  glDeleteProgram(renderer->shaders.tex_rgbx_curve.program);
  glDeleteProgram(renderer->shaders.tex_ext_curve.program);
  glDeleteProgram(renderer->shaders.tex_effects_rgba.program);
  glDeleteProgram(renderer->shaders.tex_effects_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_effects_ext.program);
  glDeleteProgram(renderer->shaders.tex_clamp_rgba.program);
  glDeleteProgram(renderer->shaders.tex_clamp_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_clamp_ext.program);
  glDeleteProgram(renderer->shaders.tex_clamp_effects_rgba.program);
  glDeleteProgram(renderer->shaders.tex_clamp_effects_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_clamp_effects_ext.program);
  glDeleteProgram(renderer->shaders.tex_persp_rgba.program);
  glDeleteProgram(renderer->shaders.tex_persp_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_persp_ext.program);
  glDeleteProgram(renderer->shaders.tex_persp_body_rgbx.program);
  glDeleteProgram(renderer->shaders.output.program);
  glDeleteProgram(renderer->shaders.box_shadow.program);
  glDeleteProgram(renderer->shaders.box_shadow_baked.program);
  glDeleteProgram(renderer->shaders.box_shadow_persp.program);
  glDeleteProgram(renderer->shaders.blur1.program);
  glDeleteProgram(renderer->shaders.blur2.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects.base.program);
  glDeleteProgram(renderer->shaders.blur2_composite.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_composite_corners.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_composite.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_composite_corners.blur.base.program);
  glDeleteProgram(renderer->shaders.tex_effects_flares_rgba.program);
  glDeleteProgram(renderer->shaders.tex_effects_flares_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_content_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_content_effects_rgbx.program);
  glDeleteProgram(renderer->shaders.blur2_composite_flares.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_composite_flares.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_glass_composite.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_glass_composite_flares.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_glass_composite.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_glass_composite_flares.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_glass_composite_interior.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_glass_composite_interior.blur.base.program);
  for (int part = GLASS_INTERIOR; part < GLASS_PARTS; ++part) {
    glDeleteProgram(renderer->shaders.glass[part].program);
  }
  for (int i = 0; i < 12; ++i) {
    glDeleteProgram(renderer->shaders.window_glass[i / 4][i / 2 % 2][i % 2].program);
  }
  glDeleteProgram(renderer->effect_light_program);
  pop_fx_debug(renderer);
}

static void fx_renderer_destroy(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  program_warmup_destroy(renderer->warmup);
  renderer->warmup = NULL;
  fx_render_thread_destroy(renderer->render_thread);
  renderer->render_thread = NULL;
  if (renderer->color_curve_idle != NULL) {
    wl_event_source_remove(renderer->color_curve_idle);
  }
  fx_renderer_collect_gl_garbage(renderer);
  fx_effect_shader_unref(renderer->animation_shadow_horizontal);
  fx_effect_shader_unref(renderer->animation_shadow_vertical);

  TRACY_GPU_CONTEXT_DESTROY(renderer->tracy_data);

  wlr_egl_make_current(renderer->egl, NULL);

  struct fx_texture *tex, *tex_tmp;
  wl_list_for_each_safe(tex, tex_tmp, &renderer->textures, link) { fx_texture_destroy(tex); }
  fx_renderer_drain_shm_pool(renderer);

  fx_backdrop_probes_release(renderer);

  struct fx_output_lut *lut, *lut_tmp;
  wl_list_for_each_safe(lut, lut_tmp, &renderer->output_luts, link) { fx_output_lut_destroy(lut); }

  struct fx_offscreen_buffers *fbos, *fbos_tmp;
  wl_list_for_each_safe(fbos, fbos_tmp, &renderer->offscreen_buffers, link) { fx_offscreen_buffers_destroy(fbos); }

  while (!wl_list_empty(&renderer->buffers)) {
    struct fx_framebuffer* buffer = wl_container_of(renderer->buffers.next, buffer, link);
    if (buffer->owned) {
      wlr_buffer_drop(buffer->buffer);
    } else {
      fx_framebuffer_destroy(buffer);
    }
  }

  free_shaders(renderer);

  if (renderer->exts.KHR_debug) {
    glDisable(GL_DEBUG_OUTPUT_KHR);
    renderer->procs.glDebugMessageCallbackKHR(NULL, NULL);
  }

  wlr_egl_unset_current(renderer->egl);
  wlr_egl_destroy(renderer->egl);

  wlr_drm_format_set_finish(&renderer->shm_texture_formats);

  if (renderer->drm_fd >= 0) {
    close(renderer->drm_fd);
  }

  for (size_t i = 0; i < renderer->program_waits_len; ++i) {
    pixman_region32_fini(&renderer->program_waits[i].damage);
  }
  free(renderer->program_waits);
  free(renderer->gl_garbage);
  free(renderer);
}

static struct wlr_render_pass* begin_buffer_pass_with_output(
    struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer, const struct wlr_buffer_pass_options* options,
    struct fx_offscreen_buffers* output_buffers, enum wlr_color_transfer_function pq_sdr_transfer
) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  struct wlr_egl_context prev_ctx = {0};
  if (!fx_renderer_take_context(renderer) || !wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    return NULL;
  }

  TRACY_BOTH_ZONES_START(renderer);

  struct fx_render_timer* timer = NULL;
  if (options->timer) {
    timer = fx_get_render_timer(options->timer);
    clock_gettime(CLOCK_MONOTONIC, &timer->cpu_start);
    renderer->procs.glQueryCounterEXT(timer->begin_id, GL_TIMESTAMP_EXT);
  }

  struct fx_framebuffer* buffer = fx_framebuffer_get_or_create(renderer, wlr_buffer);
  if (!buffer) {
    wlr_egl_restore_context(&prev_ctx);
    TRACY_BOTH_ZONES_END_FAIL;
    return NULL;
  }

  struct fx_gles_render_pass* pass = fx_begin_buffer_pass(
      buffer, &prev_ctx, timer, options->signal_timeline, options->signal_point, options->color_transform,
      output_buffers, pq_sdr_transfer
  );
  if (!pass) {
    wlr_egl_restore_context(&prev_ctx);
    TRACY_BOTH_ZONES_END_FAIL;
    return NULL;
  }

  TRACY_BOTH_ZONES_END;
  // Opened after this function's zone ends: GPU zones must nest, and this one
  // stays open until render_pass_submit.
  TRACY_FN(
      tracy_gpu_zone_begin(renderer->tracy_data, &pass->frame_gpu_zone, __LINE__, __FILE__, __func__, "fx_render_pass");
  )

  return &pass->base;
}

static struct wlr_render_pass* begin_buffer_pass(
    struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer, const struct wlr_buffer_pass_options* options
) {
  struct wlr_render_pass* pass =
      begin_buffer_pass_with_output(wlr_renderer, wlr_buffer, options, NULL, WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
  // Outputs use fx_renderer_begin_output_buffer_pass. Other callers here render into buffers a client reads
  // (capture destinations); fx_framebuffer_copy clears the flag for its internal targets.
  if (pass != NULL && options->signal_timeline == NULL) {
    fx_get_render_pass(pass)->implicit_sync_target = true;
  }
  return pass;
}

struct wlr_render_pass* fx_renderer_begin_output_buffer_pass(
    struct wlr_output* output, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* options
) {
  if (output == NULL || buffer == NULL || output->renderer == NULL || !wlr_renderer_is_fx(output->renderer)) {
    return NULL;
  }

  const struct wlr_buffer_pass_options default_options = {0};
  if (options == NULL) {
    options = &default_options;
  }

  struct fx_offscreen_buffers* output_buffers = NULL;
  if (options->color_transform != NULL) {
    output_buffers = fx_offscreen_buffers_try_get(output);
    if (output_buffers != NULL) {
      output_buffers->allocator = output->allocator;
    }
  } else {
    // Direct rendering bypasses the linear blend target. Its previous
    // contents cannot seed a later incremental transformed pass.
    fx_offscreen_buffers_invalidate_blend(output);
  }

  return begin_buffer_pass_with_output(
      output->renderer, buffer, options, output_buffers, fx_output_get_sdr_transfer_function(output)
  );
}

GLuint fx_renderer_get_buffer_fbo(struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  GLuint fbo = 0;

  struct wlr_egl_context prev_ctx = {0};
  if (!wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    return 0;
  }

  struct fx_framebuffer* buffer = fx_framebuffer_get_or_create(renderer, wlr_buffer);
  if (buffer) {
    fbo = fx_framebuffer_get_fbo(buffer);
  }

  wlr_egl_restore_context(&prev_ctx);
  return fbo;
}

bool fx_renderer_read_display_pixel_for_test(
    struct wlr_renderer* wlr_renderer, struct wlr_buffer* buffer, int x, int y, uint8_t rgb[3]
) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  const GLuint fbo = fx_renderer_get_buffer_fbo(wlr_renderer, buffer);
  struct wlr_egl_context previous;
  if (fbo == 0 || !wlr_egl_make_current(renderer->egl, &previous)) {
    return false;
  }
  uint8_t rgba[4] = {0};
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  // A pass projects with FLIPPED_180, so GL row y is buffer row y.
  glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  const bool ok = glGetError() == GL_NO_ERROR;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  wlr_egl_restore_context(&previous);
  memcpy(rgb, rgba, 3);
  return ok;
}

static struct wlr_render_timer* fx_render_timer_create(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (!renderer->exts.EXT_disjoint_timer_query) {
    wlr_log(WLR_ERROR, "can't create timer, EXT_disjoint_timer_query not available");
    return NULL;
  }

  struct wlr_egl_context prev_ctx;
  if (!fx_renderer_context_home(wlr_renderer) || !wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    return NULL;
  }
  struct fx_render_timer* timer = calloc(1, sizeof(*timer));
  if (!timer) {
    wlr_egl_restore_context(&prev_ctx);
    return NULL;
  }
  timer->base.impl = &render_timer_impl;
  timer->renderer = renderer;

  renderer->procs.glGenQueriesEXT(1, &timer->id);
  renderer->procs.glGenQueriesEXT(1, &timer->begin_id);
  wlr_egl_restore_context(&prev_ctx);

  return &timer->base;
}

static int fx_get_render_time(struct wlr_render_timer* wlr_timer) {
  struct fx_render_timer* timer = fx_get_render_timer(wlr_timer);
  struct fx_renderer* renderer = timer->renderer;

  struct wlr_egl_context prev_ctx;
  if (!fx_renderer_context_home(&renderer->wlr_renderer) || !wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    return -1;
  }

  GLint64 disjoint;
  renderer->procs.glGetInteger64vEXT(GL_GPU_DISJOINT_EXT, &disjoint);
  if (disjoint) {
    wlr_log(WLR_ERROR, "a disjoint operation occurred and the render timer is invalid");
    wlr_egl_restore_context(&prev_ctx);
    return -1;
  }

  GLint available;
  renderer->procs.glGetQueryObjectivEXT(timer->id, GL_QUERY_RESULT_AVAILABLE_EXT, &available);
  if (!available) {
    wlr_log(WLR_ERROR, "timer was read too early, gpu isn't done!");
    wlr_egl_restore_context(&prev_ctx);
    return -1;
  }

  GLuint64 gl_render_end;
  renderer->procs.glGetQueryObjectui64vEXT(timer->id, GL_QUERY_RESULT_EXT, &gl_render_end);
  GLuint64 gl_render_begin;
  renderer->procs.glGetQueryObjectui64vEXT(timer->begin_id, GL_QUERY_RESULT_EXT, &gl_render_begin);
  timer->gpu_exec_ns = (int64_t)(gl_render_end - gl_render_begin);

  int64_t cpu_nsec_total = timespec_to_nsec(&timer->cpu_end) - timespec_to_nsec(&timer->cpu_start);

  wlr_egl_restore_context(&prev_ctx);
  return gl_render_end - timer->gl_cpu_end + cpu_nsec_total;
}

bool fx_render_timer_split(struct wlr_render_timer* wlr_timer, int64_t* cpu_ns, int64_t* gpu_exec_ns) {
  if (wlr_timer == NULL || !wlr_render_timer_is_fx(wlr_timer)) {
    return false;
  }
  struct fx_render_timer* timer = fx_get_render_timer(wlr_timer);
  *cpu_ns = timespec_to_nsec(&timer->cpu_end) - timespec_to_nsec(&timer->cpu_start);
  *gpu_exec_ns = timer->gpu_exec_ns;
  return true;
}

static void fx_render_timer_destroy(struct wlr_render_timer* wlr_timer) {
  struct fx_render_timer* timer = wl_container_of(wlr_timer, timer, base);
  fx_renderer_delete_gl(timer->renderer, FX_GL_QUERY, timer->id);
  fx_renderer_delete_gl(timer->renderer, FX_GL_QUERY, timer->begin_id);
  free(timer);
}

static const struct wlr_renderer_impl renderer_impl = {
    .destroy = fx_renderer_destroy,
    .get_texture_formats = fx_get_texture_formats,
    .get_render_formats = fx_get_render_formats,
    .get_drm_fd = fx_get_drm_fd,
    .texture_from_buffer = fx_texture_from_buffer,
    .begin_buffer_pass = begin_buffer_pass,
    .render_timer_create = fx_render_timer_create,
    .defer_submits = fx_renderer_defer_submits,
    .kick = fx_renderer_kick,
    .cancel_kick = fx_renderer_cancel_kick,
    .buffer_read_format = fx_buffer_read_format,
};

static const struct wlr_render_timer_impl render_timer_impl = {
    .get_duration_ns = fx_get_render_time,
    .destroy = fx_render_timer_destroy,
};

void push_fx_debug_(struct fx_renderer* renderer, const char* file, const char* func) {
  if (!renderer->gl_debug || !renderer->procs.glPushDebugGroupKHR) {
    return;
  }

  int len = snprintf(NULL, 0, "%s:%s", file, func) + 1;
  char str[len];
  snprintf(str, len, "%s:%s", file, func);
  renderer->procs.glPushDebugGroupKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, 1, -1, str);
}

void pop_fx_debug(struct fx_renderer* renderer) {
  if (renderer->gl_debug && renderer->procs.glPopDebugGroupKHR) {
    renderer->procs.glPopDebugGroupKHR();
  }
}

static enum wlr_log_importance fx_log_importance_to_wlr(GLenum type) {
  switch (type) {
  case GL_DEBUG_TYPE_ERROR_KHR:
    return WLR_ERROR;
  case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR_KHR:
    return WLR_ERROR;
  case GL_DEBUG_TYPE_PORTABILITY_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_PERFORMANCE_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_OTHER_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_MARKER_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_PUSH_GROUP_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_POP_GROUP_KHR:
    return WLR_DEBUG;
  default:
    return WLR_DEBUG;
  }
}

static void
fx_log(GLenum src, GLenum type, GLuint id, GLenum severity, GLsizei len, const GLchar* msg, const void* user) {
  _wlr_log(fx_log_importance_to_wlr(type), "[GLES2] %s", msg);
}

static struct wlr_renderer* renderer_autocreate(struct wlr_backend* backend, int drm_fd, bool gbm_only) {
  bool own_drm_fd = false;
  if (!open_preferred_drm_fd(backend, &drm_fd, &own_drm_fd)) {
    wlr_log(WLR_ERROR, "Cannot create GLES2 renderer: no DRM FD available");
    return NULL;
  }

  struct wlr_egl* egl = gbm_only ? wlr_egl_create_with_drm_fd_gbm(drm_fd) : wlr_egl_create_with_drm_fd(drm_fd);
  if (own_drm_fd && drm_fd >= 0) {
    close(drm_fd);
  }
  if (egl == NULL) {
    wlr_log(WLR_ERROR, "Could not initialize EGL");
    return NULL;
  }

  struct wlr_renderer* renderer = fx_renderer_create_egl(egl);
  if (!renderer) {
    wlr_log(WLR_ERROR, "Failed to create the FX renderer");
    wlr_egl_destroy(egl);
    return NULL;
  }

  return renderer;
}

struct wlr_renderer* fx_renderer_create_with_drm_fd(int drm_fd) {
  assert(drm_fd >= 0);

  return renderer_autocreate(NULL, drm_fd, false);
}

struct wlr_renderer* fx_renderer_create_with_drm_fd_gbm(int drm_fd) {
  assert(drm_fd >= 0);

  return renderer_autocreate(NULL, drm_fd, true);
}

struct wlr_renderer* fx_renderer_create(struct wlr_backend* backend) { return renderer_autocreate(backend, -1, false); }

void fx_renderer_set_event_loop(struct wlr_renderer* wlr_renderer, struct wl_event_loop* loop) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->color_curve_idle != NULL && loop != renderer->loop) {
    wl_event_source_remove(renderer->color_curve_idle);
    renderer->color_curve_idle = NULL;
  }
  renderer->loop = loop;
  program_warmup_set_loop(renderer->warmup, loop);
}

bool fx_renderer_start_render_thread(struct wlr_renderer* wlr_renderer, struct wl_event_loop* loop) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  fx_renderer_set_event_loop(wlr_renderer, loop);
  if (renderer->render_thread == NULL) {
    renderer->render_thread = fx_render_thread_create(renderer, loop);
  }
  return renderer->render_thread != NULL;
}

void fx_renderer_kick(struct wlr_renderer* wlr_renderer, void (*done)(void* data, bool ok), void* data) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->render_thread == NULL) {
    done(data, true);
    return;
  }
  fx_render_thread_kick(renderer->render_thread, done, data);
}

bool fx_renderer_take_context(struct fx_renderer* renderer) {
  return renderer->render_thread == NULL || renderer->defer_submits || fx_render_thread_sync(renderer->render_thread);
}

void fx_renderer_defer_submits(struct wlr_renderer* wlr_renderer, bool defer) {
  fx_get_renderer(wlr_renderer)->defer_submits = defer;
}

bool fx_renderer_work_pending(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  return renderer->render_thread != NULL && fx_render_thread_work_pending(renderer->render_thread);
}

bool fx_renderer_redraw_pending(struct wlr_renderer* wlr_renderer, const struct wlr_output* output) {
  const struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  for (size_t i = 0; i < renderer->program_waits_len; ++i) {
    const struct fx_offscreen_buffers* fbos = renderer->program_waits[i].fbos;
    if (fbos != NULL && fbos->screen == output && fbos->program_ready_cb != NULL) {
      return true;
    }
  }
  return false;
}

void fx_renderer_expect_frames(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->render_thread != NULL) {
    fx_render_thread_expect_frames(renderer->render_thread);
  }
}

void fx_renderer_cancel_kick(struct wlr_renderer* wlr_renderer, void (*done)(void* data, bool ok), void* data) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->render_thread != NULL) {
    fx_render_thread_cancel(renderer->render_thread, done, data);
  }
}

static void delete_gl_now(struct fx_renderer* renderer, const struct fx_gl_garbage* item) {
  switch (item->kind) {
  case FX_GL_TEXTURE:
    glDeleteTextures(1, &item->name);
    break;
  case FX_GL_FRAMEBUFFER:
    glDeleteFramebuffers(1, &item->name);
    break;
  case FX_GL_RENDERBUFFER:
    glDeleteRenderbuffers(1, &item->name);
    break;
  case FX_GL_BUFFER:
    glDeleteBuffers(1, &item->name);
    break;
  case FX_GL_PROGRAM:
    glDeleteProgram(item->name);
    break;
  case FX_GL_QUERY:
    renderer->procs.glDeleteQueriesEXT(1, &item->name);
    break;
  case FX_GL_EGL_IMAGE:
    wlr_egl_destroy_image(renderer->egl, item->image);
    break;
  }
}

static void delete_gl(struct fx_renderer* renderer, struct fx_gl_garbage item) {
  if (fx_renderer_context_home(&renderer->wlr_renderer)) {
    struct wlr_egl_context previous;
    if (wlr_egl_make_current(renderer->egl, &previous)) {
      delete_gl_now(renderer, &item);
      wlr_egl_restore_context(&previous);
    }
    return;
  }
  if (renderer->gl_garbage_len == renderer->gl_garbage_cap) {
    const size_t cap = renderer->gl_garbage_cap == 0 ? 32 : renderer->gl_garbage_cap * 2;
    struct fx_gl_garbage* items = realloc(renderer->gl_garbage, cap * sizeof(*items));
    if (items == NULL) {
      wlr_log(WLR_ERROR, "out of memory: leaking a GL object released while the render thread holds the context");
      return;
    }
    renderer->gl_garbage = items;
    renderer->gl_garbage_cap = cap;
  }
  renderer->gl_garbage[renderer->gl_garbage_len++] = item;
}

void fx_renderer_delete_gl(struct fx_renderer* renderer, enum fx_gl_object kind, GLuint name) {
  if (name != 0) {
    delete_gl(renderer, (struct fx_gl_garbage){.kind = kind, .name = name});
  }
}

void fx_renderer_delete_egl_image(struct fx_renderer* renderer, EGLImageKHR image) {
  if (image != EGL_NO_IMAGE_KHR) {
    delete_gl(renderer, (struct fx_gl_garbage){.kind = FX_GL_EGL_IMAGE, .image = image});
  }
}

void fx_renderer_collect_gl_garbage(struct fx_renderer* renderer) {
  if (renderer->gl_garbage_len == 0) {
    return;
  }
  struct wlr_egl_context previous;
  if (!wlr_egl_make_current(renderer->egl, &previous)) {
    return;
  }
  for (size_t i = 0; i < renderer->gl_garbage_len; i++) {
    delete_gl_now(renderer, &renderer->gl_garbage[i]);
  }
  renderer->gl_garbage_len = 0;
  wlr_egl_restore_context(&previous);
}

int64_t fx_renderer_busy_since_ns(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  return renderer->render_thread == NULL ? 0 : fx_render_thread_busy_since_ns(renderer->render_thread);
}

bool fx_renderer_context_home(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  return renderer->render_thread == NULL || fx_render_thread_location(renderer->render_thread) == FX_CONTEXT_HOME;
}

bool fx_renderer_inject_submit_stall(struct wlr_renderer* wlr_renderer, int ms) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->render_thread == NULL) {
    return false;
  }
  fx_render_thread_inject_stall(renderer->render_thread, ms);
  return true;
}

static bool link_shaders(struct fx_renderer* renderer) {
  // quad fragment shader
  if (!link_quad_program(&renderer->shaders.quad, false)) {
    wlr_log(WLR_ERROR, "Could not link quad shader");
    goto error;
  }

  // quad clip fragment shader
  if (!link_quad_program(&renderer->shaders.quad_clip, true)) {
    wlr_log(WLR_ERROR, "Could not link quad clip shader");
    goto error;
  }

  if (!link_quad_round_program(&renderer->shaders.quad_round)) {
    wlr_log(WLR_ERROR, "Could not link quad round shader");
    goto error;
  }

  if (!link_border_program(&renderer->shaders.border)) {
    wlr_log(WLR_ERROR, "Could not link border shader");
    goto error;
  }

  // Basic fragment shaders
  renderer->shaders.tex_rgba.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBA, false, false, false};
  if (!ensure_tex_program(&renderer->shaders.tex_rgba)) {
    goto error;
  }
  renderer->shaders.tex_rgbx.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBX, false, false, false};
  renderer->shaders.tex_ext.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_EXTERNAL, false, false, false};
  renderer->shaders.tex_rgba_curve.variant = (struct tex_shader_variant){.source = SHADER_SOURCE_TEXTURE_RGBA, .curve = true};
  renderer->shaders.tex_rgbx_curve.variant = (struct tex_shader_variant){.source = SHADER_SOURCE_TEXTURE_RGBX, .curve = true};
  renderer->shaders.tex_ext_curve.variant = (struct tex_shader_variant){.source = SHADER_SOURCE_TEXTURE_EXTERNAL, .curve = true};

  // Effects fragment shaders
  renderer->shaders.tex_effects_rgba.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBA, true, false, false};
  renderer->shaders.tex_effects_rgbx.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBX, true, false, false};
  renderer->shaders.tex_effects_ext.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_EXTERNAL, true, false, false};

  // Sample-clamp fragment shaders for fractionally cropped surfaces
  renderer->shaders.tex_clamp_rgba.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBA, false, true, false};
  renderer->shaders.tex_clamp_rgbx.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBX, false, true, false};
  renderer->shaders.tex_clamp_ext.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_EXTERNAL, false, true, false};
  renderer->shaders.tex_clamp_effects_rgba.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBA, true, true, false};
  renderer->shaders.tex_clamp_effects_rgbx.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBX, true, true, false};
  renderer->shaders.tex_clamp_effects_ext.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_EXTERNAL, true, true, false};
  renderer->shaders.tex_persp_rgba.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBA, false, true, false, FX_TEX_PERSPECTIVE_CARD};
  renderer->shaders.tex_persp_rgbx.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBX, false, true, false, FX_TEX_PERSPECTIVE_CARD};
  renderer->shaders.tex_persp_ext.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_EXTERNAL, false, true, false, FX_TEX_PERSPECTIVE_CARD};
  renderer->shaders.tex_persp_body_rgbx.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBX, false, true, false, FX_TEX_PERSPECTIVE_BODY};
  // box shadow shader
  if (!link_box_shadow_program(&renderer->shaders.box_shadow, false)
      || !link_box_shadow_program(&renderer->shaders.box_shadow_baked, true)) {
    wlr_log(WLR_ERROR, "Could not link box shadow shader");
    goto error;
  }

  // Blur shaders
  if (!link_blur1_program(&renderer->shaders.blur1)) {
    wlr_log(WLR_ERROR, "Could not link blur1 shader");
    goto error;
  }
  if (!link_blur2_program(&renderer->shaders.blur2)) {
    wlr_log(WLR_ERROR, "Could not link blur2 shader");
    goto error;
  }
  if (!link_blur2_with_effects_program(&renderer->shaders.blur2_with_effects)) {
    wlr_log(WLR_ERROR, "Could not link blur2_with_effects shader");
    goto error;
  }
  renderer->shaders.blur2_composite.variant = (struct blur2_composite_variant){false, false, false, false};
  renderer->shaders.blur2_composite_corners.variant = (struct blur2_composite_variant){false, true, false, false};
  renderer->shaders.blur2_with_effects_composite.variant = (struct blur2_composite_variant){true, false, false, false};
  renderer->shaders.blur2_with_effects_composite_corners.variant = (struct blur2_composite_variant){true, true, false, false};
  // Joined glass shapes (negative corner radii) only: the flare code slows every other glass draw.
  renderer->shaders.tex_effects_flares_rgba.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBA, true, false, true};
  renderer->shaders.tex_effects_flares_rgbx.variant = (struct tex_shader_variant){SHADER_SOURCE_TEXTURE_RGBX, true, false, true};
  renderer->shaders.tex_content_rgbx.variant =
      (struct tex_shader_variant){.source = SHADER_SOURCE_TEXTURE_RGBX, .content = true};
  renderer->shaders.tex_content_effects_rgbx.variant =
      (struct tex_shader_variant){
          .source = SHADER_SOURCE_TEXTURE_RGBX, .effects = true, .content = true, .window_glass = true
      };
  for (int i = 0; i < 12; ++i) {
    renderer->shaders.window_glass[i / 4][i / 2 % 2][i % 2].variant = (struct tex_shader_variant){
        .source = (enum fx_tex_shader_source)(i / 4 + 1),
        .effects = true,
        .sample_clamp = i / 2 % 2 != 0,
        .flares = i % 2 != 0,
        .window_glass = true,
    };
  }
  renderer->shaders.blur2_composite_flares.variant = (struct blur2_composite_variant){false, true, true, false};
  renderer->shaders.blur2_with_effects_composite_flares.variant = (struct blur2_composite_variant){true, true, true, false};
  // Glass nodes: the composite applies the glass block, in place of a full-resolution level plus a tex draw.
  renderer->shaders.blur2_glass_composite.variant = (struct blur2_composite_variant){false, true, false, true};
  renderer->shaders.blur2_glass_composite_flares.variant = (struct blur2_composite_variant){false, true, true, true};
  renderer->shaders.blur2_with_effects_glass_composite.variant = (struct blur2_composite_variant){true, true, false, true};
  renderer->shaders.blur2_with_effects_glass_composite_flares.variant = (struct blur2_composite_variant){true, true, true, true};
  renderer->shaders.blur2_glass_composite_interior.variant = (struct blur2_composite_variant){false, true, false, true, true};
  renderer->shaders.blur2_with_effects_glass_composite_interior.variant =
      (struct blur2_composite_variant){true, true, false, true, true};
  for (int part = GLASS_INTERIOR; part < GLASS_PARTS; ++part) {
    renderer->shaders.glass[part].variant.part = (enum glass_part)part;
  }
  renderer->shaders.probe_cell.cell = true;

  return true;

error:
  free_shaders(renderer);
  return false;
}

struct wlr_renderer* fx_renderer_create_egl(struct wlr_egl* egl) {
  if (!wlr_egl_make_current(egl, NULL)) {
    return NULL;
  }

  const char* exts_str = (const char*)glGetString(GL_EXTENSIONS);
  if (exts_str == NULL) {
    wlr_log(WLR_ERROR, "Failed to get GL_EXTENSIONS");
    return NULL;
  }

  struct fx_renderer* renderer = calloc(1, sizeof(struct fx_renderer));
  if (renderer == NULL) {
    return NULL;
  }
  wlr_renderer_init(&renderer->wlr_renderer, &renderer_impl, WLR_BUFFER_CAP_DMABUF);
  renderer->wlr_renderer.color_encodings =
      WLR_COLOR_ENCODING_BT601 | WLR_COLOR_ENCODING_BT709 | WLR_COLOR_ENCODING_BT2020;
  renderer->wlr_renderer.features.input_color_transform = true;
  renderer->wlr_renderer.features.output_color_transform = false;

  wl_list_init(&renderer->buffers);
  wl_list_init(&renderer->textures);
  wl_list_init(&renderer->shm_slot_pool);
  wl_list_init(&renderer->pending_textures);
  wl_list_init(&renderer->backdrop_probes);
  wl_list_init(&renderer->offscreen_buffers);
  wl_list_init(&renderer->output_luts);

  renderer->egl = egl;
  renderer->exts_str = exts_str;
  renderer->drm_fd = -1;

  wlr_log(WLR_INFO, "Creating andromedafx renderer");
  const char* gl_version = (const char*)glGetString(GL_VERSION);
  wlr_log(WLR_INFO, "Using %s", gl_version);
  int gles_major = 0;
  const bool is_gles3 = gl_version != NULL && sscanf(gl_version, "OpenGL ES %d", &gles_major) == 1 && gles_major >= 3;
  renderer->is_gles3 = is_gles3;
  wlr_log(WLR_INFO, "GL vendor: %s", glGetString(GL_VENDOR));
  wlr_log(WLR_INFO, "GL renderer: %s", glGetString(GL_RENDERER));
  wlr_log(WLR_INFO, "Supported FX extensions: %s", exts_str);

  if (!renderer->egl->exts.EXT_image_dma_buf_import) {
    wlr_log(WLR_ERROR, "EGL_EXT_image_dma_buf_import not supported");
    free(renderer);
    return NULL;
  }
  if (!check_gl_ext(exts_str, "GL_EXT_texture_format_BGRA8888")) {
    wlr_log(WLR_ERROR, "BGRA8888 format not supported by GLES2");
    free(renderer);
    return NULL;
  }
  if (!check_gl_ext(exts_str, "GL_EXT_unpack_subimage")) {
    wlr_log(WLR_ERROR, "GL_EXT_unpack_subimage not supported");
    free(renderer);
    return NULL;
  }

  renderer->submits_lock_imports = drm_driver_is(fx_get_drm_fd(&renderer->wlr_renderer), "xe");
  renderer->exts.EXT_read_format_bgra = check_gl_ext(exts_str, "GL_EXT_read_format_bgra");

  renderer->exts.EXT_texture_type_2_10_10_10_REV =
      is_gles3 || check_gl_ext(exts_str, "GL_EXT_texture_type_2_10_10_10_REV");

  renderer->exts.OES_texture_half_float_linear = check_gl_ext(exts_str, "GL_OES_texture_half_float_linear");
  renderer->exts.half_float_linear = is_gles3 || renderer->exts.OES_texture_half_float_linear;

  renderer->exts.EXT_texture_norm16 = check_gl_ext(exts_str, "GL_EXT_texture_norm16");

  if (check_gl_ext(exts_str, "GL_KHR_debug")) {
    renderer->exts.KHR_debug = true;
    load_gl_proc(&renderer->procs.glDebugMessageCallbackKHR, "glDebugMessageCallbackKHR");
    load_gl_proc(&renderer->procs.glDebugMessageControlKHR, "glDebugMessageControlKHR");
  }

  program_cache_init(exts_str);

  // TODO: the rest of the gl checks
  if (check_gl_ext(exts_str, "GL_OES_EGL_image_external")) {
    renderer->exts.OES_egl_image_external = true;
    load_gl_proc(&renderer->procs.glEGLImageTargetTexture2DOES, "glEGLImageTargetTexture2DOES");
  }

  if (check_gl_ext(exts_str, "GL_OES_EGL_image")) {
    renderer->exts.OES_egl_image = true;
    load_gl_proc(&renderer->procs.glEGLImageTargetRenderbufferStorageOES, "glEGLImageTargetRenderbufferStorageOES");
  }

  if (check_gl_ext(exts_str, "GL_KHR_robustness")) {
    GLint notif_strategy = 0;
    glGetIntegerv(GL_RESET_NOTIFICATION_STRATEGY_KHR, &notif_strategy);
    switch (notif_strategy) {
    case GL_LOSE_CONTEXT_ON_RESET_KHR:
      wlr_log(WLR_DEBUG, "GPU reset notifications are enabled");
      load_gl_proc(&renderer->procs.glGetGraphicsResetStatusKHR, "glGetGraphicsResetStatusKHR");
      break;
    case GL_NO_RESET_NOTIFICATION_KHR:
      wlr_log(WLR_DEBUG, "GPU reset notifications are disabled");
      break;
    }
  }

  if (check_gl_ext(exts_str, "GL_EXT_disjoint_timer_query")) {
    renderer->exts.EXT_disjoint_timer_query = true;
    load_gl_proc(&renderer->procs.glGenQueriesEXT, "glGenQueriesEXT");
    load_gl_proc(&renderer->procs.glDeleteQueriesEXT, "glDeleteQueriesEXT");
    load_gl_proc(&renderer->procs.glQueryCounterEXT, "glQueryCounterEXT");
    load_gl_proc(&renderer->procs.glGetQueryObjectivEXT, "glGetQueryObjectivEXT");
    load_gl_proc(&renderer->procs.glGetQueryObjectui64vEXT, "glGetQueryObjectui64vEXT");
    if (eglGetProcAddress("glGetInteger64vEXT")) {
      load_gl_proc(&renderer->procs.glGetInteger64vEXT, "glGetInteger64vEXT");
    } else {
      load_gl_proc(&renderer->procs.glGetInteger64vEXT, "glGetInteger64v");
    }
    TRACY_FN(load_gl_proc(&renderer->procs.glGetQueryivEXT, "glGetQueryivEXT");)
  }

  // Synchronous debug output costs CPU on every GL call (Mesa formats iris perf messages) and turns glthread off.
  renderer->gl_debug = renderer->exts.KHR_debug && (getenv("ANDROMEDA_GL_DEBUG") != NULL || wlr_log_get_verbosity() >= WLR_DEBUG);
  if (renderer->gl_debug) {
    glEnable(GL_DEBUG_OUTPUT_KHR);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR);
    renderer->procs.glDebugMessageCallbackKHR(fx_log, NULL);

    // Silence unwanted message types
    renderer->procs.glDebugMessageControlKHR(
        GL_DONT_CARE, GL_DEBUG_TYPE_POP_GROUP_KHR, GL_DONT_CARE, 0, NULL, GL_FALSE
    );
    renderer->procs.glDebugMessageControlKHR(
        GL_DONT_CARE, GL_DEBUG_TYPE_PUSH_GROUP_KHR, GL_DONT_CARE, 0, NULL, GL_FALSE
    );
  }

  push_fx_debug(renderer);

  TRACY_FN(renderer->tracy_data = TRACY_GPU_CONTEXT_NEW(renderer);)

  // Link all shaders
  if (!link_shaders(renderer)) {
    goto error;
  }
  release_shader_compiler();

  pop_fx_debug(renderer);

  wlr_log(WLR_INFO, "FX RENDERER: Shaders Initialized Successfully");
  fx_renderer_fit_default_color_curve(renderer);

  wlr_egl_unset_current(renderer->egl);

  get_fx_shm_formats(renderer, &renderer->shm_texture_formats);
  const struct wlr_drm_format_set* render_formats = wlr_egl_get_dmabuf_render_formats(renderer->egl);
  renderer->wlr_renderer.features.output_color_transform =
      wlr_drm_format_set_get(render_formats, DRM_FORMAT_ABGR16161616F) != NULL;

  int drm_fd = wlr_renderer_get_drm_fd(&renderer->wlr_renderer);
  uint64_t cap_syncobj_timeline;
  if (drm_fd >= 0 && drmGetCap(drm_fd, DRM_CAP_SYNCOBJ_TIMELINE, &cap_syncobj_timeline) == 0) {
    renderer->wlr_renderer.features.timeline =
        egl->procs.eglDupNativeFenceFDANDROID && egl->procs.eglWaitSyncKHR && cap_syncobj_timeline != 0;
  }

  return &renderer->wlr_renderer;

error:
  pop_fx_debug(renderer);

  if (renderer->exts.KHR_debug) {
    glDisable(GL_DEBUG_OUTPUT_KHR);
    renderer->procs.glDebugMessageCallbackKHR(NULL, NULL);
  }

  wlr_egl_unset_current(renderer->egl);

  free(renderer);
  return NULL;
}

static bool warm_tex(void* shader) { return ensure_tex_program(shader); }
static bool warm_glass(void* shader) { return ensure_glass_program(shader); }
static bool warm_composite(void* shader) { return ensure_blur2_composite_program(shader); }
static bool warm_probe(void* shader) { return ensure_probe_program(shader); }
static bool fill_tex(void* shader) { return fill_tex_program(shader); }
static bool fill_glass(void* shader) { return fill_glass_program(shader); }
static bool fill_rare(void* unused) { return fill_rare_programs(); }
static bool fill_composite(void* shader) { return fill_blur2_composite_program(shader); }

static void handle_warmup_wake(void* data) {
  struct fx_renderer* renderer = data;
  bool again = true;
  while (again) {
    again = false;
    program_warmup_set_watch(renderer->warmup, false);
    bool waiting = false;
    size_t i = 0;
    while (i < renderer->program_waits_len) {
      struct fx_program_wait* wait = &renderer->program_waits[i];
      const enum program_state state = atomic_load_explicit(wait->state, memory_order_seq_cst);
      if (state == PROGRAM_READY || state == PROGRAM_FAILED) {
        struct fx_offscreen_buffers* fbos = wait->fbos;
        pixman_region32_t damage;
        pixman_region32_init(&damage);
        pixman_region32_copy(&damage, &wait->damage);
        pixman_region32_fini(&wait->damage);
        *wait = renderer->program_waits[--renderer->program_waits_len];
        // Also after a failed link: whoever waits for the picture to be final gets one more frame.
        if (fbos != NULL
            && fbos->program_ready_cb != NULL
            && pixman_region32_not_empty(&damage)) {
          fbos->program_ready_cb(fbos->screen, &damage, fbos->program_ready_data);
        }
        pixman_region32_fini(&damage);
      } else {
        waiting = true;
        ++i;
      }
    }
    if (waiting) {
      program_warmup_set_watch(renderer->warmup, true);
      for (size_t j = 0; j < renderer->program_waits_len; ++j) {
        const enum program_state state = atomic_load_explicit(renderer->program_waits[j].state, memory_order_seq_cst);
        if (state == PROGRAM_READY || state == PROGRAM_FAILED) {
          again = true;
          break;
        }
      }
    }
  }
}

static void add_program_wait(
    struct fx_offscreen_buffers* fbos, _Atomic(enum program_state)* state, const pixman_region32_t* damage
) {
  struct fx_renderer* renderer = fbos->renderer;
  for (size_t i = 0; i < renderer->program_waits_len; ++i) {
    struct fx_program_wait* wait = &renderer->program_waits[i];
    if (wait->fbos == fbos && wait->state == state) {
      pixman_region32_union(&wait->damage, &wait->damage, damage);
      return;
    }
  }
  if (renderer->program_waits_len == renderer->program_waits_cap) {
    const size_t cap = renderer->program_waits_cap == 0 ? 8 : renderer->program_waits_cap * 2;
    struct fx_program_wait* grown = realloc(renderer->program_waits, cap * sizeof(*grown));
    if (grown == NULL) {
      wlr_log(WLR_ERROR, "out of memory: cannot record damage for deferred shader redraw");
      return;
    }
    renderer->program_waits = grown;
    renderer->program_waits_cap = cap;
  }
  struct fx_program_wait* wait = &renderer->program_waits[renderer->program_waits_len++];
  wait->fbos = fbos;
  wait->state = state;
  pixman_region32_init(&wait->damage);
  pixman_region32_copy(&wait->damage, damage);
}

static bool record_program_wait(
    struct fx_gles_render_pass* pass, const pixman_region32_t* damage, _Atomic(enum program_state)* state
) {
  if (pass->group_depth != 0) {
    pixman_region32_t whole;
    pixman_region32_init_rect(
        &whole, 0, 0, pass->fx_offscreen_buffers->screen->width, pass->fx_offscreen_buffers->screen->height
    );
    add_program_wait(pass->fx_offscreen_buffers, state, &whole);
    pixman_region32_fini(&whole);
    return true;
  }
  if (pixman_region32_not_empty(damage)) {
    add_program_wait(pass->fx_offscreen_buffers, state, damage);
    return true;
  }
  return false;
}

bool fx_renderer_output_uses_fp16(
    const struct fx_renderer* renderer, uint32_t output_format, bool has_color_transform
) {
  const bool ten_bit_output =
      output_format == DRM_FORMAT_XRGB2101010 || output_format == DRM_FORMAT_XBGR2101010;
  const bool fp16_renderable = renderer->wlr_renderer.features.output_color_transform;
  return has_color_transform || (ten_bit_output && fp16_renderable && renderer->exts.half_float_linear);
}

struct tex_shader* fx_renderer_select_window_glass(
    struct fx_renderer* renderer, enum fx_tex_shader_source source, bool clamp, bool flares
) {
  return &renderer->shaders.window_glass[source - 1][clamp][flares];
}

struct blur2_composite_shader* fx_renderer_select_blur2_glass_composite(
    struct fx_renderer* renderer, bool effects, bool flares
) {
  return effects ? (flares ? &renderer->shaders.blur2_with_effects_glass_composite_flares
                           : &renderer->shaders.blur2_with_effects_glass_composite)
                 : (flares ? &renderer->shaders.blur2_glass_composite_flares : &renderer->shaders.blur2_glass_composite);
}

static void queue_if_unlinked(
    struct program_job* jobs, size_t* count, _Atomic(enum program_state)* state, bool (*ensure)(void*), void* shader
) {
  if (atomic_load_explicit(state, memory_order_acquire) == PROGRAM_UNLINKED) {
    jobs[(*count)++] = (struct program_job){ensure, shader};
  }
}

void fx_renderer_warm_window_glass(
    struct wlr_renderer* wlr_renderer, uint32_t output_format, bool has_color_transform, bool effects, bool flares,
    bool optimized, bool live, bool sharp
) {
  if (!wlr_renderer_is_fx(wlr_renderer)) {
    return;
  }
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->warmup == NULL || !renderer->glass_warmed) {
    return;
  }
  struct program_job jobs[6];
  size_t count = 0;
  const bool use_rgba = fx_renderer_output_uses_fp16(renderer, output_format, has_color_transform) || sharp;
  if (optimized) {
    if (!flares && !sharp && !use_rgba) {
      queue_if_unlinked(
          jobs, &count, &renderer->shaders.tex_content_rgbx.variant.state, warm_tex, &renderer->shaders.tex_content_rgbx
      );
      queue_if_unlinked(
          jobs, &count, &renderer->shaders.tex_content_effects_rgbx.variant.state, warm_tex,
          &renderer->shaders.tex_content_effects_rgbx
      );
    }
    struct tex_shader* window = fx_renderer_select_window_glass(
        renderer, use_rgba ? SHADER_SOURCE_TEXTURE_RGBA : SHADER_SOURCE_TEXTURE_RGBX, false, flares
    );
    queue_if_unlinked(jobs, &count, &window->variant.state, warm_tex, window);
  }
  if (live) {
    if (sharp) {
      struct tex_shader* window =
          fx_renderer_select_window_glass(renderer, SHADER_SOURCE_TEXTURE_RGBA, false, flares);
      queue_if_unlinked(jobs, &count, &window->variant.state, warm_tex, window);
    } else {
      struct blur2_composite_shader* composite = fx_renderer_select_blur2_glass_composite(renderer, effects, flares);
      queue_if_unlinked(jobs, &count, &composite->variant.state, warm_composite, composite);
      if (!flares) {
        struct blur2_composite_shader* interior = effects
            ? &renderer->shaders.blur2_with_effects_glass_composite_interior
            : &renderer->shaders.blur2_glass_composite_interior;
        queue_if_unlinked(jobs, &count, &interior->variant.state, warm_composite, interior);
      }
    }
  }
  for (size_t i = 0; i < count; ++i) {
    if (!program_warmup_add_unique(renderer->warmup, &jobs[i])) {
      wlr_log(WLR_ERROR, "Could not queue window glass program to link; it links on first draw");
    }
  }
}

void fx_renderer_wait_program(
    struct fx_renderer* renderer, struct fx_gles_render_pass* pass, const pixman_region32_t* damage,
    _Atomic(enum program_state)* state
) {
  if (renderer->warmup == NULL || damage == NULL || pass == NULL || pass->fx_offscreen_buffers == NULL) {
    return;
  }
  program_warmup_set_watch(renderer->warmup, true);
  // Re-check after arming wake_wanted so a settle between the two loads is never missed.
  const enum program_state seen = atomic_load_explicit(state, memory_order_seq_cst);
  if (seen == PROGRAM_FAILED) {
    return;
  }
  if (record_program_wait(pass, damage, state) && seen == PROGRAM_READY) {
    // The link thread settled before wake_wanted was armed, so schedule handle_warmup_wake ourselves.
    program_warmup_wake(renderer->warmup);
  }
}

bool fx_renderer_use_program(
    struct fx_renderer* renderer, struct fx_gles_render_pass* pass, const pixman_region32_t* damage,
    _Atomic(enum program_state)* state, bool (*ensure)(void* shader), void* shader
) {
  const enum program_state seen = atomic_load_explicit(state, memory_order_acquire);
  if (seen == PROGRAM_READY) {
    return true;
  }
  if (seen == PROGRAM_FAILED) {
    return false;
  }
  if (renderer->warmup == NULL) {
    return ensure(shader);
  }
  if (seen == PROGRAM_UNLINKED) {
    const struct program_job job = {ensure, shader};
    if (!program_warmup_add_unique(renderer->warmup, &job)) {
      return ensure(shader);
    }
  }
  if (damage != NULL && pass != NULL && pass->fx_offscreen_buffers != NULL) {
    program_warmup_set_watch(renderer->warmup, true);
    const enum program_state after = atomic_load_explicit(state, memory_order_seq_cst);
    if (after == PROGRAM_READY) {
      return true;
    }
    if (after == PROGRAM_FAILED) {
      return false;
    }
    record_program_wait(pass, damage, state);
  }
  return false;
}

void fx_renderer_drop_program_waits(struct fx_renderer* renderer, struct fx_offscreen_buffers* fbos) {
  size_t i = 0;
  while (i < renderer->program_waits_len) {
    if (renderer->program_waits[i].fbos == fbos) {
      pixman_region32_fini(&renderer->program_waits[i].damage);
      renderer->program_waits[i] = renderer->program_waits[--renderer->program_waits_len];
    } else {
      ++i;
    }
  }
}

const struct wlr_drm_format_set* fx_renderer_get_render_formats(struct wlr_renderer* wlr_renderer) {
  return fx_get_render_formats(wlr_renderer);
}

bool fx_renderer_warm_programs(struct wlr_renderer* wlr_renderer, bool glass_programs) {
  if (!wlr_renderer_is_fx(wlr_renderer)) {
    return false;
  }
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->warmup != NULL) {
    return true;
  }
  struct program_job jobs[24];
  size_t count = 0;
  struct tex_shader* tex[] = {
      &renderer->shaders.tex_rgba,
      &renderer->shaders.tex_rgbx,
      &renderer->shaders.tex_effects_rgba,
      &renderer->shaders.tex_effects_rgbx,
  };
  // Only fractionally cropped surfaces draw with these: with a program cache they load at their first draw.
  struct tex_shader* tex_clamp[] = {
      &renderer->shaders.tex_clamp_rgba,
      &renderer->shaders.tex_clamp_rgbx,
      &renderer->shaders.tex_clamp_effects_rgba,
      &renderer->shaders.tex_clamp_effects_rgbx,
  };
  const bool cache = program_cache_usable();
  for (size_t i = 0; i < sizeof(tex) / sizeof(tex[0]); ++i) {
    jobs[count++] = (struct program_job){warm_tex, tex[i]};
  }
  for (size_t i = 0; i < sizeof(tex_clamp) / sizeof(tex_clamp[0]); ++i) {
    jobs[count++] = (struct program_job){cache ? fill_tex : warm_tex, tex_clamp[i]};
  }
  if (glass_programs) {
    jobs[count++] = (struct program_job){warm_glass, &renderer->shaders.glass[GLASS_EDGE]};
    jobs[count++] = (struct program_job){warm_glass, &renderer->shaders.glass[GLASS_INTERIOR]};
    jobs[count++] = (struct program_job){warm_probe, &renderer->shaders.probe_point};
    jobs[count++] = (struct program_job){warm_probe, &renderer->shaders.probe_cell};
    if (cache) {
      jobs[count++] = (struct program_job){fill_glass, &renderer->shaders.glass[GLASS_SHAPED]};
      struct blur2_composite_shader* window[] = {
          &renderer->shaders.blur2_glass_composite,
          &renderer->shaders.blur2_glass_composite_interior,
          &renderer->shaders.blur2_with_effects_glass_composite,
          &renderer->shaders.blur2_with_effects_glass_composite_interior,
      };
      for (size_t i = 0; i < sizeof(window) / sizeof(window[0]); ++i) {
        jobs[count++] = (struct program_job){fill_composite, window[i]};
      }
      jobs[count++] = (struct program_job){fill_tex, &renderer->shaders.tex_content_rgbx};
      jobs[count++] = (struct program_job){fill_tex, &renderer->shaders.tex_content_effects_rgbx};
      jobs[count++] = (struct program_job){fill_tex, &renderer->shaders.window_glass[SHADER_SOURCE_TEXTURE_RGBA - 1][0][0]};
      jobs[count++] = (struct program_job){fill_tex, &renderer->shaders.window_glass[SHADER_SOURCE_TEXTURE_RGBX - 1][0][0]};
    }
  }
  if (cache) {
    jobs[count++] = (struct program_job){fill_rare, NULL};
  }
  assert(count <= sizeof(jobs) / sizeof(jobs[0]));
  renderer->warmup = program_warmup_start(renderer->egl, renderer->loop, handle_warmup_wake, renderer, jobs, count);
  if (renderer->warmup != NULL && glass_programs) {
    renderer->glass_warmed = true;
    renderer->deferred_glass = 1u << FX_GLASS_SHAPED;
  }
  return renderer->warmup != NULL;
}

void fx_renderer_warm_glass_part(struct wlr_renderer* wlr_renderer, enum fx_glass_variant variant) {
  if (!wlr_renderer_is_fx(wlr_renderer)) {
    return;
  }
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->warmup == NULL || (renderer->deferred_glass & 1u << variant) == 0) {
    return;
  }
  renderer->deferred_glass &= ~(1u << variant);
  struct program_job jobs[1];
  size_t count = 0;
  switch (variant) {
  case FX_GLASS_SHAPED:
    jobs[count++] = (struct program_job){warm_glass, &renderer->shaders.glass[GLASS_SHAPED]};
    break;
  }
  assert(count > 0 && count <= sizeof(jobs) / sizeof(jobs[0]));
  program_warmup_add(renderer->warmup, jobs, count);
}
