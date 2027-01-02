#include "andromedafx/render/fx_renderer/fx_offscreen_buffers.h"
#include "render/egl.h"
#include "render/pixel_format.h"
#include "render/fx_renderer/fx_render_thread.h"
#include "render/fx_renderer/fx_renderer.h"
#include "util/time.h"

#include <drm_fourcc.h>
#include <stdlib.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/allocator.h>
#include <wlr/render/interface.h>
#include <wlr/util/log.h>

static void handle_buffer_destroy(struct wlr_addon* addon) {
  struct fx_framebuffer* buffer = wl_container_of(addon, buffer, addon);
  fx_framebuffer_destroy(buffer);
}

static const struct wlr_addon_interface buffer_addon_impl = {
    .name = "fx_framebuffer",
    .destroy = handle_buffer_destroy,
};

static bool framebuffer_uses_texture(const struct fx_framebuffer* buffer) {
  // Opaque 10-bit EGLImages expose RGB10 textures, which GLES cannot attach
  // as color targets. Their renderbuffer views remain renderable.
  return buffer->owned && buffer->drm_format != DRM_FORMAT_XRGB2101010 && buffer->drm_format != DRM_FORMAT_XBGR2101010;
}

static bool framebuffer_import(struct fx_framebuffer* buffer) {
  if (buffer->image != EGL_NO_IMAGE_KHR) {
    return true;
  }
  struct wlr_dmabuf_attributes dmabuf = {0};
  if (!wlr_buffer_get_dmabuf(buffer->buffer, &dmabuf)) {
    return false;
  }
  buffer->image = fx_egl_import_dmabuf(
      buffer->renderer->egl, &dmabuf, buffer->yuv_encoding, buffer->yuv_range, &buffer->external_only
  );
  return buffer->image != EGL_NO_IMAGE_KHR;
}

GLuint fx_framebuffer_get_texture(struct fx_framebuffer* buffer) {
  struct fx_renderer* renderer = buffer->renderer;
  buffer->used_ms = get_current_time_msec();
  if (buffer->import_mode == FX_IMPORT_SHADOW) {
    return buffer->shadow_tex;
  }
  if (!renderer->procs.glEGLImageTargetTexture2DOES) {
    return 0;
  }
  if (!framebuffer_import(buffer)) {
    return 0;
  }

  const bool initial = buffer->tex == 0;
  if (initial) {
    glGenTextures(1, &buffer->tex);
    if (buffer->tex == 0) {
      return 0;
    }
  }
  // Renderbuffer-backed views need reimporting to observe producer updates.
  // External textures observe updates on binding.
  if (initial || (!buffer->external_only && !framebuffer_uses_texture(buffer))) {
    const GLenum target = buffer->external_only ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    glBindTexture(target, buffer->tex);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (initial && buffer->owned) {
      glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    renderer->procs.glEGLImageTargetTexture2DOES(target, buffer->image);
    glBindTexture(target, 0);
  }
  return buffer->tex;
}

GLuint fx_framebuffer_get_fbo(struct fx_framebuffer* buffer) {
  if (buffer->external_only) {
    wlr_log(WLR_ERROR, "DMA-BUF format is external-only");
    return 0;
  }

  buffer->used_ms = get_current_time_msec();
  if (buffer->fbo) {
    return buffer->fbo;
  }
  if (!framebuffer_import(buffer)) {
    return 0;
  }

  push_fx_debug(buffer->renderer);

  const bool texture_attachment = framebuffer_uses_texture(buffer);
  if (texture_attachment) {
    // Use one GL object for rendering and sampling so the driver tracks their
    // ordering without aliasing separate EGLImage renderbuffer/texture siblings.
    GLint previous_texture;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
    const GLuint texture = fx_framebuffer_get_texture(buffer);
    glBindTexture(GL_TEXTURE_2D, previous_texture);
    if (texture == 0) {
      pop_fx_debug(buffer->renderer);
      return 0;
    }
  } else if (!buffer->rbo) {
    glGenRenderbuffers(1, &buffer->rbo);
    glBindRenderbuffer(GL_RENDERBUFFER, buffer->rbo);
    buffer->renderer->procs.glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, buffer->image);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
  }

  glGenFramebuffers(1, &buffer->fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, buffer->fbo);
  if (texture_attachment) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, buffer->tex, 0);
  } else {
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, buffer->rbo);
  }
  GLenum fb_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

  glBindFramebuffer(GL_FRAMEBUFFER, 0);

  if (fb_status != GL_FRAMEBUFFER_COMPLETE) {
    wlr_log(WLR_ERROR, "Failed to create FBO");
    glDeleteFramebuffers(1, &buffer->fbo);
    buffer->fbo = 0;
  }

  pop_fx_debug(buffer->renderer);

  return buffer->fbo;
}

