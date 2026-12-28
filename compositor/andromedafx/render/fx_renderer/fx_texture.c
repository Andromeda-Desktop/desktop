#define _GNU_SOURCE
#include "render/egl.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/fx_render_thread.h"
#include "render/pass.h"
#include "render/pixel_format.h"
#include "andromedafx/render/frame_stats.h"
#include "andromedafx/render/fx_renderer/fx_offscreen_buffers.h"
#include "andromedafx/render/fx_renderer/fx_renderer.h"

#include "util/time.h"
#include <assert.h>
#include <GLES3/gl3.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <i915_drm.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
#include <poll.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/interface.h>
#include <wlr/render/pass.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>
#include <xf86drm.h>
#if defined(__x86_64__)
#include <immintrin.h>
#endif

static const struct wlr_texture_impl texture_impl;

bool wlr_texture_is_fx(struct wlr_texture* wlr_texture) { return wlr_texture->impl == &texture_impl; }

// Never imports, so it never waits for the render thread: for callers outside a draw.
static struct fx_texture* texture_from_wlr(struct wlr_texture* wlr_texture) {
  assert(wlr_texture_is_fx(wlr_texture));
  struct fx_texture* texture = wl_container_of(wlr_texture, texture, wlr_texture);
  return texture;
}

struct fx_texture* fx_get_texture(struct wlr_texture* wlr_texture) {
  struct fx_texture* texture = texture_from_wlr(wlr_texture);
  struct fx_framebuffer* buffer = texture->buffer;
  if (buffer == NULL || buffer->owned) {
    return texture;
  }
  if (texture->tex != 0) {
    buffer->used_ms = get_current_time_msec();
    return texture;
  }
  // fx_renderer_trim_client_imports dropped the import: make it again in the context, keeping the caller's binding.
  struct wlr_egl_context prev_ctx;
  if (!fx_renderer_take_context(texture->fx_renderer) || !wlr_egl_make_current(texture->fx_renderer->egl, &prev_ctx)) {
    return texture;
  }
  GLint bound = 0;
  glGetIntegerv(
      texture->target == GL_TEXTURE_EXTERNAL_OES ? GL_TEXTURE_BINDING_EXTERNAL_OES : GL_TEXTURE_BINDING_2D, &bound
  );
  texture->tex = fx_framebuffer_get_texture(buffer);
  glBindTexture(texture->target, bound);
  wlr_egl_restore_context(&prev_ctx);
  return texture;
}

// Below this size the plain GL upload costs less than a staging buffer.
#define SHM_STAGING_MIN_BYTES (1 << 20)

// A compositor-owned linear buffer the GPU samples in place: a udmabuf over a
// sealed memfd. The CPU copies client damage into it, so the client buffer is
// released at once and no GPU upload blit runs.
struct shm_staging {
  struct wlr_buffer base;
  struct wlr_dmabuf_attributes dmabuf;
  uint8_t* map;
  size_t size;
  // The GPU does not snoop the CPU cache, and the udmabuf sync ioctl does not flush it on x86.
  bool flush;
  GLuint tex; // owned by the slot's framebuffer
  struct wl_list pool_link; // fx_renderer.shm_slot_pool while released, else empty
  int64_t released_ms;
};

static void shm_staging_destroy(struct wlr_buffer* buffer) {
  struct shm_staging* staging = wl_container_of(buffer, staging, base);
  wl_list_remove(&staging->pool_link);
  wlr_buffer_finish(buffer);
  munmap(staging->map, staging->size);
  close(staging->dmabuf.fd[0]);
  free(staging);
}

static bool shm_staging_get_dmabuf(struct wlr_buffer* buffer, struct wlr_dmabuf_attributes* attribs) {
  struct shm_staging* staging = wl_container_of(buffer, staging, base);
  *attribs = staging->dmabuf;
  return true;
}

static const struct wlr_buffer_impl shm_staging_impl = {
    .destroy = shm_staging_destroy,
    .get_dmabuf = shm_staging_get_dmabuf,
};

// Opens /dev/udmabuf for one slot; -1 when the session has no access (logged once).
static int udmabuf_open(void) {
  static bool logged = false;
  const int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  if (dev < 0 && !logged) {
    wlr_log(WLR_INFO, "Uploading shm buffers through GL: /dev/udmabuf: %s", strerror(errno));
    logged = true;
  }
  return dev;
}

// Only i915 with a shared LLC is known to read CPU-cached pages coherently.
static bool gpu_snoops_cpu_cache(struct fx_renderer* renderer) {
  const int fd = wlr_renderer_get_drm_fd(&renderer->wlr_renderer);
  drmVersion* version = fd >= 0 ? drmGetVersion(fd) : NULL;
  int has_llc = 0;
  if (version != NULL && strcmp(version->name, "i915") == 0) {
    struct drm_i915_getparam param = {.param = I915_PARAM_HAS_LLC, .value = &has_llc};
    if (drmIoctl(fd, DRM_IOCTL_I915_GETPARAM, &param) != 0) {
      has_llc = 0;
    }
  }
  drmFreeVersion(version);
  return has_llc != 0;
}

#if defined(__x86_64__)
// Copies whole cache lines and returns their length. dst starts one.
__attribute__((target("avx2"))) static size_t stream_lines_avx2(uint8_t* dst, const uint8_t* src, size_t len) {
  size_t done = 0;
  for (; len - done >= 64; done += 64) {
    const __m256i a = _mm256_loadu_si256((const __m256i*)(src + done));
    const __m256i b = _mm256_loadu_si256((const __m256i*)(src + done + 32));
    _mm256_stream_si256((__m256i*)(dst + done), a);
    _mm256_stream_si256((__m256i*)(dst + done + 32), b);
  }
  return done;
}

// Non-temporal stores leave no dirty line in the CPU cache (as Linux memcpy_flushcache), so no flush pass follows.
// Pixels are 4 bytes, so dst and len are multiples of 4.
static void copy_uncached(uint8_t* dst, const uint8_t* src, size_t len) {
  while (len >= 4 && ((uintptr_t)dst & 63) != 0) {
    int v;
    memcpy(&v, src, 4);
    _mm_stream_si32((int*)dst, v);
    dst += 4, src += 4, len -= 4;
  }
  if (__builtin_cpu_supports("avx2")) {
    const size_t done = stream_lines_avx2(dst, src, len);
    dst += done, src += done, len -= done;
  }
  for (; len >= 64; dst += 64, src += 64, len -= 64) {
    const __m128i a = _mm_loadu_si128((const __m128i*)src);
    const __m128i b = _mm_loadu_si128((const __m128i*)(src + 16));
    const __m128i c = _mm_loadu_si128((const __m128i*)(src + 32));
    const __m128i d = _mm_loadu_si128((const __m128i*)(src + 48));
    _mm_stream_si128((__m128i*)dst, a);
    _mm_stream_si128((__m128i*)(dst + 16), b);
    _mm_stream_si128((__m128i*)(dst + 32), c);
    _mm_stream_si128((__m128i*)(dst + 48), d);
  }
  for (; len >= 16; dst += 16, src += 16, len -= 16) {
    _mm_stream_si128((__m128i*)dst, _mm_loadu_si128((const __m128i*)src));
  }
  for (; len >= 4; dst += 4, src += 4, len -= 4) {
    int v;
    memcpy(&v, src, 4);
    _mm_stream_si32((int*)dst, v);
  }
}
#endif

