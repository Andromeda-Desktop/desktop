#include "render/fx_renderer/backdrop_probe.h"
#include "render/egl.h"
#include "render/fx_renderer/fx_render_thread.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/shaders.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wlr/util/log.h>

// A batch draws up to kBatchSlots probes into one atlas, kProbeHeight rows each, and reads them back at once: on gen9
// every separate capture cost a render target switch and a driver download draw (~12 us).
// A long probe has kLongWidth samples along its longer side, so nothing wide enough to hold a word falls between two.
enum { kProbeWidth = 4, kProbeHeight = 2, kLongWidth = 32, kBatchSlots = 32 };
// Density follows the backdrop within this; each capture costs a tiny draw and a readback.
static const int64_t kProbeIntervalNs = 100 * 1000 * 1000;
// A backdrop of which a part changed is measured again once that part rests this long, or, while it keeps changing,
// this long after its first change: the measurement needs a full redraw of the glass, which nothing else asks for.
static const int64_t kPartRestNs = 300 * 1000 * 1000;
static const int64_t kPartWaitNs = (int64_t)1000 * 1000 * 1000;
// A backdrop that changed as a whole is measured by its own next frame, or, once none came for this long or none could
// measure it for kPartWaitNs, by a redraw of the glass: a video or a live wallpaper costs no frames but its own.
static const int64_t kWholeRestNs = 100 * 1000 * 1000;
// Around a sample point: the texels its filter reads, also of a half-resolution blur.
enum { kSampleReach = 4 };
// The GPU finishes a drawn sample within a frame or two.
enum { kFencePollMs = 16 };

// One fence per render pass for every probe captured in it, created at submit: no mid-frame flush.
struct probe_fence {
  EGLSyncKHR sync;
  int refs;
  bool signaled;
};

// The pack buffer one batch reads its samples into, shared by the probes of that batch.
struct probe_readback {
  GLuint pack_buffer;
  int columns; // samples in a row of the buffer: kLongWidth only with a long probe in the batch
  int refs;
};

enum probe_state {
  PROBE_IDLE,
  PROBE_QUEUED,         // in the batch; the next flush draws it
  PROBE_AWAITING_FENCE, // drawn and read back; the pass submit fences it
  PROBE_FENCED,         // poll maps the samples once the fence signalled
};

enum probe_age {
  PROBE_FRESH,
  PROBE_OUTDATED, // the next full redraw captures
  PROBE_PARTLY,   // as outdated, and a poll asks for that redraw once the changes rest
  PROBE_CHANGING, // the same after a change of the whole backdrop, whose next frame may be that redraw
  PROBE_STALE,    // as outdated, and a poll asks for that redraw as soon as a capture is due
};

struct fx_backdrop_probe {
  struct fx_renderer* renderer; // NULL once the renderer is gone
  struct wl_list link;          // fx_renderer.backdrop_probes
  enum probe_state state;
  struct probe_fence* fence;       // PROBE_FENCED
  struct probe_readback* readback; // PROBE_AWAITING_FENCE and PROBE_FENCED
  int slot;                        // the probe's rows in the batch atlas and readback
  struct wlr_box box;              // PROBE_QUEUED: the sampled region, source texture px
  bool wants_long;
  bool is_long; // from PROBE_QUEUED on: the sample in flight
  bool linear;
  bool captured;          // the first capture runs at once: a new sheet stays hidden until its first sample
  int64_t last_capture_ns; // CLOCK_MONOTONIC
  enum probe_age age;      // of the last capture
  int64_t first_change_ns;                        // PROBE_PARTLY and PROBE_CHANGING
  int64_t last_change_ns;                         // PROBE_PARTLY and PROBE_CHANGING
  struct fx_backdrop_probe_source queued_source;  // PROBE_QUEUED
  struct fx_backdrop_probe_source sampled_source; // of the last capture drawn
};