bool fx_framebuffer_ensure_stencil(struct fx_framebuffer* buffer) {
  if (buffer->sb) {
    return true;
  }
  GLuint fbo = fx_framebuffer_get_fbo(buffer);
  if (!fbo) {
    return false;
  }

  push_fx_debug(buffer->renderer);

  glGenRenderbuffers(1, &buffer->sb);
  glBindRenderbuffer(GL_RENDERBUFFER, buffer->sb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_STENCIL_INDEX8, buffer->buffer->width, buffer->buffer->height);
  glBindRenderbuffer(GL_RENDERBUFFER, 0);

  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, buffer->sb);
  GLenum fb_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (fb_status != GL_FRAMEBUFFER_COMPLETE) {
    wlr_log(WLR_ERROR, "Failed to attach stencil buffer to FBO");
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
    glDeleteRenderbuffers(1, &buffer->sb);
    buffer->sb = 0;
  } else {
    // A new renderbuffer is undefined; masks clear only their own box afterwards.
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
  }

  pop_fx_debug(buffer->renderer);

  return buffer->sb != 0;
}

void fx_framebuffer_get_or_create_custom(
    struct fx_renderer* renderer, struct wlr_allocator* allocator, int width, int height, uint32_t format,
    struct fx_framebuffer** fx_framebuffer, bool* failed
) {
  if (*failed) {
    return;
  }

  if (*fx_framebuffer != NULL) {
    struct wlr_buffer* wlr_buffer = (*fx_framebuffer)->buffer;
    if (wlr_buffer != NULL) {
      if (wlr_buffer->width == width && wlr_buffer->height == height && (*fx_framebuffer)->drm_format == format) {
        return;
      }
      // Create a new wlr_buffer if it's null or if the output size has
      // changed
      wlr_buffer_drop(wlr_buffer);
    } else {
      fx_framebuffer_destroy(*fx_framebuffer);
    }
    *fx_framebuffer = NULL;
  }

  // Get the best supported DRM format (DMABUF if supported)
  const struct wlr_drm_format_set* texture_formats =
      wlr_renderer_get_texture_formats(&renderer->wlr_renderer, renderer->wlr_renderer.render_buffer_caps);
  const struct wlr_drm_format_set* formats =
      format == DRM_FORMAT_ABGR16161616F ? wlr_egl_get_dmabuf_render_formats(renderer->egl) : texture_formats;
  const struct wlr_drm_format* drm_format = wlr_drm_format_set_get(formats, format);
  if (drm_format == NULL) {
    wlr_log(WLR_ERROR, "Failed to get a supported format while allocating buffer");
    *failed = true;
    return;
  }

  struct wlr_buffer* wlr_buffer = wlr_allocator_create_buffer(allocator, width, height, drm_format);
  if (wlr_buffer == NULL) {
    wlr_log(WLR_ERROR, "Failed to allocate wlr_buffer");
    *failed = true;
    return;
  }

  *fx_framebuffer = fx_framebuffer_get_or_create(renderer, wlr_buffer);
  if (*fx_framebuffer == NULL) {
    wlr_log(WLR_ERROR, "Failed to allocate fx_buffer");
    wlr_buffer_drop(wlr_buffer);
    *failed = true;
    return;
  }
  (*fx_framebuffer)->owned = true;
  GLuint fbo = fx_framebuffer_get_fbo(*fx_framebuffer);
  if (fbo == 0) {
    wlr_buffer_drop(wlr_buffer);
    *fx_framebuffer = NULL;
    *failed = true;
    return;
  }

  // Allocated DMA-BUF contents are undefined. This is especially visible
  // with FP16 effect buffers, where a blur kernel can spread extreme values
  // far beyond the region that has been rendered so far.
  GLboolean scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
  GLfloat clear_color[4];
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear_color);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
  glClear(GL_COLOR_BUFFER_BIT);
  glClearColor(clear_color[0], clear_color[1], clear_color[2], clear_color[3]);
  if (scissor_enabled) {
    glEnable(GL_SCISSOR_TEST);
  }
}