static bool shm_slot_busy(struct wlr_buffer* slot);

// Takes a warm pooled slot or allocates one staging slot and its GL texture; needs the EGL context current.
static struct wlr_buffer* shm_slot_create(struct fx_renderer* renderer, uint32_t format, int width, int height,
                                          GLuint* tex) {
  struct shm_staging* pooled;
  wl_list_for_each(pooled, &renderer->shm_slot_pool, pool_link) {
    if (pooled->dmabuf.format == format && pooled->base.width == width && pooled->base.height == height
        && pooled->base.n_locks == 0 && !shm_slot_busy(&pooled->base)) {
      wl_list_remove(&pooled->pool_link);
      wl_list_init(&pooled->pool_link);
      *tex = pooled->tex;
      return &pooled->base;
    }
  }
  const int dev = udmabuf_open();
  if (dev < 0) {
    return NULL;
  }
  // 256-byte pitch alignment satisfies the linear sampling rules of Intel and AMD.
  const uint32_t stride = ((uint32_t)width * 4 + 255) & ~255u;
  const size_t page = sysconf(_SC_PAGESIZE);
  const size_t size = ((size_t)stride * height + page - 1) & ~(page - 1);
  const int memfd = memfd_create("andromeda-shm-staging", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (memfd < 0) {
    close(dev);
    return NULL;
  }
  int fd = -1;
  void* map = MAP_FAILED;
  if (ftruncate(memfd, size) == 0 && fcntl(memfd, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
    map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
  }
  if (map != MAP_FAILED) {
    struct udmabuf_create create = {.memfd = memfd, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = 0, .size = size};
    fd = ioctl(dev, UDMABUF_CREATE, &create);
  }
  close(dev);
  close(memfd);
  struct shm_staging* staging = fd >= 0 ? calloc(1, sizeof(*staging)) : NULL;
  if (staging == NULL) {
    if (fd >= 0) {
      close(fd);
    }
    if (map != MAP_FAILED) {
      munmap(map, size);
    }
    return NULL;
  }
  wlr_buffer_init(&staging->base, &shm_staging_impl, width, height);
  wl_list_init(&staging->pool_link);
  staging->map = map;
  staging->size = size;
  staging->flush = !gpu_snoops_cpu_cache(renderer);
  staging->dmabuf = (struct wlr_dmabuf_attributes){
      .width = width,
      .height = height,
      .format = format,
      .modifier = DRM_FORMAT_MOD_LINEAR,
      .n_planes = 1,
      .offset = {0},
      .stride = {stride},
      .fd = {fd, -1, -1, -1},
  };
  struct fx_framebuffer* framebuffer = fx_framebuffer_get_or_create(renderer, &staging->base);
  if (framebuffer != NULL) {
    framebuffer->staging = true;
  }
  *tex = framebuffer != NULL && !framebuffer->external_only ? fx_framebuffer_get_texture(framebuffer) : 0;
  if (*tex == 0) {
    wlr_buffer_drop(&staging->base);
    return NULL;
  }
  staging->tex = *tex;
  return &staging->base;
}

// A texture lets go of a slot: it waits warm in the pool for the next texture of its size.
static void shm_slot_release(struct fx_renderer* renderer, struct wlr_buffer* slot) {
  struct shm_staging* staging = wl_container_of(slot, staging, base);
  staging->released_ms = get_current_time_msec();
  wl_list_insert(&renderer->shm_slot_pool, &staging->pool_link);
  if (wl_list_length(&renderer->shm_slot_pool) > FX_SHM_POOL_MAX) {
    struct shm_staging* oldest = wl_container_of(renderer->shm_slot_pool.prev, oldest, pool_link);
    wl_list_remove(&oldest->pool_link);
    wl_list_init(&oldest->pool_link);
    wlr_buffer_drop(&oldest->base);
  }
}

void fx_renderer_drain_shm_pool(struct fx_renderer* renderer) {
  struct shm_staging *staging, *tmp;
  wl_list_for_each_safe(staging, tmp, &renderer->shm_slot_pool, pool_link) {
    wl_list_remove(&staging->pool_link);
    wl_list_init(&staging->pool_link);
    wlr_buffer_drop(&staging->base);
  }
}

// True while a GPU job still reads or writes the slot; writing it then would block in the sync ioctl.
static bool shm_slot_busy(struct wlr_buffer* slot) {
  struct shm_staging* staging = wl_container_of(slot, staging, base);
  struct pollfd pfd = {.fd = staging->dmabuf.fd[0], .events = POLLOUT};
  return poll(&pfd, 1, 0) != 1 || !(pfd.revents & POLLOUT);
}

#if defined(__x86_64__)
// Whether a copy of this many bytes should bypass the CPU cache: one that does not fit it with its source would first
// read the old pixels from memory. 16-byte stores are too slow to gain from that.
static bool shm_copy_streams(struct fx_renderer* renderer, size_t bytes) {
  if (renderer->shm_stream_min_bytes == 0) {
    const long cache = sysconf(_SC_LEVEL3_CACHE_SIZE);
    renderer->shm_stream_min_bytes = cache > 0 ? (size_t)cache / 2 : 4 << 20;
  }
  return bytes >= renderer->shm_stream_min_bytes && __builtin_cpu_supports("avx2");
}

static size_t region_bytes(const pixman_region32_t* region) {
  int rects_len = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(region, &rects_len);
  size_t pixels = 0;
  for (int i = 0; i < rects_len; i++) {
    pixels += (size_t)(rects[i].x2 - rects[i].x1) * (size_t)(rects[i].y2 - rects[i].y1);
  }
  return pixels * 4;
}
#endif

// Copies `region` of the client pixels into a staging slot the GPU no longer uses.
static void shm_slot_write(
    struct fx_renderer* renderer, struct wlr_buffer* slot, const pixman_region32_t* region, const uint8_t* data,
    size_t src_stride
) {
  struct shm_staging* staging = wl_container_of(slot, staging, base);
  const size_t dst_stride = staging->dmabuf.stride[0];
  struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
  int ret;
  do {
    ret = ioctl(staging->dmabuf.fd[0], DMA_BUF_IOCTL_SYNC, &sync);
  } while (ret != 0 && (errno == EINTR || errno == EAGAIN));
#if defined(__x86_64__)
  const bool stream = staging->flush || shm_copy_streams(renderer, region_bytes(region));
#endif
  int rects_len = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(region, &rects_len);
  for (int i = 0; i < rects_len; i++) {
    const size_t x = (size_t)rects[i].x1 * 4;
    const size_t len = (size_t)(rects[i].x2 - rects[i].x1) * 4;
    fx_frame_stats_add_shm_copy((uint64_t)(rects[i].x2 - rects[i].x1) * (uint64_t)(rects[i].y2 - rects[i].y1));
    for (int y = rects[i].y1; y < rects[i].y2; y++) {
#if defined(__x86_64__)
      if (stream) {
        copy_uncached(staging->map + y * dst_stride + x, data + y * src_stride + x, len);
        continue;
      }
#endif
      memcpy(staging->map + y * dst_stride + x, data + y * src_stride + x, len);
    }
  }
#if defined(__x86_64__)
  if (stream) {
    _mm_sfence();
  }
#endif
  sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
  ioctl(staging->dmabuf.fd[0], DMA_BUF_IOCTL_SYNC, &sync);
}

// Slot pressure under scanout: slots added after the first, and writes into the
// slot the last frame used because every other slot was locked or missing.
static struct {
  uint64_t created, in_place, logged_created, logged_in_place;
  int64_t last_log_ms;
} slot_stats;

static void slot_stats_log(void) {
  if (slot_stats.created == slot_stats.logged_created && slot_stats.in_place == slot_stats.logged_in_place) {
    return;
  }
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  const int64_t ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
  if (ms - slot_stats.last_log_ms < 1000) {
    return;
  }
  slot_stats.last_log_ms = ms;
  // New slots are normal growth; an in-place write is the pressure this log exists for.
  const bool pressure = slot_stats.in_place != slot_stats.logged_in_place;
  slot_stats.logged_created = slot_stats.created;
  slot_stats.logged_in_place = slot_stats.in_place;
  wlr_log(pressure ? WLR_INFO : WLR_DEBUG, "shm staging: %llu slots created, %llu in-place writes",
          (unsigned long long)slot_stats.created, (unsigned long long)slot_stats.in_place);
}

// Writes the stale pixels of a slot nothing reads; false when only the current slot is left and the GPU reads it.
static bool shm_texture_write(struct fx_texture* texture, int width, int height, const uint8_t* data, size_t stride) {
  int count = 0;
  while (count < FX_SHM_SLOTS && texture->slots[count] != NULL) {
    ++count;
  }
  int next = -1;
  for (int i = 1; i < count && next < 0; ++i) {
    const int candidate = (texture->slot + i) % count;
    if (texture->slots[candidate]->n_locks == 0 && !shm_slot_busy(texture->slots[candidate])) {
      next = candidate;
    }
  }
  const bool idle = count == 1 && texture->slots[0]->n_locks == 0
      && get_current_time_msec() - texture->slot_written_ms >= FX_SHM_SLOT_IDLE_MS
      && !shm_slot_busy(texture->slots[0]);
  if (next < 0 && !idle && count < FX_SHM_SLOTS && !texture->slot_failed) {
    struct wlr_egl_context prev_ctx;
    wlr_egl_make_current(texture->fx_renderer->egl, &prev_ctx);
    texture->slots[count] =
        shm_slot_create(texture->fx_renderer, texture->drm_format, width, height, &texture->slot_tex[count]);
    wlr_egl_restore_context(&prev_ctx);
    texture->slot_failed = texture->slots[count] == NULL;
    if (!texture->slot_failed) {
      pixman_region32_init_rect(&texture->slot_stale[count], 0, 0, width, height);
      next = count;
      ++slot_stats.created;
    }
  }
  if (next < 0) {
    if (shm_slot_busy(texture->slots[texture->slot])) {
      return false;
    }
    ++slot_stats.in_place;
  }
  slot_stats_log();
  if (next >= 0) {
    texture->slot = next;
    texture->tex = texture->slot_tex[next];
    // read_pixels attached the old slot's texture to this framebuffer.
    if (texture->fbo != 0) {
      struct wlr_egl_context prev_ctx;
      wlr_egl_make_current(texture->fx_renderer->egl, &prev_ctx);
      glDeleteFramebuffers(1, &texture->fbo);
      wlr_egl_restore_context(&prev_ctx);
      texture->fbo = 0;
    }
  }
  shm_slot_write(texture->fx_renderer, texture->slots[texture->slot], &texture->slot_stale[texture->slot], data, stride);
  pixman_region32_clear(&texture->slot_stale[texture->slot]);
  texture->slot_written_ms = get_current_time_msec();
  return true;
}

static bool fx_texture_update_from_buffer(
    struct wlr_texture* wlr_texture, struct wlr_buffer* buffer, const pixman_region32_t* damage
) {
  struct fx_texture* texture = texture_from_wlr(wlr_texture);

  // false makes wlr_client_buffer create a new texture; a texture with slots takes the update and writes it later.
  const bool home = fx_renderer_context_home(&texture->fx_renderer->wlr_renderer);
  if (texture->drm_format == DRM_FORMAT_INVALID || texture->pending_upload != NULL
      || (!home && texture->slots[0] == NULL)) {
    return false;
  }

  void* data;
  uint32_t format;
  size_t stride;
  if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
    return false;
  }

  if (format != texture->drm_format) {
    wlr_buffer_end_data_ptr_access(buffer);
    return false;
  }

  const struct fx_pixel_format* fmt = get_fx_format_from_drm(texture->drm_format);
  assert(fmt);

  const struct wlr_pixel_format_info* drm_fmt = drm_get_pixel_format_info(texture->drm_format);
  assert(drm_fmt);
  if (pixel_format_info_pixels_per_block(drm_fmt) != 1) {
    wlr_buffer_end_data_ptr_access(buffer);
    wlr_log(WLR_ERROR, "Cannot update texture: block formats are not supported");
    return false;
  }

  if (!pixel_format_info_check_stride(drm_fmt, stride, buffer->width)) {
    wlr_buffer_end_data_ptr_access(buffer);
    return false;
  }

  if (texture->slots[0] != NULL) {
    for (int i = 0; i < FX_SHM_SLOTS && texture->slots[i] != NULL; ++i) {
      pixman_region32_union(&texture->slot_stale[i], &texture->slot_stale[i], damage);
    }
    if (!home) {
      wlr_buffer_end_data_ptr_access(buffer);
      // The newest frame stays locked and replaces an older one: the stale regions hold the damage of all of them.
      struct wlr_buffer* pinned = wlr_buffer_lock(buffer);
      if (texture->pending_update != NULL) {
        wlr_buffer_unlock(texture->pending_update);
      } else {
        wl_list_insert(texture->fx_renderer->pending_textures.prev, &texture->pending_link);
      }
      texture->pending_update = pinned;
      return true;
    }
    if (texture->pending_update != NULL) {
      wl_list_remove(&texture->pending_link);
      wlr_buffer_unlock(texture->pending_update);
      texture->pending_update = NULL;
    }
    const bool written = shm_texture_write(texture, buffer->width, buffer->height, data, stride);
    wlr_buffer_end_data_ptr_access(buffer);
    return written;
  }

  struct wlr_egl_context prev_ctx;
  wlr_egl_make_current(texture->fx_renderer->egl, &prev_ctx);

  push_fx_debug(texture->fx_renderer);

  glBindTexture(GL_TEXTURE_2D, texture->tex);

  int rects_len = 0;
  pixman_box32_t* rects = pixman_region32_rectangles(damage, &rects_len);

  for (int i = 0; i < rects_len; i++) {
    pixman_box32_t rect = rects[i];

    glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, stride / drm_fmt->bytes_per_block);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS_EXT, rect.x1);
    glPixelStorei(GL_UNPACK_SKIP_ROWS_EXT, rect.y1);

    int width = rect.x2 - rect.x1;
    int height = rect.y2 - rect.y1;
    glTexSubImage2D(
        GL_TEXTURE_2D, 0, rect.x1, rect.y1, width, height, fmt->gl_format,
        fx_resolve_gl_type(texture->fx_renderer, fmt->gl_type), data
    );
  }

  glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 0);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS_EXT, 0);
  glPixelStorei(GL_UNPACK_SKIP_ROWS_EXT, 0);

  glBindTexture(GL_TEXTURE_2D, 0);

  pop_fx_debug(texture->fx_renderer);

  wlr_egl_restore_context(&prev_ctx);

  wlr_buffer_end_data_ptr_access(buffer);

  return true;
}