static int64_t monotonic_ns(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static const GLchar probe_vert_src[] = "attribute vec2 pos;\n"
                                       "uniform vec4 src;\n"
                                       "uniform float turned;\n"
                                       "varying vec2 uv;\n"
                                       "void main() {\n"
                                       "  uv = src.xy + mix(pos, pos.yx, turned) * src.zw;\n"
                                       "  gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);\n"
                                       "}\n";

static const GLchar probe_frag_src[] = "precision mediump float;\n"
                                       "uniform sampler2D tex;\n"
                                       "varying vec2 uv;\n"
                                       "void main() { gl_FragColor = vec4(texture2D(tex, uv).rgb, 1.0); }\n";

// The mean of an 8x8 grid over the probe pixel's cell, for a source no blur has averaged yet.
static const GLchar probe_cell_frag_src[] = "precision highp float;\n"
                                            "uniform sampler2D tex;\n"
                                            "uniform vec4 src;\n"
                                            "varying vec2 uv;\n"
                                            "void main() {\n"
                                            "  vec2 cell = src.zw / vec2(4.0, 2.0);\n"
                                            "  vec3 sum = vec3(0.0);\n"
                                            "  for (int y = 0; y < 8; y++) {\n"
                                            "    for (int x = 0; x < 8; x++) {\n"
                                            "      vec2 at = (vec2(float(x), float(y)) + 0.5) / 8.0 - 0.5;\n"
                                            "      sum += texture2D(tex, uv + at * cell).rgb;\n"
                                            "    }\n"
                                            "  }\n"
                                            "  gl_FragColor = vec4(sum / 64.0, 1.0);\n"
                                            "}\n";

static struct {
  struct fx_renderer* renderer;
  GLuint texture; // the atlas: kLongWidth x kProbeHeight * kBatchSlots
  GLuint framebuffer;
  struct fx_backdrop_probe* queued[kBatchSlots];
  int count;
} batch;

static bool link_probe_program(struct probe_shader* shader) {
  const GLuint program = link_program_with_vert(probe_vert_src, shader->cell ? probe_cell_frag_src : probe_frag_src);
  if (program == 0) {
    wlr_log(WLR_ERROR, "backdrop probe: shader link failed");
    return false;
  }
  shader->program = program;
  shader->pos = glGetAttribLocation(program, "pos");
  shader->src = glGetUniformLocation(program, "src");
  shader->turned = glGetUniformLocation(program, "turned");
  shader->tex = glGetUniformLocation(program, "tex");
  return true;
}

bool ensure_probe_program(struct probe_shader* shader) {
  if (program_claim(&shader->state)) {
    program_settle(&shader->state, link_probe_program(shader));
  }
  return shader->state == PROGRAM_READY;
}

static bool ensure_atlas(struct fx_renderer* renderer) {
  if (batch.renderer == renderer && batch.framebuffer != 0) {
    return true;
  }
  batch.renderer = renderer;
  glGenTextures(1, &batch.texture);
  glBindTexture(GL_TEXTURE_2D, batch.texture);
  glTexImage2D(
      GL_TEXTURE_2D, 0, GL_RGBA, kLongWidth, kProbeHeight * kBatchSlots, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL
  );
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glGenFramebuffers(1, &batch.framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, batch.framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, batch.texture, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
    wlr_log(WLR_ERROR, "backdrop probe: incomplete framebuffer");
    glDeleteFramebuffers(1, &batch.framebuffer);
    glDeleteTextures(1, &batch.texture);
    batch.framebuffer = batch.texture = 0;
    return false;
  }
  return true;
}

// Ends whatever sample the probe has in flight; the probe is idle after it.
static void release_sample(struct fx_backdrop_probe* probe) {
  if (probe->state == PROBE_QUEUED) {
    for (int i = 0; i < batch.count; i++) {
      if (batch.queued[i] == probe) {
        batch.queued[i] = batch.queued[--batch.count];
        break;
      }
    }
  }
  struct probe_fence* fence = probe->fence;
  probe->fence = NULL;
  if (fence != NULL && --fence->refs == 0) {
    wlr_egl_destroy_sync(probe->renderer->egl, fence->sync);
    free(fence);
  }
  struct probe_readback* readback = probe->readback;
  probe->readback = NULL;
  if (readback != NULL && --readback->refs == 0) {
    fx_renderer_delete_gl(probe->renderer, FX_GL_BUFFER, readback->pack_buffer);
    free(readback);
  }
  probe->state = PROBE_IDLE;
}

struct fx_backdrop_probe* fx_backdrop_probe_create(struct wlr_renderer* wlr_renderer) {
  if (wlr_renderer == NULL || !wlr_renderer_is_fx(wlr_renderer)) {
    return NULL;
  }
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer->egl->procs.eglCreateSyncKHR == NULL || renderer->egl->eglClientWaitSyncKHR == NULL) {
    return NULL;
  }
  if (!renderer->is_gles3) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      wlr_log(WLR_INFO, "backdrop probe: off, pixel pack buffers need GLES 3");
    }
    return NULL;
  }
  struct fx_backdrop_probe* probe = calloc(1, sizeof(*probe));
  if (probe == NULL) {
    return NULL;
  }
  probe->renderer = renderer;
  wl_list_insert(&renderer->backdrop_probes, &probe->link);
  return probe;
}