struct fx_framebuffer* fx_framebuffer_get_or_create(struct fx_renderer* renderer, struct wlr_buffer* wlr_buffer) {
  struct wlr_addon* addon = wlr_addon_find(&wlr_buffer->addons, renderer, &buffer_addon_impl);
  if (addon) {
    struct fx_framebuffer* buffer = wl_container_of(addon, buffer, addon);
    return buffer;
  }

  struct fx_framebuffer* buffer = calloc(1, sizeof(*buffer));
  if (buffer == NULL) {
    wlr_log_errno(WLR_ERROR, "Allocation failed");
    return NULL;
  }
  buffer->buffer = wlr_buffer;
  buffer->renderer = renderer;

  struct wlr_dmabuf_attributes dmabuf = {0};
  if (!wlr_buffer_get_dmabuf(wlr_buffer, &dmabuf)) {
    goto error_buffer;
  }
  buffer->drm_format = dmabuf.format;
  buffer->used_ms = get_current_time_msec();
  // What a display plane assumes of a YUV buffer.
  buffer->yuv_encoding = WLR_COLOR_ENCODING_BT709;
  buffer->yuv_range = WLR_COLOR_RANGE_LIMITED;

  if (!framebuffer_import(buffer)) {
    goto error_buffer;
  }

  wlr_addon_init(&buffer->addon, &wlr_buffer->addons, renderer, &buffer_addon_impl);

  wl_list_insert(&renderer->buffers, &buffer->link);

  wlr_log(WLR_DEBUG, "Created GL FBO for buffer %dx%d", wlr_buffer->width, wlr_buffer->height);

  return buffer;

error_buffer:
  free(buffer);
  return NULL;
}

static bool shadow_copyable(const struct fx_framebuffer* buffer) {
  struct wlr_dmabuf_attributes dmabuf = {0};
  if (buffer->external_only || buffer->tex == 0 || !wlr_buffer_get_dmabuf(buffer->buffer, &dmabuf)) {
    return false;
  }
  // 8-bit RGB only: glCopyTexImage2D into GL_RGBA or GL_RGB keeps these exact; deeper formats would lose bits.
  switch (dmabuf.format) {
  case DRM_FORMAT_ARGB8888:
  case DRM_FORMAT_XRGB8888:
  case DRM_FORMAT_ABGR8888:
  case DRM_FORMAT_XBGR8888:
    return true;
  default:
    return false;
  }
}