void fx_texture_destroy(struct fx_texture* texture) {
  struct fx_offscreen_buffers* fbos;
  wl_list_for_each(fbos, &texture->fx_renderer->offscreen_buffers, link) {
    if (fbos->optimized_source_copy == texture) {
      fbos->optimized_source_copy = NULL;
    }
  }
  wl_list_remove(&texture->link);
  if (texture->pending_upload != NULL) {
    wl_list_remove(&texture->pending_link);
    wlr_buffer_unlock(texture->pending_upload);
  }
  if (texture->pending_update != NULL) {
    wl_list_remove(&texture->pending_link);
    wlr_buffer_unlock(texture->pending_update);
  }
  if (texture->buffer != NULL) {
    if (texture->locked_buffer->n_locks == 1) {
      fx_framebuffer_drop_shadow(texture->buffer);
    }
    wlr_buffer_unlock(texture->locked_buffer);
  } else if (texture->slots[0] != NULL) {
    fx_renderer_delete_gl(texture->fx_renderer, FX_GL_FRAMEBUFFER, texture->fbo);
    // The slot framebuffers own the GL textures.
    for (int i = 0; i < FX_SHM_SLOTS && texture->slots[i] != NULL; ++i) {
      shm_slot_release(texture->fx_renderer, texture->slots[i]);
      pixman_region32_fini(&texture->slot_stale[i]);
    }
  } else {
    fx_renderer_delete_gl(texture->fx_renderer, FX_GL_TEXTURE, texture->tex);
    fx_renderer_delete_gl(texture->fx_renderer, FX_GL_FRAMEBUFFER, texture->fbo);
    texture->fx_renderer->shadow_bytes -= texture->shadow_bytes;
  }

  free(texture);
}