void fx_backdrop_probe_destroy(struct fx_backdrop_probe* probe) {
  if (probe == NULL) {
    return;
  }
  if (probe->renderer != NULL) {
    release_sample(probe);
    wl_list_remove(&probe->link);
  }
  free(probe);
}

void fx_backdrop_probe_set_long(struct fx_backdrop_probe* probe, bool is_long) {
  if (probe != NULL && probe->wants_long != is_long) {
    probe->wants_long = is_long;
    fx_backdrop_probe_mark_stale(probe);
  }
}

struct wlr_renderer* fx_backdrop_probe_renderer(const struct fx_backdrop_probe* probe) {
  return probe != NULL && probe->renderer != NULL ? &probe->renderer->wlr_renderer : NULL;
}

// Every probe shares one phase (a new kProbeIntervalNs epoch): a pass that redraws two overlapping probes finds both due
// or neither. Per-probe phases ping-pong: each refresh redraw marks its sibling stale, and the output never idles.
bool fx_backdrop_probe_due(const struct fx_backdrop_probe* probe) {
  return probe != NULL && probe->state == PROBE_IDLE
      && (!probe->captured || monotonic_ns() / kProbeIntervalNs > probe->last_capture_ns / kProbeIntervalNs);
}

void fx_backdrop_probe_mark_outdated(struct fx_backdrop_probe* probe) {
  if (probe != NULL && probe->age == PROBE_FRESH) {
    probe->age = PROBE_OUTDATED;
  }
}

// The samples are single points of the blur, so a change that reaches none of them leaves the measurement as it is.
static bool reaches_sample(const pixman_region32_t* part, const struct wlr_box* box, bool is_long) {
  const bool turned = is_long && box->height > box->width;
  const int columns = turned ? kProbeHeight : is_long ? kLongWidth : kProbeWidth;
  const int rows = turned ? kLongWidth : kProbeHeight;
  for (int i = 0; i < columns * rows; i++) {
    const int x = box->x + (2 * (i % columns) + 1) * box->width / (2 * columns);
    const int y = box->y + (2 * (i / columns) + 1) * box->height / (2 * rows);
    if (pixman_region32_contains_rectangle(
            part, &(pixman_box32_t){x - kSampleReach, y - kSampleReach, x + kSampleReach, y + kSampleReach}
        )
        != PIXMAN_REGION_OUT) {
      return true;
    }
  }
  return false;
}

void fx_backdrop_probe_mark_part(
    struct fx_backdrop_probe* probe, const pixman_region32_t* part, const struct wlr_box* box
) {
  if (probe == NULL || probe->age >= PROBE_CHANGING || !reaches_sample(part, box, probe->wants_long)) {
    return;
  }
  const int64_t now = monotonic_ns();
  if (probe->age != PROBE_PARTLY) {
    probe->age = PROBE_PARTLY;
    probe->first_change_ns = now;
  }
  probe->last_change_ns = now;
}