GLuint fx_framebuffer_copy_import(GLuint import, int width, int height, bool alpha) {
  GLuint fbo = 0;
  GLuint shadow = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, import, 0);
  const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (complete) {
    glGenTextures(1, &shadow);
    glBindTexture(GL_TEXTURE_2D, shadow);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // GLES refuses a copy that would have to make up an alpha channel.
    const GLenum format = alpha ? GL_RGBA : GL_RGB;
    glCopyTexImage2D(GL_TEXTURE_2D, 0, format, 0, 0, width, height, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  if (!complete || glGetError() != GL_NO_ERROR) {
    glDeleteTextures(1, &shadow);
    return 0;
  }
  return shadow;
}

static size_t shadow_size(const struct fx_framebuffer* buffer) {
  return (size_t)buffer->buffer->width * (size_t)buffer->buffer->height * 4;
}

static void shadow_free(struct fx_framebuffer* buffer) {
  fx_renderer_delete_gl(buffer->renderer, FX_GL_TEXTURE, buffer->shadow_tex);
  buffer->renderer->shadow_bytes -= buffer->shadow_bytes;
  buffer->shadow_tex = 0;
  buffer->shadow_bytes = 0;
}

void fx_framebuffer_shadow_copied(struct fx_renderer* renderer, struct wlr_buffer* wlr_buffer, GLuint shadow) {
  struct wlr_addon* addon = wlr_addon_find(&wlr_buffer->addons, renderer, &buffer_addon_impl);
  struct fx_framebuffer* buffer = addon != NULL ? wl_container_of(addon, buffer, addon) : NULL;
  if (buffer == NULL || buffer->import_mode != FX_IMPORT_COPYING || buffer->shadow_tex != 0) {
    // The client drew over the buffer during the copy.
    fx_renderer_delete_gl(renderer, FX_GL_TEXTURE, shadow);
    return;
  }
  buffer->shadow_tex = shadow;
  if (shadow == 0) {
    shadow_free(buffer);
  }
}

static void shadow_copy_done(void* data, bool ok) {
  (void)data;
  (void)ok;
}

static void drop_import(struct fx_renderer* renderer, struct fx_framebuffer* buffer) {
  fx_renderer_delete_gl(renderer, FX_GL_TEXTURE, buffer->tex);
  fx_renderer_delete_egl_image(renderer, buffer->image);
  buffer->tex = 0;
  buffer->image = EGL_NO_IMAGE_KHR;
}

void fx_framebuffer_set_yuv(
    struct fx_framebuffer* buffer, enum wlr_color_encoding encoding, enum wlr_color_range range
) {
  if (!pixel_format_is_ycbcr(buffer->drm_format)) {
    return;
  }
  if (encoding != WLR_COLOR_ENCODING_BT601 && encoding != WLR_COLOR_ENCODING_BT2020) {
    encoding = WLR_COLOR_ENCODING_BT709;
  }
  if (range != WLR_COLOR_RANGE_FULL) {
    range = WLR_COLOR_RANGE_LIMITED;
  }
  if (buffer->yuv_encoding == encoding && buffer->yuv_range == range) {
    return;
  }
  buffer->yuv_encoding = encoding;
  buffer->yuv_range = range;
  if (buffer->image == EGL_NO_IMAGE_KHR) {
    return;
  }
  // A new texture name: Mesa 26.2 keeps the full range of an earlier image on a name.
  drop_import(buffer->renderer, buffer);
  struct fx_texture* texture;
  wl_list_for_each(texture, &buffer->renderer->textures, link) {
    if (texture->buffer == buffer) {
      texture->tex = 0;
    }
  }
}

void fx_framebuffer_drop_shadow(struct fx_framebuffer* buffer) {
  if (buffer->import_mode == FX_IMPORT_LIVE) {
    return;
  }
  struct fx_renderer* renderer = buffer->renderer;
  struct fx_texture* texture;
  wl_list_for_each(texture, &renderer->textures, link) {
    if (texture->buffer == buffer && texture->tex == buffer->shadow_tex) {
      texture->tex = buffer->tex;
    }
  }
  shadow_free(buffer);
  buffer->import_mode = FX_IMPORT_LIVE;
}

// The one texture that shows the buffer takes over the finished shadow and lets the buffer go, so the client can free
// or reuse it. With more textures the shadow stays with the buffer. Can destroy the buffer.
static void shadow_hand_over(struct fx_framebuffer* buffer) {
  struct fx_texture* owner = NULL;
  struct fx_texture* texture;
  wl_list_for_each(texture, &buffer->renderer->textures, link) {
    if (texture->buffer != buffer) {
      continue;
    }
    if (owner != NULL) {
      return;
    }
    owner = texture;
  }
  if (owner == NULL) {
    fx_framebuffer_drop_shadow(buffer);
    return;
  }
  owner->tex = buffer->shadow_tex;
  owner->shadow_bytes = buffer->shadow_bytes;
  owner->buffer = NULL;
  buffer->shadow_tex = 0;
  buffer->shadow_bytes = 0;
  buffer->import_mode = FX_IMPORT_LIVE;
  struct wlr_buffer* locked = owner->locked_buffer;
  owner->locked_buffer = NULL;
  wlr_buffer_unlock(locked);
}

void fx_renderer_share_backdrops(struct fx_renderer* renderer) {
  struct fx_offscreen_buffers* fbos;
  wl_list_for_each(fbos, &renderer->offscreen_buffers, link) {
    struct fx_texture* texture = fbos->optimized_source_copy;
    struct fx_framebuffer* backdrop = fbos->optimized_no_blur_buffer;
    if (texture == NULL || backdrop == NULL || !fbos->optimized_blur_valid || texture->pending_upload != NULL) {
      continue;
    }
    const bool client = texture->buffer != NULL && !texture->buffer->owned;
    if (!client && texture->shadow_bytes == 0) {
      continue;
    }
    struct wlr_egl_context prev_ctx;
    if (!wlr_egl_make_current(renderer->egl, &prev_ctx)) {
      return;
    }
    const GLuint tex = fx_framebuffer_get_texture(backdrop);
    wlr_egl_restore_context(&prev_ctx);
    if (tex == 0) {
      continue;
    }
    struct wlr_buffer* released = texture->locked_buffer;
    if (client && released->n_locks == 1) {
      fx_framebuffer_drop_shadow(texture->buffer);
    } else if (!client) {
      fx_renderer_delete_gl(renderer, FX_GL_TEXTURE, texture->tex);
      fx_renderer_delete_gl(renderer, FX_GL_FRAMEBUFFER, texture->fbo);
      renderer->shadow_bytes -= texture->shadow_bytes;
      texture->shadow_bytes = 0;
      texture->fbo = 0;
    }
    texture->tex = tex;
    texture->target = GL_TEXTURE_2D;
    texture->has_alpha = false;
    texture->buffer = backdrop;
    texture->locked_buffer = wlr_buffer_lock(backdrop->buffer);
    if (released != NULL) {
      wlr_buffer_unlock(released);
    }
  }
}

// The textures that show the buffer; each holds one lock on it.
static size_t texture_count(const struct fx_framebuffer* buffer) {
  size_t count = 0;
  struct fx_texture* texture;
  wl_list_for_each(texture, &buffer->renderer->textures, link) { count += texture->buffer == buffer; }
  return count;
}

// The copy allocates a texture, which waits for as long as the kernel needs to free memory: never on the main thread.
static bool shadow_start_copy(struct fx_framebuffer* buffer) {
  struct fx_renderer* renderer = buffer->renderer;
  const bool alpha = pixel_format_has_alpha(buffer->drm_format);
  buffer->import_mode = FX_IMPORT_COPYING;
  buffer->shadow_bytes = shadow_size(buffer);
  renderer->shadow_bytes += buffer->shadow_bytes;
  if (renderer->render_thread != NULL) {
    fx_render_thread_queue(
        renderer->render_thread,
        &(struct fx_submit_op){
            .kind = FX_SUBMIT_SHADOW_COPY, .buffer = buffer->buffer, .texture = buffer->tex, .alpha = alpha
        }
    );
    return true;
  }
  struct wlr_egl_context prev_ctx;
  GLuint shadow = 0;
  if (wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    shadow = fx_framebuffer_copy_import(buffer->tex, buffer->buffer->width, buffer->buffer->height, alpha);
    glFlush();
    wlr_egl_restore_context(&prev_ctx);
  }
  fx_framebuffer_shadow_copied(renderer, buffer->buffer, shadow);
  if (shadow == 0) {
    buffer->import_mode = FX_IMPORT_LIVE;
  }
  return shadow != 0;
}

bool fx_renderer_trim_client_imports(struct fx_renderer* renderer, int64_t now_ms, int64_t idle_ms) {
  bool busy = false;
  bool copying = false;
  int dropped = 0;
  struct fx_framebuffer* buffer;
  struct fx_framebuffer* next;
  wl_list_for_each_safe(buffer, next, &renderer->buffers, link) {
    if (buffer->owned || buffer->staging || buffer->fbo != 0 || buffer->image == EGL_NO_IMAGE_KHR) {
      continue;
    }
    if (buffer->import_mode == FX_IMPORT_COPYING) {
      // Trim runs only at Home, and the copy's job started when it was queued, so that job has finished.
      drop_import(renderer, buffer);
      dropped++;
      if (buffer->shadow_tex != 0) {
        buffer->import_mode = FX_IMPORT_SHADOW;
        shadow_hand_over(buffer);
      } else {
        shadow_free(buffer);
        buffer->import_mode = FX_IMPORT_LIVE;
      }
      continue;
    }
    if (now_ms - buffer->used_ms < idle_ms) {
      busy = true;
      continue;
    }
    // Without a lock no texture shows the buffer: the client draws over it before it commits it again. Held by more
    // than its textures, a display plane shows it, and a copy would not give it back to the client.
    if (renderer->submits_lock_imports
        && buffer->buffer->n_locks > 0
        && buffer->buffer->n_locks == texture_count(buffer)
        && renderer->shadow_bytes + shadow_size(buffer) <= FX_SHADOW_BUDGET_BYTES
        && shadow_copyable(buffer)
        && shadow_start_copy(buffer)) {
      busy = true;
      copying = true;
      continue;
    }
    drop_import(renderer, buffer);
    dropped++;
  }
  if (copying && renderer->render_thread != NULL) {
    fx_render_thread_kick(renderer->render_thread, shadow_copy_done, NULL);
  }
  if (dropped > 0) {
    wlr_log(WLR_DEBUG, "Dropped %d idle client buffer imports", dropped);
    struct fx_texture* texture;
    wl_list_for_each(texture, &renderer->textures, link) {
      if (texture->buffer != NULL && texture->buffer->image == EGL_NO_IMAGE_KHR) {
        texture->tex = texture->buffer->import_mode == FX_IMPORT_SHADOW ? texture->buffer->shadow_tex : 0;
      }
    }
  }
  return busy;
}

void fx_framebuffer_bind(struct fx_framebuffer* fx_buffer) {
  glBindFramebuffer(GL_FRAMEBUFFER, fx_framebuffer_get_fbo(fx_buffer));
}

void fx_framebuffer_release_effect_capture(struct fx_framebuffer* fx_buffer) {
  struct fx_framebuffer* capture = fx_buffer->effect_capture_buffer;
  fx_buffer->effect_capture_valid = false;
  fx_buffer->effect_capture_owner = NULL;
  if (capture == NULL) {
    return;
  }
  fx_buffer->effect_capture_buffer = NULL;
  capture->effect_capture_parent = NULL;
  wlr_buffer_drop(capture->buffer);
}

bool fx_buffer_has_capture_copy(struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer) {
  struct wlr_addon* addon = wlr_addon_find(&wlr_buffer->addons, fx_get_renderer(wlr_renderer), &buffer_addon_impl);
  if (addon == NULL) {
    return false;
  }
  const struct fx_framebuffer* buffer = wl_container_of(addon, buffer, addon);
  return buffer->effect_capture_valid && buffer->effect_capture_buffer != NULL;
}

void fx_framebuffer_destroy(struct fx_framebuffer* fx_buffer) {
  if (!fx_buffer) {
    wlr_log(WLR_ERROR, "Trying to destroy an already destroyed fx_framebuffer");
    return;
  }

  if (fx_buffer->blend_buffer != NULL) {
    struct wlr_buffer* blend_buffer = fx_buffer->blend_buffer->buffer;
    fx_buffer->blend_buffer->blend_parent = NULL;
    fx_buffer->blend_buffer = NULL;
    wlr_buffer_drop(blend_buffer);
  }
  if (fx_buffer->blend_parent != NULL) {
    fx_buffer->blend_parent->blend_buffer = NULL;
    fx_buffer->blend_parent = NULL;
  }
  if (fx_buffer->sdr_capture_buffer != NULL) {
    struct wlr_buffer* capture_buffer = fx_buffer->sdr_capture_buffer->buffer;
    fx_buffer->sdr_capture_buffer->sdr_capture_parent = NULL;
    fx_buffer->sdr_capture_buffer = NULL;
    wlr_buffer_drop(capture_buffer);
  }
  if (fx_buffer->sdr_capture_parent != NULL) {
    fx_buffer->sdr_capture_parent->sdr_capture_buffer = NULL;
    fx_buffer->sdr_capture_parent->sdr_capture_valid = false;
    fx_buffer->sdr_capture_parent = NULL;
  }
  fx_framebuffer_release_effect_capture(fx_buffer);
  if (fx_buffer->effect_capture_parent != NULL) {
    fx_buffer->effect_capture_parent->effect_capture_buffer = NULL;
    fx_buffer->effect_capture_parent->effect_capture_valid = false;
    fx_buffer->effect_capture_parent = NULL;
  }

  // Release the framebuffer
  wl_list_remove(&fx_buffer->link);
  wlr_addon_finish(&fx_buffer->addon);

  fx_renderer_delete_gl(fx_buffer->renderer, FX_GL_FRAMEBUFFER, fx_buffer->fbo);
  fx_renderer_delete_gl(fx_buffer->renderer, FX_GL_RENDERBUFFER, fx_buffer->rbo);
  fx_renderer_delete_gl(fx_buffer->renderer, FX_GL_TEXTURE, fx_buffer->tex);
  fx_renderer_delete_gl(fx_buffer->renderer, FX_GL_RENDERBUFFER, fx_buffer->sb);
  fx_renderer_delete_egl_image(fx_buffer->renderer, fx_buffer->image);
  fx_renderer_delete_gl(fx_buffer->renderer, FX_GL_TEXTURE, fx_buffer->shadow_tex);
  fx_buffer->renderer->shadow_bytes -= fx_buffer->shadow_bytes;

  free(fx_buffer);
}