static bool fx_texture_bind(struct fx_texture* texture) {
  if (texture->fbo) {
    glBindFramebuffer(GL_FRAMEBUFFER, texture->fbo);
  } else if (texture->buffer) {
    if (texture->buffer->external_only) {
      return false;
    }

    GLuint fbo = fx_framebuffer_get_fbo(texture->buffer);
    if (!fbo) {
      return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  } else {
    glGenFramebuffers(1, &texture->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, texture->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture->target, texture->tex, 0);

    GLenum fb_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (fb_status != GL_FRAMEBUFFER_COMPLETE) {
      wlr_log(WLR_ERROR, "Failed to create FBO");
      glDeleteFramebuffers(1, &texture->fbo);
      texture->fbo = 0;

      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      return false;
    }
  }

  return true;
}

// pack_buffer 0: reads into options->data after the GPU finished. Otherwise records a read into pack_buffer at offset
// 0 with options->stride the tight row size; the context must be Home.
static bool
read_pixels(struct fx_texture* texture, const struct wlr_texture_read_pixels_options* options, GLuint pack_buffer) {
  struct wlr_texture* wlr_texture = &texture->wlr_texture;

  struct wlr_box src;
  wlr_texture_read_pixels_options_get_src_box(options, wlr_texture, &src);

  const struct fx_pixel_format* fmt = get_fx_format_from_drm(options->format);
  if (fmt == NULL) {
    wlr_log(WLR_ERROR, "Cannot read pixels: unsupported pixel format 0x%" PRIX32, options->format);
    return false;
  }

  if (fmt->gl_format == GL_BGRA_EXT && !texture->fx_renderer->exts.EXT_read_format_bgra) {
    wlr_log(WLR_ERROR, "Cannot read pixels: missing GL_EXT_read_format_bgra extension");
    return false;
  }

  const struct wlr_pixel_format_info* drm_fmt = drm_get_pixel_format_info(fmt->drm_format);
  assert(drm_fmt);
  if (pixel_format_info_pixels_per_block(drm_fmt) != 1) {
    wlr_log(WLR_ERROR, "Cannot read pixels: block formats are not supported");
    return false;
  }

  const bool ready = pack_buffer != 0 ? fx_renderer_context_home(&texture->fx_renderer->wlr_renderer)
                                      : fx_renderer_take_context(texture->fx_renderer);
  struct wlr_egl_context prev_ctx;
  if (!ready || !wlr_egl_make_current(texture->fx_renderer->egl, &prev_ctx)) {
    return false;
  }
  push_fx_debug(texture->fx_renderer);

  bool ok = false;
  if (!fx_texture_bind(texture)) {
    goto out;
  }

  const GLenum read_gl_type = fx_resolve_gl_type(texture->fx_renderer, fmt->gl_type);

  if (!is_fx_pixel_format_supported(texture->fx_renderer, fmt)) {
    GLint read_format = 0, read_type = 0;
    glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &read_format);
    glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &read_type);
    // Readback can support a format without its texture-upload extension.
    if (read_format != fmt->gl_format || (GLenum)read_type != read_gl_type) {
      wlr_log(WLR_ERROR, "Cannot read pixels: unsupported pixel format 0x%" PRIX32, options->format);
      goto out;
    }
  }

  if (pack_buffer == 0) {
    // Make sure any pending drawing is finished before we try to read it
    glFinish();
  }

  glGetError(); // Clear the error flag

  unsigned char* p = pack_buffer != 0 ? NULL : wlr_texture_read_pixel_options_get_data(options);

  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  uint32_t pack_stride = pixel_format_info_min_stride(drm_fmt, src.width);
  if (pack_buffer != 0) {
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pack_buffer);
    glReadPixels(src.x, src.y, src.width, src.height, fmt->gl_format, read_gl_type, NULL);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  } else if (pack_stride == options->stride && options->dst_x == 0) {
    // Under these particular conditions, we can read the pixels with only
    // one glReadPixels call

    glReadPixels(src.x, src.y, src.width, src.height, fmt->gl_format, read_gl_type, p);
  } else {
    // Unfortunately GLES2 doesn't support GL_PACK_ROW_LENGTH, so we have to read
    // the lines out row by row
    for (int32_t i = 0; i < src.height; ++i) {
      uint32_t y = src.y + i;
      glReadPixels(src.x, y, src.width, 1, fmt->gl_format, read_gl_type, p + i * options->stride);
    }
  }

  ok = glGetError() == GL_NO_ERROR;