bool fx_backdrop_probe_outdated(const struct fx_backdrop_probe* probe) {
  return probe != NULL && probe->age != PROBE_FRESH;
}

void fx_backdrop_probe_mark_changing(struct fx_backdrop_probe* probe) {
  if (probe == NULL || probe->age == PROBE_STALE) {
    return;
  }
  const int64_t now = monotonic_ns();
  if (probe->age < PROBE_PARTLY) {
    probe->first_change_ns = now;
  }
  probe->age = PROBE_CHANGING;
  probe->last_change_ns = now;
}

void fx_backdrop_probe_mark_stale(struct fx_backdrop_probe* probe) {
  if (probe != NULL) {
    probe->age = PROBE_STALE;
  }
}

// Until the next poll asks for a redraw; negative when none will.
static int64_t redraw_wait_ns(const struct fx_backdrop_probe* probe) {
  const int64_t now = monotonic_ns();
  const int64_t capture = probe->captured ? (probe->last_capture_ns / kProbeIntervalNs + 1) * kProbeIntervalNs : now;
  int64_t at = 0;
  switch (probe->age) {
  case PROBE_FRESH:
  case PROBE_OUTDATED:
    return -1;
  case PROBE_PARTLY:
  case PROBE_CHANGING:
    at = probe->last_change_ns + (probe->age == PROBE_PARTLY ? kPartRestNs : kWholeRestNs);
    at = at < probe->first_change_ns + kPartWaitNs ? at : probe->first_change_ns + kPartWaitNs;
    at = at > capture ? at : capture;
    break;
  case PROBE_STALE:
    at = capture;
    break;
  }
  return at > now ? at - now : 0;
}

int fx_backdrop_probe_poll_ms(const struct fx_backdrop_probe* probe) {
  if (probe == NULL || probe->renderer == NULL) {
    return 0;
  }
  if (fx_backdrop_probe_pending(probe)) {
    return kFencePollMs;
  }
  const int64_t wait = redraw_wait_ns(probe);
  return wait < 0 ? 0 : (int)(wait / 1000000) + 1;
}

bool fx_backdrop_probe_take_redraw(struct fx_backdrop_probe* probe) {
  if (probe == NULL || probe->renderer == NULL || probe->state != PROBE_IDLE || redraw_wait_ns(probe) != 0) {
    return false;
  }
  probe->age = PROBE_OUTDATED;
  return true;
}

bool fx_backdrop_probe_pending(const struct fx_backdrop_probe* probe) {
  return probe != NULL && probe->renderer != NULL && probe->state != PROBE_IDLE;
}

bool fx_backdrop_probe_sampled(const struct fx_backdrop_probe* probe, const struct fx_backdrop_probe_source* source) {
  const struct fx_backdrop_probe_source* last = probe != NULL ? &probe->sampled_source : NULL;
  return last != NULL
      && probe->captured
      && last->cache == source->cache
      && last->cache_generation == source->cache_generation
      && wlr_box_equal(&last->box, &source->box)
      && last->strength == source->strength
      && last->linear == source->linear;
}

bool fx_backdrop_probe_sampled_older(const struct fx_backdrop_probe* probe, const struct fx_backdrop_probe_source* source) {
  if (probe == NULL || !source->cache) {
    return false;
  }
  struct fx_backdrop_probe_source older = *source;
  older.cache_generation = probe->sampled_source.cache_generation;
  return fx_backdrop_probe_sampled(probe, &older);
}

bool fx_backdrop_probe_queue(
    struct fx_backdrop_probe* probe, const struct wlr_box* box, bool linear,
    const struct fx_backdrop_probe_source* source
) {
  // The caller skips a capture while one is in flight; a node redrawn every frame would otherwise never finish one.
  if (probe == NULL || probe->renderer == NULL || probe->state != PROBE_IDLE || box->width <= 0 || box->height <= 0
      || batch.count == kBatchSlots || (batch.count > 0 && batch.queued[0]->renderer != probe->renderer)) {
    return false;
  }
  probe->state = PROBE_QUEUED;
  probe->queued_source = *source;
  probe->box = *box;
  probe->is_long = probe->wants_long;
  probe->linear = linear;
  batch.queued[batch.count++] = probe;
  return true;
}