out:
  pop_fx_debug(texture->fx_renderer);
  wlr_egl_restore_context(&prev_ctx);
  return ok;
}

static bool
fx_texture_read_pixels(struct wlr_texture* wlr_texture, const struct wlr_texture_read_pixels_options* options) {
  return read_pixels(fx_get_texture(wlr_texture), options, 0);
}

// Pixels read into a pack buffer by GPU work that runs with the next render-thread job.
struct fx_readback {
  struct wlr_texture_readback base;
  struct fx_renderer* renderer;
  GLuint pack_buffer;
  int width, height;
  uint32_t row_bytes;
};

static bool fx_readback_finish(struct wlr_texture_readback* base, const struct wlr_texture_read_pixels_options* options) {
  struct fx_readback* readback = wl_container_of(base, readback, base);
  struct wlr_egl_context prev_ctx;
  if (!fx_renderer_context_home(&readback->renderer->wlr_renderer)
      || !wlr_egl_make_current(readback->renderer->egl, &prev_ctx)) {
    return false;
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, readback->pack_buffer);
  const uint8_t* src = glMapBufferRange(
      GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)readback->row_bytes * readback->height, GL_MAP_READ_BIT
  );
  if (src != NULL) {
    uint8_t* dst = wlr_texture_read_pixel_options_get_data(options);
    for (int y = 0; y < readback->height; ++y) {
      memcpy(dst + (size_t)y * options->stride, src + (size_t)y * readback->row_bytes, readback->row_bytes);
    }
    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  wlr_egl_restore_context(&prev_ctx);
  return src != NULL;
}

static void fx_readback_destroy(struct wlr_texture_readback* base) {
  struct fx_readback* readback = wl_container_of(base, readback, base);
  fx_renderer_delete_gl(readback->renderer, FX_GL_BUFFER, readback->pack_buffer);
  free(readback);
}

static const struct wlr_texture_readback_impl readback_impl = {
    .finish = fx_readback_finish,
    .destroy = fx_readback_destroy,
};

static struct wlr_texture_readback*
fx_texture_readback_begin(struct wlr_texture* wlr_texture, const struct wlr_box* src_box, uint32_t format) {
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  struct fx_renderer* renderer = texture->fx_renderer;
  const struct wlr_pixel_format_info* drm_fmt = drm_get_pixel_format_info(format);
  if (drm_fmt == NULL || !fx_renderer_context_home(&renderer->wlr_renderer)) {
    return NULL;
  }
  struct wlr_box src = {0};
  if (src_box != NULL && !wlr_box_empty(src_box)) {
    src = *src_box;
  } else {
    src = (struct wlr_box){.width = wlr_texture->width, .height = wlr_texture->height};
  }
  struct fx_readback* readback = calloc(1, sizeof(*readback));
  if (readback == NULL) {
    return NULL;
  }
  readback->base.impl = &readback_impl;
  readback->renderer = renderer;
  readback->width = src.width;
  readback->height = src.height;
  readback->row_bytes = pixel_format_info_min_stride(drm_fmt, src.width);

  struct wlr_egl_context prev_ctx;
  if (!wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    free(readback);
    return NULL;
  }
  glGenBuffers(1, &readback->pack_buffer);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, readback->pack_buffer);
  glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)readback->row_bytes * src.height, NULL, GL_STREAM_READ);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  wlr_egl_restore_context(&prev_ctx);

  const struct wlr_texture_read_pixels_options options = {
      .format = format,
      .stride = readback->row_bytes,
      .src_box = src,
  };
  if (!read_pixels(texture, &options, readback->pack_buffer)) {
    fx_readback_destroy(&readback->base);
    return NULL;
  }
  if (renderer->render_thread != NULL) {
    fx_render_thread_queue(renderer->render_thread, &(struct fx_submit_op){.kind = FX_SUBMIT_FINISH});
  }
  return &readback->base;
}

static uint32_t fx_texture_preferred_read_format(struct wlr_texture* wlr_texture) {
  struct fx_texture* texture = texture_from_wlr(wlr_texture);

  // GLES2 can always read a framebuffer back as GL_RGBA/GL_UNSIGNED_BYTE, and
  // as GL_BGRA_EXT with EXT_read_format_bgra. Capture clients are commonly
  // written against the BGRA byte order, but drivers report GL_RGBA for 8-bit
  // targets without a real alpha channel (Mesa does for XRGB8888), so 8-bit
  // readback publishes the BGRA order whenever the driver can read it.
  // Packed 24-bit RGB (the NVIDIA proprietary driver reports GL_RGB for opaque
  // targets) has rows that are not 4-byte aligned, which clients assuming a
  // 4-byte pixel turn into a stride wl_shm rejects, so it is read as 32-bit.
  bool bgra = texture->fx_renderer->exts.EXT_read_format_bgra;
  // Shared-memory capture is the portable SDR path. Keep packed 10-bit
  // framebuffers intact for rendering and DMA-BUF, but publish an 8-bit format
  // that glReadPixels can produce through normalized depth conversion.
  if (texture->buffer != NULL) {
    switch (texture->buffer->drm_format) {
    case DRM_FORMAT_XRGB2101010:
    case DRM_FORMAT_XBGR2101010:
      return bgra ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_XBGR8888;
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_ABGR2101010:
      return bgra ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_ABGR8888;
    }
  }

  // A capture asks at request time, so this never waits for the render thread or re-imports a trimmed buffer; wlroots
  // keeps an output capture source's first answer until the next mode change, so it is never INVALID either: while the
  // context is away it answers what the GL query gives for 8-bit targets on Mesa.
  const bool shadow = texture->shadow_bytes > 0;
  const bool trimmed = shadow || (texture->buffer != NULL && !texture->buffer->owned && texture->tex == 0);
  if (trimmed || !fx_renderer_context_home(&texture->fx_renderer->wlr_renderer)) {
    // A shadow is RGBA whatever its buffer was: it answers what the buffer did.
    const bool alpha = (shadow || texture->buffer != NULL) && texture->has_alpha;
    return alpha ? (bgra ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_ABGR8888)
                 : (bgra ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_XBGR8888);
  }

  uint32_t fmt = DRM_FORMAT_INVALID;
  struct wlr_egl_context prev_ctx;
  if (!wlr_egl_make_current(texture->fx_renderer->egl, &prev_ctx)) {
    return fmt;
  }
  push_fx_debug(texture->fx_renderer);

  if (!fx_texture_bind(texture)) {
    pop_fx_debug(texture->fx_renderer);
    goto out;
  }

  GLint gl_format = -1, gl_type = -1, alpha_size = -1;
  glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &gl_format);
  glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &gl_type);
  glGetIntegerv(GL_ALPHA_BITS, &alpha_size);

  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  pop_fx_debug(texture->fx_renderer);

  const struct fx_pixel_format* pix_fmt = get_fx_format_from_gl(gl_format, gl_type, alpha_size > 0);
  switch (pix_fmt != NULL ? pix_fmt->drm_format : DRM_FORMAT_INVALID) {
  case DRM_FORMAT_ABGR8888:
    fmt = bgra ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_ABGR8888;
    break;
  case DRM_FORMAT_XBGR8888:
  case DRM_FORMAT_BGR888:
  case DRM_FORMAT_INVALID:
    fmt = bgra ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_XBGR8888;
    break;
  default:
    fmt = pix_fmt->drm_format;
    break;
  }

out:
  wlr_egl_restore_context(&prev_ctx);
  return fmt;
}

static void texture_handle_buffer_destroy(struct wlr_texture* wlr_texture) {
  fx_texture_destroy(texture_from_wlr(wlr_texture));
}

static const struct wlr_texture_impl texture_impl = {
    .update_from_buffer = fx_texture_update_from_buffer,
    .read_pixels = fx_texture_read_pixels,
    .preferred_read_format = fx_texture_preferred_read_format,
    .readback_begin = fx_texture_readback_begin,
    .destroy = texture_handle_buffer_destroy,
};

static struct fx_texture* fx_texture_create(struct fx_renderer* renderer, uint32_t width, uint32_t height) {
  struct fx_texture* texture = calloc(1, sizeof(struct fx_texture));
  if (texture == NULL) {
    wlr_log_errno(WLR_ERROR, "Allocation failed");
    return NULL;
  }
  wlr_texture_init(&texture->wlr_texture, &renderer->wlr_renderer, &texture_impl, width, height);
  texture->fx_renderer = renderer;
  wl_list_insert(&renderer->textures, &texture->link);
  return texture;
}

static struct wlr_texture* fx_texture_from_pixels(
    struct wlr_renderer* wlr_renderer, uint32_t drm_format, uint32_t stride, uint32_t width, uint32_t height,
    const void* data
) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);

  const struct fx_pixel_format* fmt = get_fx_format_from_drm(drm_format);
  if (fmt == NULL) {
    wlr_log(WLR_ERROR, "Unsupported pixel format 0x%" PRIX32, drm_format);
    return NULL;
  }

  const struct wlr_pixel_format_info* drm_fmt = drm_get_pixel_format_info(drm_format);
  assert(drm_fmt);
  if (pixel_format_info_pixels_per_block(drm_fmt) != 1) {
    wlr_log(WLR_ERROR, "Cannot upload texture: block formats are not supported");
    return NULL;
  }

  if (!pixel_format_info_check_stride(drm_fmt, stride, width)) {
    return NULL;
  }

  struct fx_texture* texture = fx_texture_create(renderer, width, height);
  if (texture == NULL) {
    return NULL;
  }
  texture->target = GL_TEXTURE_2D;
  texture->has_alpha = pixel_format_has_alpha(fmt->drm_format);
  texture->drm_format = fmt->drm_format;

  GLint internal_format = fx_resolve_internal_format(renderer, fmt);

  struct wlr_egl_context prev_ctx;
  wlr_egl_make_current(renderer->egl, &prev_ctx);

  push_fx_debug(renderer);

  glGenTextures(1, &texture->tex);
  glBindTexture(GL_TEXTURE_2D, texture->tex);

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, stride / drm_fmt->bytes_per_block);
  glTexImage2D(
      GL_TEXTURE_2D, 0, internal_format, width, height, 0, fmt->gl_format, fx_resolve_gl_type(renderer, fmt->gl_type),
      data
  );
  glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 0);

  glBindTexture(GL_TEXTURE_2D, 0);

  pop_fx_debug(renderer);

  wlr_egl_restore_context(&prev_ctx);

  return &texture->wlr_texture;
}

static struct wlr_texture* fx_texture_from_framebuffer(
    struct fx_renderer* renderer, struct fx_framebuffer* buffer, struct wlr_buffer* locked_buffer
) {
  if (!renderer->procs.glEGLImageTargetTexture2DOES) {
    return NULL;
  }

  struct fx_texture* texture = fx_texture_create(renderer, buffer->buffer->width, buffer->buffer->height);
  if (texture == NULL) {
    return NULL;
  }
  texture->target = buffer->external_only ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
  texture->buffer = buffer;
  texture->drm_format = DRM_FORMAT_INVALID; // texture can't be written anyways
  texture->has_alpha = pixel_format_has_alpha(buffer->drm_format);

  struct wlr_egl_context prev_ctx;
  wlr_egl_make_current(renderer->egl, &prev_ctx);
  push_fx_debug(texture->fx_renderer);

  const GLuint tex = fx_framebuffer_get_texture(buffer);

  pop_fx_debug(texture->fx_renderer);
  wlr_egl_restore_context(&prev_ctx);

  if (tex == 0) {
    wl_list_remove(&texture->link);
    free(texture);
    return NULL;
  }
  texture->tex = tex;
  texture->locked_buffer = wlr_buffer_lock(locked_buffer);
  return &texture->wlr_texture;
}

bool fx_framebuffer_copy(
    struct fx_framebuffer* target, struct fx_framebuffer* source, enum wlr_color_transfer_function transfer_function,
    enum wlr_color_transfer_function target_tf
) {
  struct fx_renderer* renderer = target->renderer;
  struct wlr_texture* texture = fx_texture_from_framebuffer(renderer, source, source->buffer);
  if (texture == NULL) {
    return false;
  }

  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(&renderer->wlr_renderer, target->buffer, NULL);
  if (pass == NULL) {
    wlr_texture_destroy(texture);
    return false;
  }
  // The target is ours and only this context reads it.
  fx_get_render_pass(pass)->implicit_sync_target = false;
  fx_get_render_pass(pass)->sdr_tf = target_tf;

  struct wlr_box box = {
      .width = target->buffer->width,
      .height = target->buffer->height,
  };
  wlr_render_pass_add_texture(
      pass,
      &(struct wlr_render_texture_options){
          .texture = texture,
          .dst_box = box,
          .filter_mode = WLR_SCALE_FILTER_NEAREST,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          .transfer_function = transfer_function,
      }
  );
  bool ok = wlr_render_pass_submit(pass);
  wlr_texture_destroy(texture);
  return ok;
}