bool fx_backdrop_probes_queued(const struct fx_renderer* renderer) {
  return batch.count > 0 && batch.queued[0]->renderer == renderer;
}

static void flush_batch(
    struct fx_renderer* renderer, GLuint texture, GLenum target, int texture_width, int texture_height,
    struct probe_shader* shader
) {
  if (!fx_backdrop_probes_queued(renderer)) {
    return;
  }
  struct probe_readback* readback = NULL;
  if (texture != 0 && target == GL_TEXTURE_2D && texture_width > 0 && texture_height > 0
      && ensure_probe_program(shader) && ensure_atlas(renderer)) {
    readback = calloc(1, sizeof(*readback));
  }
  if (readback == NULL) {
    // Not drawn: each probe stays due and captures on a later pass.
    while (batch.count > 0) {
      struct fx_backdrop_probe* probe = batch.queued[batch.count - 1];
      release_sample(probe);
      probe->age = PROBE_STALE;
    }
    return;
  }
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  const GLboolean blend = glIsEnabled(GL_BLEND);
  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);
  glBindFramebuffer(GL_FRAMEBUFFER, batch.framebuffer);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glUseProgram(shader->program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture);
  if (shader->cell) {
    // The default mipmap filter leaves an imported frame incomplete; every texture draw sets its own filter.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  }
  glUniform1i(shader->tex, 0);
  static const GLfloat quad[] = {0, 0, 1, 0, 0, 1, 1, 1};
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glVertexAttribPointer(shader->pos, 2, GL_FLOAT, GL_FALSE, 0, quad);
  glEnableVertexAttribArray(shader->pos);
  const int64_t now = monotonic_ns();
  readback->columns = kProbeWidth;
  for (int i = 0; i < batch.count; i++) {
    struct fx_backdrop_probe* probe = batch.queued[i];
    const struct wlr_box* box = &probe->box;
    if (probe->is_long) {
      readback->columns = kLongWidth;
    }
    glViewport(0, i * kProbeHeight, probe->is_long ? kLongWidth : kProbeWidth, kProbeHeight);
    // Each probe pixel center samples one point of a grid over the box, of 4x2, or for a long probe of 2 across and
    // kLongWidth along; the grid is symmetric in y, so the texture's row order does not move it.
    glUniform1f(shader->turned, probe->is_long && box->height > box->width ? 1.0f : 0.0f);
    glUniform4f(
        shader->src, (float)box->x / (float)texture_width, (float)box->y / (float)texture_height,
        (float)box->width / (float)texture_width, (float)box->height / (float)texture_height
    );
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    probe->state = PROBE_AWAITING_FENCE;
    probe->readback = readback;
    probe->slot = i;
    probe->captured = true;
    probe->last_capture_ns = now;
    probe->age = PROBE_FRESH;
    probe->sampled_source = probe->queued_source;
  }
  glDisableVertexAttribArray(shader->pos);
  // The pass submit fences this copy with the draws, so poll maps the buffer only once the GPU finished it.
  const GLsizeiptr bytes = (GLsizeiptr)batch.count * readback->columns * kProbeHeight * 4;
  glGenBuffers(1, &readback->pack_buffer);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, readback->pack_buffer);
  glBufferData(GL_PIXEL_PACK_BUFFER, bytes, NULL, GL_STREAM_READ);
  glReadPixels(0, 0, readback->columns, kProbeHeight * batch.count, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  readback->refs = batch.count;
  batch.count = 0;
  if (blend) {
    glEnable(GL_BLEND);
  }
  if (scissor) {
    glEnable(GL_SCISSOR_TEST);
  }
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
}

void fx_backdrop_probes_flush(
    struct fx_renderer* renderer, GLuint texture, GLenum target, int texture_width, int texture_height
) {
  flush_batch(renderer, texture, target, texture_width, texture_height, &renderer->shaders.probe_point);
}