static bool update_sdr_capture_buffer(struct fx_framebuffer* output_buffer) {
  struct fx_offscreen_buffers* output_buffers = output_buffer->output_buffers;
  struct fx_framebuffer* blend_buffer = output_buffer->blend_buffer;
  struct fx_framebuffer** capture_buffer = &output_buffer->sdr_capture_buffer;
  if (output_buffers != NULL) {
    if (output_buffer->output_generation != 0
        && output_buffers->sdr_capture_generation == output_buffer->output_generation
        && output_buffers->sdr_capture_buffer != NULL
        && output_buffers->sdr_capture_buffer->buffer->width == output_buffer->buffer->width
        && output_buffers->sdr_capture_buffer->buffer->height == output_buffer->buffer->height
        && output_buffers->sdr_capture_buffer->drm_format == output_buffer->drm_format) {
      return true;
    }
    if (!output_buffers->blend_valid || output_buffer->output_generation != output_buffers->blend_generation) {
      return false;
    }
    blend_buffer = output_buffers->blend_buffer;
    capture_buffer = &output_buffers->sdr_capture_buffer;
  } else if (output_buffer->sdr_capture_valid) {
    return true;
  }
  if (blend_buffer == NULL) {
    return false;
  }
  if (*capture_buffer != NULL && (*capture_buffer)->buffer->n_locks > 0) {
    wlr_log(WLR_DEBUG, "SDR capture buffer is still in use");
    return false;
  }

  struct fx_renderer* renderer = output_buffer->renderer;
  uint32_t format = output_buffer->drm_format;
  struct wlr_allocator* allocator = output_buffers != NULL ? output_buffers->allocator : renderer->allocator;
  if (allocator == NULL) {
    return false;
  }

  bool failed = false;
  struct wlr_egl_context prev_ctx;
  if (!wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    return false;
  }
  fx_framebuffer_get_or_create_custom(
      renderer, allocator, output_buffer->buffer->width, output_buffer->buffer->height, format, capture_buffer, &failed
  );
  wlr_egl_restore_context(&prev_ctx);
  if (failed || *capture_buffer == NULL) {
    return false;
  }
  if (output_buffers != NULL) {
    output_buffers->sdr_capture_generation = 0;
  } else {
    (*capture_buffer)->sdr_capture_parent = output_buffer;
  }

  bool valid = fx_framebuffer_copy(
      *capture_buffer, blend_buffer, output_buffer->blend_tf, output_buffer->sdr_capture_tf
  );
  if (output_buffers != NULL) {
    output_buffers->sdr_capture_generation = valid ? output_buffer->output_generation : 0;
  } else {
    output_buffer->sdr_capture_valid = valid;
  }
  return valid;
}

// `captured`: a buffer that holds a capture copy gives that, else its own pixels.
static struct wlr_texture* fx_texture_from_dmabuf(
    struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer, bool captured
) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  struct fx_framebuffer* buffer = fx_framebuffer_get_or_create(renderer, wlr_buffer);
  if (buffer == NULL) {
    return NULL;
  }
  fx_framebuffer_drop_shadow(buffer);

  struct fx_framebuffer* texture_buffer = buffer;
  if (captured && buffer->effect_capture_valid && buffer->effect_capture_buffer != NULL) {
    texture_buffer = buffer->effect_capture_buffer;
  } else if (buffer->capture_sdr) {
    if (!update_sdr_capture_buffer(buffer)) {
      return NULL;
    }
    texture_buffer =
        buffer->output_buffers != NULL ? buffer->output_buffers->sdr_capture_buffer : buffer->sdr_capture_buffer;
  }
  return fx_texture_from_framebuffer(renderer, texture_buffer, texture_buffer->buffer);
}

// Copies a large shm buffer into staging slots (see struct fx_texture).
// Returns NULL when the buffer must take the plain upload path.
static struct wlr_texture* fx_texture_from_shm_slots(struct fx_renderer* renderer, struct wlr_buffer* buffer) {
  // Without implicit fences the sync ioctl cannot wait for the GPU reads.
  if (renderer->egl->ignores_implicit_fences) {
    return NULL;
  }
  void* data;
  uint32_t format;
  size_t stride;
  if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
    return NULL;
  }
  const struct wlr_pixel_format_info* drm_fmt = drm_get_pixel_format_info(format);
  if ((format != DRM_FORMAT_ARGB8888 && format != DRM_FORMAT_XRGB8888) || drm_fmt == NULL
      || stride * buffer->height < SHM_STAGING_MIN_BYTES
      || !pixel_format_info_check_stride(drm_fmt, stride, buffer->width)) {
    wlr_buffer_end_data_ptr_access(buffer);
    return NULL;
  }

  struct fx_texture* texture = fx_texture_create(renderer, buffer->width, buffer->height);
  if (texture == NULL) {
    wlr_buffer_end_data_ptr_access(buffer);
    return NULL;
  }
  struct wlr_egl_context prev_ctx;
  wlr_egl_make_current(renderer->egl, &prev_ctx);
  texture->slots[0] = shm_slot_create(renderer, format, buffer->width, buffer->height, &texture->slot_tex[0]);
  wlr_egl_restore_context(&prev_ctx);
  if (texture->slots[0] == NULL) {
    wlr_buffer_end_data_ptr_access(buffer);
    wl_list_remove(&texture->link);
    free(texture);
    return NULL;
  }
  texture->target = GL_TEXTURE_2D;
  texture->has_alpha = pixel_format_has_alpha(format);
  texture->drm_format = format;
  texture->tex = texture->slot_tex[0];
  pixman_region32_init_rect(&texture->slot_stale[0], 0, 0, buffer->width, buffer->height);
  shm_slot_write(renderer, texture->slots[0], &texture->slot_stale[0], data, stride);
  pixman_region32_clear(&texture->slot_stale[0]);
  wlr_buffer_end_data_ptr_access(buffer);
  return &texture->wlr_texture;
}

struct wlr_buffer* fx_texture_get_scanout_buffer(struct wlr_texture* wlr_texture) {
  if (!wlr_texture_is_fx(wlr_texture)) {
    return NULL;
  }
  struct fx_texture* texture = texture_from_wlr(wlr_texture);
  if (texture->pending_upload != NULL) {
    return texture->pending_upload;
  }
  if (texture->buffer != NULL) {
    // The renderer draws in its own buffers whenever it wants.
    return texture->buffer->owned ? NULL : texture->locked_buffer;
  }
  return texture->slots[0] != NULL ? texture->slots[texture->slot] : NULL;
}

struct wlr_texture* fx_texture_from_buffer(struct wlr_renderer* wlr_renderer, struct wlr_buffer* buffer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (!fx_renderer_context_home(wlr_renderer)) {
    struct fx_texture* texture = fx_texture_create(renderer, buffer->width, buffer->height);
    if (texture == NULL) {
      return NULL;
    }
    texture->target = GL_TEXTURE_2D;
    texture->drm_format = DRM_FORMAT_INVALID;
    texture->pending_upload = wlr_buffer_lock(buffer);
    wl_list_insert(renderer->pending_textures.prev, &texture->pending_link);
    return &texture->wlr_texture;
  }

  void* data;
  uint32_t format;
  size_t stride;
  struct wlr_dmabuf_attributes dmabuf;
  struct wlr_texture* imported;
  if (wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
    return fx_texture_from_dmabuf(&renderer->wlr_renderer, buffer, true);
  } else if ((imported = fx_texture_from_shm_slots(renderer, buffer)) != NULL) {
    return imported;
  } else if (wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
    struct wlr_texture* tex = fx_texture_from_pixels(wlr_renderer, format, stride, buffer->width, buffer->height, data);
    wlr_buffer_end_data_ptr_access(buffer);
    return tex;
  } else {
    return NULL;
  }
}