bool fx_backdrop_probe_sample(
    struct fx_backdrop_probe* probe, struct wlr_texture* wlr_texture, const struct wlr_box* box
) {
  struct wlr_box clipped;
  if (probe == NULL || probe->renderer == NULL || probe->state != PROBE_IDLE || wlr_texture == NULL
      || !wlr_box_intersection(
          &clipped, box, &(struct wlr_box){.width = (int)wlr_texture->width, .height = (int)wlr_texture->height}
      )) {
    return false;
  }
  struct fx_renderer* renderer = probe->renderer;
  struct wlr_egl_context saved;
  if (!fx_renderer_context_home(&renderer->wlr_renderer) || !wlr_egl_make_current(renderer->egl, &saved)) {
    return false;
  }
  const struct fx_texture* texture = fx_get_texture(wlr_texture);
  // Probes left queued by a pass that never ended its shared run sampled another source: they capture later.
  flush_batch(renderer, 0, 0, 0, 0, &renderer->shaders.probe_point);
  if (fx_backdrop_probe_queue(probe, &clipped, false, &(struct fx_backdrop_probe_source){.box = clipped})) {
    flush_batch(
        renderer, texture->tex, texture->target, (int)wlr_texture->width, (int)wlr_texture->height,
        &renderer->shaders.probe_cell
    );
  }
  const bool drawn = probe->state == PROBE_AWAITING_FENCE;
  if (drawn && renderer->render_thread == NULL) {
    fx_backdrop_probes_fence(renderer);
    glFlush();
  }
  wlr_egl_restore_context(&saved);
  if (drawn && renderer->render_thread != NULL) {
    fx_render_thread_queue(renderer->render_thread, &(struct fx_submit_op){.kind = FX_SUBMIT_PROBE_FENCE});
    fx_render_thread_queue(renderer->render_thread, &(struct fx_submit_op){.kind = FX_SUBMIT_FLUSH});
    fx_render_thread_kick_later(renderer->render_thread);
  }
  return drawn;
}

void fx_backdrop_probe_capture(
    struct fx_backdrop_probe* probe, GLuint texture, GLenum target, int texture_width, int texture_height,
    const struct wlr_box* box, bool linear, const struct fx_backdrop_probe_source* source
) {
  if (probe == NULL || probe->renderer == NULL) {
    return;
  }
  // Probes left queued by a pass that never ended its shared run sampled another source: they capture later.
  fx_backdrop_probes_flush(probe->renderer, 0, 0, 0, 0);
  if (fx_backdrop_probe_queue(probe, box, linear, source)) {
    fx_backdrop_probes_flush(probe->renderer, texture, target, texture_width, texture_height);
  }
}