struct wlr_texture* fx_texture_from_buffer_as_shown(struct wlr_renderer* wlr_renderer, struct wlr_buffer* buffer) {
  struct wlr_dmabuf_attributes dmabuf;
  if (fx_renderer_context_home(wlr_renderer) && wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
    return fx_texture_from_dmabuf(wlr_renderer, buffer, false);
  }
  return fx_texture_from_buffer(wlr_renderer, buffer);
}

uint32_t fx_buffer_read_format(struct wlr_renderer* wlr_renderer, struct wlr_buffer* buffer) {
  struct wlr_dmabuf_attributes dmabuf;
  struct wlr_texture* texture = NULL;
  if (fx_renderer_context_home(wlr_renderer) && wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
    struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
    struct fx_framebuffer* framebuffer = fx_framebuffer_get_or_create(renderer, buffer);
    if (framebuffer != NULL) {
      fx_framebuffer_drop_shadow(framebuffer);
      texture = fx_texture_from_framebuffer(renderer, framebuffer, buffer);
    }
  } else {
    texture = fx_texture_from_buffer(wlr_renderer, buffer);
  }
  if (texture == NULL) {
    return DRM_FORMAT_INVALID;
  }
  const uint32_t format = wlr_texture_preferred_read_format(texture);
  wlr_texture_destroy(texture);
  return format;
}

void fx_texture_get_attribs(struct wlr_texture* wlr_texture, struct fx_texture_attribs* attribs) {
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  *attribs = (struct fx_texture_attribs){
      .target = texture->target,
      .tex = texture->tex,
      .has_alpha = texture->has_alpha,
  };
}

bool fx_renderer_trim_shm_slots(struct fx_renderer* renderer, int64_t now_ms, int64_t idle_ms) {
  bool spares = false;
  struct fx_texture* texture;
  wl_list_for_each(texture, &renderer->textures, link) {
    if (texture->slots[0] == NULL || texture->slots[1] == NULL) {
      continue;
    }
    bool scanned_out = false;
    for (int i = 0; i < FX_SHM_SLOTS && texture->slots[i] != NULL; ++i) {
      scanned_out = scanned_out || (i != texture->slot && texture->slots[i]->n_locks > 0);
    }
    if (scanned_out || now_ms - texture->slot_written_ms < idle_ms) {
      spares = true;
      continue;
    }
    const int keep = texture->slot;
    for (int i = 0; i < FX_SHM_SLOTS && texture->slots[i] != NULL; ++i) {
      if (i != keep) {
        shm_slot_release(renderer, texture->slots[i]);
        pixman_region32_fini(&texture->slot_stale[i]);
      }
    }
    texture->slots[0] = texture->slots[keep];
    texture->slot_tex[0] = texture->slot_tex[keep];
    texture->slot_stale[0] = texture->slot_stale[keep];
    for (int i = 1; i < FX_SHM_SLOTS; ++i) {
      texture->slots[i] = NULL;
    }
    texture->slot = 0;
    texture->slot_failed = false;
  }
  struct shm_staging *staging, *tmp;
  wl_list_for_each_safe(staging, tmp, &renderer->shm_slot_pool, pool_link) {
    if (now_ms - staging->released_ms >= FX_SHM_POOL_IDLE_MS) {
      wl_list_remove(&staging->pool_link);
      wl_list_init(&staging->pool_link);
      wlr_buffer_drop(&staging->base);
    } else {
      spares = true;
    }
  }
  return spares;
}

// Moves the GL state of `real` into `texture`, which holds none, and frees `real`.
static void texture_adopt(struct fx_texture* texture, struct fx_texture* real) {
  texture->target = real->target;
  texture->tex = real->tex;
  texture->fbo = real->fbo;
  texture->has_alpha = real->has_alpha;
  texture->drm_format = real->drm_format;
  texture->buffer = real->buffer;
  texture->locked_buffer = real->locked_buffer;
  memcpy(texture->slots, real->slots, sizeof(texture->slots));
  memcpy(texture->slot_tex, real->slot_tex, sizeof(texture->slot_tex));
  memcpy(texture->slot_stale, real->slot_stale, sizeof(texture->slot_stale));
  texture->slot = real->slot;
  texture->slot_failed = real->slot_failed;
  wl_list_remove(&real->link);
  free(real);
}

// Applies an update that waited for the context; when no slot can take it, the texture becomes a new one's.
static void shm_texture_catch_up(struct fx_renderer* renderer, struct fx_texture* texture, struct wlr_buffer* source) {
  void* data;
  uint32_t format;
  size_t stride;
  if (wlr_buffer_begin_data_ptr_access(source, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
    const bool written = shm_texture_write(texture, source->width, source->height, data, stride);
    wlr_buffer_end_data_ptr_access(source);
    if (written) {
      return;
    }
  }
  struct wlr_texture* whole = fx_texture_from_buffer(&renderer->wlr_renderer, source);
  if (whole == NULL) {
    // As at home when no texture can be made: the picture before stays and the stale regions keep the damage.
    wlr_log(WLR_ERROR, "deferred shm update failed; the surface keeps its previous frame");
    return;
  }
  fx_renderer_delete_gl(renderer, FX_GL_FRAMEBUFFER, texture->fbo);
  for (int i = 0; i < FX_SHM_SLOTS && texture->slots[i] != NULL; ++i) {
    shm_slot_release(renderer, texture->slots[i]);
    pixman_region32_fini(&texture->slot_stale[i]);
  }
  texture_adopt(texture, fx_get_texture(whole));
}

void fx_renderer_upload_pending_textures(struct fx_renderer* renderer) {
  struct fx_texture *texture, *tmp;
  wl_list_for_each_safe(texture, tmp, &renderer->pending_textures, pending_link) {
    if (texture->pending_update != NULL) {
      struct wlr_buffer* source = texture->pending_update;
      wl_list_remove(&texture->pending_link);
      texture->pending_update = NULL;
      shm_texture_catch_up(renderer, texture, source);
      wlr_buffer_unlock(source);
      continue;
    }
    struct wlr_buffer* buffer = texture->pending_upload;
    wl_list_remove(&texture->pending_link);
    texture->pending_upload = NULL;
    struct wlr_texture* uploaded = fx_texture_from_buffer(&renderer->wlr_renderer, buffer);
    wlr_buffer_unlock(buffer);
    if (uploaded == NULL) {
      wlr_log(WLR_ERROR, "deferred texture upload failed; the surface draws empty");
      continue;
    }
    // The scene already holds this texture; the shell held no GL state.
    texture_adopt(texture, fx_get_texture(uploaded));
  }
}