bool fx_backdrop_probe_poll(struct fx_backdrop_probe* probe, struct fx_backdrop_luminance* luminance) {
  if (!fx_backdrop_probe_pending(probe)) {
    return false;
  }
  struct probe_fence* fence = probe->fence;
  if (fence == NULL) {
    return false; // captured in a pass that has not been submitted yet
  }
  struct wlr_egl* egl = probe->renderer->egl;
  // The wait needs no current context; only the readback does.
  if (!fence->signaled) {
    const EGLint status = egl->eglClientWaitSyncKHR(egl->display, fence->sync, 0, 0);
    if (status == EGL_FALSE) {
      release_sample(probe);
      return false;
    }
    if (status != EGL_CONDITION_SATISFIED_KHR) {
      return false;
    }
    fence->signaled = true;
  }
  if (!fx_renderer_context_home(&probe->renderer->wlr_renderer)) {
    return false; // the render thread holds the context; the caller polls again
  }
  struct wlr_egl_context saved;
  if (!wlr_egl_make_current(egl, &saved)) {
    release_sample(probe);
    return false;
  }
  bool done = false;
  const int stride = probe->readback->columns;
  const GLsizeiptr bytes = (GLsizeiptr)stride * kProbeHeight * 4;
  glBindBuffer(GL_PIXEL_PACK_BUFFER, probe->readback->pack_buffer);
  const GLubyte* pixels = glMapBufferRange(GL_PIXEL_PACK_BUFFER, probe->slot * bytes, bytes, GL_MAP_READ_BIT);
  if (pixels != NULL) {
    // Rec.709 weights apply to linear light; on encoded bytes they underrate saturated colours (pink reads as dark).
    _Static_assert(
        (int)kProbeWidth == (int)FX_BACKDROP_COLUMNS && (int)kProbeHeight == (int)FX_BACKDROP_ROWS,
        "the grid is the sample list"
    );
    const int columns = probe->is_long ? kLongWidth : kProbeWidth;
    const int count = columns * kProbeHeight;
    memset(luminance->grid, 0, sizeof(luminance->grid));
    double sum = 0.0;
    double sorted[kLongWidth * kProbeHeight];
    for (int i = 0; i < count; i++) {
      const GLubyte* p = &pixels[(i / columns * stride + i % columns) * 4];
      double rgb[3];
      for (int c = 0; c < 3; c++) {
        const double v = p[c] / 255.0;
        rgb[c] = probe->linear ? v : (v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4));
      }
      const double y = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
      sum += y;
      if (!probe->is_long) {
        luminance->grid[i] = (float)pow(y, 1.0 / 2.2);
      }
      int j = i;
      for (; j > 0 && sorted[j - 1] > y; j--) {
        sorted[j] = sorted[j - 1];
      }
      sorted[j] = y;
    }
    luminance->mean = (float)pow(sum / count, 1.0 / 2.2);
    luminance->lower = (float)pow(sorted[count / 4], 1.0 / 2.2);
    luminance->upper = (float)pow(sorted[count - 1 - count / 4], 1.0 / 2.2);
    luminance->darkest = (float)pow(sorted[0], 1.0 / 2.2);
    luminance->brightest = (float)pow(sorted[count - 1], 1.0 / 2.2);
    for (int i = 0; i < FX_BACKDROP_SAMPLES; i++) {
      luminance->samples[i] = (float)pow(sorted[(2 * i + 1) * count / (2 * FX_BACKDROP_SAMPLES)], 1.0 / 2.2);
    }
    done = true;
    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  release_sample(probe);
  wlr_egl_restore_context(&saved);
  return done;
}

void fx_backdrop_probes_attach_fence(struct fx_renderer* renderer, EGLSyncKHR sync) {
  struct probe_fence* fence = NULL;
  struct fx_backdrop_probe* probe;
  wl_list_for_each(probe, &renderer->backdrop_probes, link) {
    if (probe->state != PROBE_AWAITING_FENCE || sync == EGL_NO_SYNC_KHR) {
      continue; // without a sync the probes stay awaiting; the next submit fences them
    }
    if (fence == NULL) {
      fence = calloc(1, sizeof(*fence));
      if (fence == NULL) {
        break;
      }
      fence->sync = sync;
    }
    probe->state = PROBE_FENCED;
    probe->fence = fence;
    fence->refs++;
  }
  if (fence == NULL && sync != EGL_NO_SYNC_KHR) {
    wlr_egl_destroy_sync(renderer->egl, sync);
  }
}

void fx_backdrop_probes_fence(struct fx_renderer* renderer) {
  fx_backdrop_probes_attach_fence(renderer, wlr_egl_create_fence(renderer->egl));
}

void fx_backdrop_probes_release(struct fx_renderer* renderer) {
  struct fx_backdrop_probe *probe, *tmp;
  wl_list_for_each_safe(probe, tmp, &renderer->backdrop_probes, link) {
    release_sample(probe);
    wl_list_remove(&probe->link);
    wl_list_init(&probe->link);
    probe->renderer = NULL;
  }
  if (batch.renderer == renderer) {
    glDeleteFramebuffers(1, &batch.framebuffer);
    glDeleteTextures(1, &batch.texture);
    batch.framebuffer = batch.texture = 0;
    batch.renderer = NULL;
  }
}
