#include "render/fx_renderer/shaders.h"

#include "render/egl.h"
#include "render/fx_renderer/fx_renderer.h"

#include <EGL/egl.h>
#include <GLES2/gl2ext.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <andromedafx/types/fx/clipped_region.h>
#include <wlr/util/log.h>

// shaders
#include "GLES2/gl2.h"
#include "blur1_frag_src.h"
#include "blur2_frag_src.h"
#include "border_frag_src.h"
#include "box_shadow_frag_src.h"
#include "box_shadow_persp_frag_src.h"
#include "common_persp_vert_src.h"
#include "common_vert_src.h"
#include "corner_alpha_frag_src.h"
#include "glass_frag_src.h"
#include "gradient_frag_src.h"
#include "output_frag_src.h"
#include "quad_frag_src.h"
#include "quad_grad_frag_src.h"
#include "quad_grad_round_frag_src.h"
#include "quad_round_frag_src.h"
#include "shadow_integral_frag_src.h"
#include "tex_frag_src.h"

// glCompileShader since the last release_shader_compiler on this thread's context.
static _Thread_local bool compiler_used;

void release_shader_compiler(void) {
  if (compiler_used) {
    // Mesa frees its GLSL builtin library here (~6 MiB) and rebuilds it on the next compile.
    glReleaseShaderCompiler();
    compiler_used = false;
  }
}

static GLuint compile_shader(GLuint type, const GLchar* src) {
  compiler_used = true;
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &src, NULL);
  glCompileShader(shader);

  GLint ok;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (ok == GL_FALSE) {
    char log[4096];
    glGetShaderInfoLog(shader, sizeof(log), NULL, log);
    wlr_log(WLR_ERROR, "Failed to compile shader: %s", log);
    glDeleteShader(shader);
    shader = 0;
  }

  return shader;
}

// Linked program binaries in $XDG_CACHE_HOME/andromeda/fx-programs, keyed by both sources and the driver; the driver
// rejects a stale binary, which falls back to compile and link. Set once at renderer creation, read-only afterwards.
static struct {
  PFNGLPROGRAMBINARYOESPROC load;
  PFNGLGETPROGRAMBINARYOESPROC get;
  char dir[PATH_MAX];
} program_cache;

void program_cache_init(const char* exts) {
  if (program_cache.load || !check_gl_ext(exts, "GL_OES_get_program_binary")) {
    return;
  }
  GLint formats = 0;
  glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS_OES, &formats);
  const char* xdg = getenv("XDG_CACHE_HOME");
  const char* home = getenv("HOME");
  int n;
  if (xdg && xdg[0] == '/') {
    n = snprintf(program_cache.dir, sizeof(program_cache.dir), "%s/andromeda/fx-programs", xdg);
  } else if (home && home[0] == '/') {
    n = snprintf(program_cache.dir, sizeof(program_cache.dir), "%s/.cache/andromeda/fx-programs", home);
  } else {
    return;
  }
  if (formats <= 0 || n <= 0 || (size_t)n >= sizeof(program_cache.dir)) {
    return;
  }
  load_gl_proc(&program_cache.load, "glProgramBinaryOES");
  load_gl_proc(&program_cache.get, "glGetProgramBinaryOES");
}

bool program_cache_usable(void) { return program_cache.load && program_cache.dir[0]; }

// While set, this thread's links only fill the cache: they return 0 for a program it already holds.
static _Thread_local bool fill_only;

static uint64_t fnv1a(uint64_t h, const char* s) {
  for (; s && *s; s++) {
    h = (h ^ (unsigned char)*s) * 0x100000001b3ULL;
  }
  return (h ^ 0xff) * 0x100000001b3ULL;
}

static bool program_cache_path(const GLchar* vert_src, const GLchar* frag_src, char* path, size_t size) {
  if (!program_cache.load) {
    return false;
  }
  uint64_t h = 0xcbf29ce484222325ULL;
  h = fnv1a(h, vert_src);
  h = fnv1a(h, frag_src);
  h = fnv1a(h, (const char*)glGetString(GL_RENDERER));
  h = fnv1a(h, (const char*)glGetString(GL_VERSION));
  int n = snprintf(path, size, "%s/%016llx.bin", program_cache.dir, (unsigned long long)h);
  return n > 0 && (size_t)n < size;
}

static GLuint program_from_binary(GLenum format, const void* blob, GLsizei size) {
  GLuint prog = glCreateProgram();
  program_cache.load(prog, format, blob, size);
  GLint ok = GL_FALSE;
  glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (ok == GL_FALSE) {
    glDeleteProgram(prog);
    while (glGetError() != GL_NO_ERROR) {
    }
    return 0;
  }
  return prog;
}

// Counts as use for the shell's cache limits, also where the file system records no access times (noatime).
static void program_cache_used(int fd) {
  struct stat st;
  if (fstat(fd, &st) != 0) {
    return;
  }
  const time_t last = st.st_atime > st.st_mtime ? st.st_atime : st.st_mtime;
  const struct timespec times[2] = {{.tv_nsec = UTIME_NOW}, {.tv_nsec = UTIME_OMIT}};
  if (time(NULL) - last > 24 * 60 * 60 && futimens(fd, times) != 0) {
    wlr_log_errno(WLR_DEBUG, "Cannot set the access time of a cached program");
  }
}

static GLuint program_cache_load(const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) {
    return 0;
  }
  GLenum format;
  void* blob = NULL;
  long size = 0;
  if (fread(&format, sizeof(format), 1, f) == 1 && fseek(f, 0, SEEK_END) == 0) {
    size = ftell(f) - (long)sizeof(format);
  }
  if (size > 0 && fseek(f, sizeof(format), SEEK_SET) == 0) {
    blob = malloc(size);
    if (blob && fread(blob, size, 1, f) != 1) {
      free(blob);
      blob = NULL;
    }
  }
  program_cache_used(fileno(f));
  fclose(f);
  if (!blob) {
    return 0;
  }
  const GLuint prog = program_from_binary(format, blob, size);
  free(blob);
  return prog;
}

static fx_file_writer file_writer;

void fx_renderer_set_file_writer(fx_file_writer writer) { file_writer = writer; }

// The file is the binary format (GLenum) followed by the binary. Returns the program to use: one loaded from that
// binary, because Mesa keeps about 2 MiB of compiler data with a program it compiled; `prog` when that fails.
static GLuint program_cache_save(GLuint prog, const char* path) {
  GLint size = 0;
  glGetProgramiv(prog, GL_PROGRAM_BINARY_LENGTH_OES, &size);
  if (size <= 0 || !file_writer) {
    return prog;
  }
  unsigned char* file = malloc(sizeof(GLenum) + (size_t)size);
  if (!file) {
    return prog;
  }
  GLenum format = 0;
  GLsizei written = 0;
  program_cache.get(prog, size, &written, &format, file + sizeof(GLenum));
  if (written > 0) {
    memcpy(file, &format, sizeof(format));
    file_writer(path, file, sizeof(GLenum) + (size_t)written);
    const GLuint loaded = fill_only ? 0 : program_from_binary(format, file + sizeof(GLenum), written);
    if (loaded) {
      glDeleteProgram(prog);
      prog = loaded;
    }
  }
  free(file);
  while (glGetError() != GL_NO_ERROR) {
  }
  return prog;
}

static pthread_mutex_t settle_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t settled = PTHREAD_COND_INITIALIZER;

bool program_claim(_Atomic(enum program_state)* state) {
  enum program_state seen = atomic_load_explicit(state, memory_order_acquire);
  if (seen == PROGRAM_READY || seen == PROGRAM_FAILED) {
    return false;
  }
  seen = PROGRAM_UNLINKED;
  if (atomic_compare_exchange_strong(state, &seen, PROGRAM_LINKING)) {
    return true;
  }
  pthread_mutex_lock(&settle_lock);
  while (atomic_load(state) == PROGRAM_LINKING) {
    pthread_cond_wait(&settled, &settle_lock);
  }
  pthread_mutex_unlock(&settle_lock);
  return false;
}

void program_settle(_Atomic(enum program_state)* state, bool linked) {
  // Other contexts of the share group see the program once its commands are submitted.
  glFlush();
  pthread_mutex_lock(&settle_lock);
  atomic_store_explicit(state, linked ? PROGRAM_READY : PROGRAM_FAILED, memory_order_seq_cst);
  pthread_cond_broadcast(&settled);
  pthread_mutex_unlock(&settle_lock);
}

GLuint link_program_with_vert(const GLchar* vert_src, const GLchar* frag_src) {
  char cache_path[PATH_MAX];
  bool cached = program_cache_path(vert_src, frag_src, cache_path, sizeof(cache_path));
  if (fill_only && (!cached || access(cache_path, F_OK) == 0)) {
    return 0;
  }
  if (cached) {
    GLuint prog = program_cache_load(cache_path);
    if (prog) {
      return prog;
    }
  }

  GLuint vert = compile_shader(GL_VERTEX_SHADER, vert_src);
  if (!vert) {
    goto error;
  }

  GLuint frag = compile_shader(GL_FRAGMENT_SHADER, frag_src);
  if (!frag) {
    glDeleteShader(vert);
    goto error;
  }

  GLuint prog = glCreateProgram();
  glAttachShader(prog, vert);
  glAttachShader(prog, frag);
  glLinkProgram(prog);

  glDetachShader(prog, vert);
  glDetachShader(prog, frag);
  glDeleteShader(vert);
  glDeleteShader(frag);

  GLint ok;
  glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (ok == GL_FALSE) {
    char log[4096];
    glGetProgramInfoLog(prog, sizeof(log), NULL, log);
    wlr_log(WLR_ERROR, "Failed to link shader: %s", log);
    glDeleteProgram(prog);
    goto error;
  }

  if (cached) {
    prog = program_cache_save(prog, cache_path);
  }
  return prog;

error:
  return 0;
}

GLuint link_program(const GLchar* frag_src) { return link_program_with_vert(common_vert_src, frag_src); }

bool check_gl_ext(const char* exts, const char* ext) {
  size_t extlen = strlen(ext);
  const char* end = exts + strlen(exts);

  while (exts < end) {
    if (exts[0] == ' ') {
      exts++;
      continue;
    }
    size_t n = strcspn(exts, " ");
    if (n == extlen && strncmp(ext, exts, n) == 0) {
      return true;
    }
    exts += n;
  }
  return false;
}

void load_gl_proc(void* proc_ptr, const char* name) {
  void* proc = (void*)eglGetProcAddress(name);
  if (proc == NULL) {
    wlr_log(WLR_ERROR, "FX RENDERER: eglGetProcAddress(%s) failed", name);
    abort();
  }
  *(void**)proc_ptr = proc;
}

void uniform_corner_radii_set(const struct shader_corner_radii* uniform, const struct fx_corner_fradii* corners) {
  glUniform1f(uniform->top_left, corners->top_left);
  glUniform1f(uniform->top_right, corners->top_right);
  glUniform1f(uniform->bottom_left, corners->bottom_left);
  glUniform1f(uniform->bottom_right, corners->bottom_right);
}
// Shaders

bool link_quad_program(struct quad_shader* shader, bool clip) {
  GLchar quad_src_part[2048];
  GLchar quad_src[sizeof(quad_src_part) + sizeof(corner_alpha_frag_src) + 2];
  snprintf(quad_src_part, sizeof(quad_src_part), quad_frag_src, clip);
  snprintf(quad_src, sizeof(quad_src), "%s\n%s\n", quad_src_part, clip ? corner_alpha_frag_src : "");

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");

  if (!clip) {
    return true;
  }
  shader->effects.clip_size = glGetUniformLocation(prog, "clip_size");
  shader->effects.clip_position = glGetUniformLocation(prog, "clip_position");
  shader->effects.clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->effects.clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->effects.clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->effects.clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");

  return true;
}

bool link_quad_grad_program(struct quad_grad_shader* shader, int max_len) {
  GLchar quad_src_part[2048];
  GLchar quad_src[8192];
  snprintf(quad_src_part, sizeof(quad_src_part), quad_grad_frag_src, max_len);
  snprintf(quad_src, sizeof(quad_src), "%s\n%s", quad_src_part, gradient_frag_src);

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->size = glGetUniformLocation(prog, "size");
  shader->colors = glGetUniformLocation(prog, "colors");
  shader->degree = glGetUniformLocation(prog, "degree");
  shader->grad_box = glGetUniformLocation(prog, "grad_box");
  shader->linear = glGetUniformLocation(prog, "linear");
  shader->origin = glGetUniformLocation(prog, "origin");
  shader->count = glGetUniformLocation(prog, "count");
  shader->blend = glGetUniformLocation(prog, "blend");

  shader->max_len = max_len;

  return true;
}

bool link_quad_round_program(struct quad_round_shader* shader) {
  GLchar quad_src[sizeof(quad_round_frag_src) + sizeof(corner_alpha_frag_src) + 1];
  snprintf(quad_src, sizeof(quad_src), "%s\n%s", quad_round_frag_src, corner_alpha_frag_src);

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->size = glGetUniformLocation(prog, "size");
  shader->position = glGetUniformLocation(prog, "position");
  shader->radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");

  shader->clip_size = glGetUniformLocation(prog, "clip_size");
  shader->clip_position = glGetUniformLocation(prog, "clip_position");
  shader->clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");

  shader->fade = glGetUniformLocation(prog, "fade");
  shader->fade_from = glGetUniformLocation(prog, "fade_from");
  shader->fade_to = glGetUniformLocation(prog, "fade_to");

  return true;
}

bool link_border_program(struct border_shader* shader) {
  GLchar border_src[sizeof(border_frag_src) + sizeof(corner_alpha_frag_src) + 1];
  snprintf(border_src, sizeof(border_src), "%s\n%s", border_frag_src, corner_alpha_frag_src);

  GLuint prog;
  shader->program = prog = link_program(border_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->clip_size = glGetUniformLocation(prog, "clip_size");
  shader->clip_position = glGetUniformLocation(prog, "clip_position");
  shader->inner_radius.top_left = glGetUniformLocation(prog, "inner_radius_top_left");
  shader->inner_radius.top_right = glGetUniformLocation(prog, "inner_radius_top_right");
  shader->inner_radius.bottom_left = glGetUniformLocation(prog, "inner_radius_bottom_left");
  shader->inner_radius.bottom_right = glGetUniformLocation(prog, "inner_radius_bottom_right");
  shader->seam_radius.top_left = glGetUniformLocation(prog, "seam_radius_top_left");
  shader->seam_radius.top_right = glGetUniformLocation(prog, "seam_radius_top_right");
  shader->seam_radius.bottom_left = glGetUniformLocation(prog, "seam_radius_bottom_left");
  shader->seam_radius.bottom_right = glGetUniformLocation(prog, "seam_radius_bottom_right");
  shader->outer_radius.top_left = glGetUniformLocation(prog, "outer_radius_top_left");
  shader->outer_radius.top_right = glGetUniformLocation(prog, "outer_radius_top_right");
  shader->outer_radius.bottom_left = glGetUniformLocation(prog, "outer_radius_bottom_left");
  shader->outer_radius.bottom_right = glGetUniformLocation(prog, "outer_radius_bottom_right");
  shader->inner_width = glGetUniformLocation(prog, "inner_width");
  shader->outer_width = glGetUniformLocation(prog, "outer_width");
  shader->inner_color = glGetUniformLocation(prog, "inner_color");

  return true;
}

bool link_quad_grad_round_program(struct quad_grad_round_shader* shader, int max_len) {
  GLchar quad_src_part[2048];
  GLchar quad_src[sizeof(quad_src_part) + sizeof(gradient_frag_src) + sizeof(corner_alpha_frag_src) + 2];
  snprintf(quad_src_part, sizeof(quad_src_part), quad_grad_round_frag_src, max_len);
  snprintf(quad_src, sizeof(quad_src), "%s\n%s\n%s", quad_src_part, gradient_frag_src, corner_alpha_frag_src);

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->size = glGetUniformLocation(prog, "size");
  shader->position = glGetUniformLocation(prog, "position");
  shader->radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");

  shader->grad_size = glGetUniformLocation(prog, "grad_size");
  shader->colors = glGetUniformLocation(prog, "colors");
  shader->degree = glGetUniformLocation(prog, "degree");
  shader->grad_box = glGetUniformLocation(prog, "grad_box");
  shader->linear = glGetUniformLocation(prog, "linear");
  shader->origin = glGetUniformLocation(prog, "origin");
  shader->count = glGetUniformLocation(prog, "count");
  shader->blend = glGetUniformLocation(prog, "blend");

  shader->max_len = max_len;

  return true;
}

static const char kFlaresDefine[] = "#define CORNER_FLARES\n";
static const char kContentDefine[] = "#define CONTENT\n";

// `flares`: corners may be negative (concave flares, corner_alpha.frag CORNER_FLARES).
// `content`: a second texture lies over the first (tex.frag CONTENT).
// `curve`: the colour conversion is only the fitted BT.1886 to sRGB curve (tex.frag CURVE).
static bool link_tex_program(
    struct tex_shader* shader, enum fx_tex_shader_source source, bool effects, bool sample_clamp, bool flares,
    enum fx_tex_perspective perspective, bool content, bool curve, bool window_glass
) {
  const bool projected = perspective != FX_TEX_FLAT;
  const bool card = perspective == FX_TEX_PERSPECTIVE_CARD;
  if (projected) {
    effects = false;
    flares = false;
    window_glass = false;
  }
  GLchar frag_src_part[sizeof(tex_frag_src)];
  GLchar frag_src[sizeof(frag_src_part) + sizeof(kFlaresDefine) + sizeof(corner_alpha_frag_src) + 3];
  const int effect_kind = !effects ? 0 : window_glass ? 2 : 1;
  // The body of a card is a plain texture: only its vertices are projected.
  snprintf(frag_src_part, sizeof(frag_src_part), tex_frag_src, source, effect_kind, sample_clamp, card, content, curve);
  snprintf(
      frag_src, sizeof(frag_src), "%s\n%s%s\n", frag_src_part, effects && flares ? kFlaresDefine : "",
      (effects || card) ? corner_alpha_frag_src : ""
  );

  GLchar content_vert_src[sizeof(kContentDefine) + sizeof(common_vert_src)];
  snprintf(content_vert_src, sizeof(content_vert_src), "%s%s", kContentDefine, common_vert_src);

  GLuint prog;
  shader->program = prog = link_program_with_vert(
      projected     ? common_persp_vert_src
          : content ? content_vert_src
                    : common_vert_src,
      frag_src
  );
  if (!shader->program) {
    return false;
  }

  shader->content.proj = glGetUniformLocation(prog, "content_proj");
  shader->content.tex = glGetUniformLocation(prog, "content_tex");
  shader->content.alpha = glGetUniformLocation(prog, "content_alpha");
  shader->content.corners = glGetUniformLocation(prog, "content_corners");
  shader->content.solid = glGetUniformLocation(prog, "content_solid");
  shader->proj = projected ? -1 : glGetUniformLocation(prog, "proj");
  shader->mvp = projected ? glGetUniformLocation(prog, "mvp") : -1;
  shader->tex = glGetUniformLocation(prog, "tex");
  shader->alpha = glGetUniformLocation(prog, "alpha");
  shader->source_tf = glGetUniformLocation(prog, "source_tf");
  shader->primaries_matrix = glGetUniformLocation(prog, "primaries_matrix");
  shader->lum_multiplier = glGetUniformLocation(prog, "lum_multiplier");
  shader->source_luminances = glGetUniformLocation(prog, "source_luminances");
  shader->curve_line = glGetUniformLocation(prog, "curve_line");
  shader->curve_toe = glGetUniformLocation(prog, "curve_toe");
  shader->curve_knee = glGetUniformLocation(prog, "curve_knee");
  shader->target_tf = glGetUniformLocation(prog, "target_tf");
  shader->map_hdr_to_sdr = glGetUniformLocation(prog, "map_hdr_to_sdr");
  shader->tint_mix = glGetUniformLocation(prog, "tint_mix");
  shader->source_tex = glGetUniformLocation(prog, "source_tex");
  shader->source_mix = glGetUniformLocation(prog, "source_mix");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->tex_proj = glGetUniformLocation(prog, "tex_proj");

  shader->discard_transparent = glGetUniformLocation(prog, "discard_transparent");
  shader->sample_bounds = sample_clamp ? glGetUniformLocation(prog, "sample_bounds") : -1;

  if (card) {
    shader->persp.card_size = glGetUniformLocation(prog, "card_size");
    shader->persp.radius.top_left = glGetUniformLocation(prog, "radius_top_left");
    shader->persp.radius.top_right = glGetUniformLocation(prog, "radius_top_right");
    shader->persp.radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
    shader->persp.radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");
    shader->persp.border_width = glGetUniformLocation(prog, "border_width");
    shader->persp.border_color = glGetUniformLocation(prog, "border_color");
    shader->persp.halo_width = glGetUniformLocation(prog, "halo_width");
    shader->persp.halo_color = glGetUniformLocation(prog, "halo_color");
    shader->persp.hairline_width = glGetUniformLocation(prog, "hairline_width");
    shader->persp.hairline_color = glGetUniformLocation(prog, "hairline_color");
    return true;
  }

  if (!effects) {
    return true;
  }
  shader->effects.size = glGetUniformLocation(prog, "size");
  shader->effects.position = glGetUniformLocation(prog, "position");
  shader->effects.radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->effects.radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->effects.radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->effects.radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");
  shader->effects.exact_outline = glGetUniformLocation(prog, "exact_outline");
  shader->effects.flare_across = glGetUniformLocation(prog, "flare_across");

  shader->effects.clip_size = glGetUniformLocation(prog, "clip_size");
  shader->effects.clip_position = glGetUniformLocation(prog, "clip_position");
  shader->effects.clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->effects.clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->effects.clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->effects.clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  if (!window_glass) {
    shader->effects.liquid = -1;
    shader->effects.rim = -1;
    shader->effects.lens = -1;
    shader->effects.lens_tex = -1;
    shader->effects.lens_grade = -1;
    shader->effects.lens_grade_tf = -1;
    shader->effects.bend_inside = -1;
    shader->effects.liquid_texel = -1;
    shader->effects.liquid_size = -1;
    shader->effects.liquid_position = -1;
    shader->effects.liquid_radius = -1;
    shader->effects.liquid_rotation = -1;
    shader->effects.liquid_scale = -1;
    shader->effects.light = -1;
    shader->effects.liquid_count = -1;
    shader->effects.liquid_shapes = -1;
    shader->effects.liquid_radii = -1;
    shader->effects.liquid_merge = -1;
    return true;
  }
  shader->effects.liquid = glGetUniformLocation(prog, "liquid");
  shader->effects.rim = glGetUniformLocation(prog, "rim");
  shader->effects.lens = glGetUniformLocation(prog, "lens");
  shader->effects.lens_tex = glGetUniformLocation(prog, "lens_tex");
  shader->effects.lens_grade = glGetUniformLocation(prog, "lens_grade");
  shader->effects.lens_grade_tf = glGetUniformLocation(prog, "lens_grade_tf");
  shader->effects.bend_inside = glGetUniformLocation(prog, "bend_inside");
  shader->effects.liquid_texel = glGetUniformLocation(prog, "liquid_texel");
  shader->effects.liquid_size = glGetUniformLocation(prog, "liquid_size");
  shader->effects.liquid_position = glGetUniformLocation(prog, "liquid_position");
  shader->effects.liquid_radius = glGetUniformLocation(prog, "liquid_radius");
  shader->effects.liquid_rotation = glGetUniformLocation(prog, "liquid_rotation");
  shader->effects.liquid_scale = glGetUniformLocation(prog, "liquid_scale");
  shader->effects.light = glGetUniformLocation(prog, "light");
  shader->effects.liquid_count = glGetUniformLocation(prog, "liquid_count");
  shader->effects.liquid_shapes = glGetUniformLocation(prog, "liquid_shapes");
  shader->effects.liquid_radii = glGetUniformLocation(prog, "liquid_radii");
  shader->effects.liquid_merge = glGetUniformLocation(prog, "liquid_merge");

  return true;
}

bool link_output_program(struct output_shader* shader) {
  GLuint prog;
  shader->program = prog = link_program(output_frag_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->tex_proj = glGetUniformLocation(prog, "tex_proj");
  shader->tex = glGetUniformLocation(prog, "tex");
  shader->matrix = glGetUniformLocation(prog, "color_matrix");
  shader->inverse_eotf = glGetUniformLocation(prog, "inverse_eotf");
  shader->lut = glGetUniformLocation(prog, "lut");
  shader->lut_dim = glGetUniformLocation(prog, "lut_dim");
  shader->has_lut = glGetUniformLocation(prog, "has_lut");
  shader->lut_3d = glGetUniformLocation(prog, "lut_3d");
  shader->lut_3d_dim = glGetUniformLocation(prog, "lut_3d_dim");
  shader->has_lut_3d = glGetUniformLocation(prog, "has_lut_3d");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  return true;
}

static void load_shadow_mask_uniforms(GLuint prog, struct shadow_mask_uniforms* mask) {
  mask->texture = glGetUniformLocation(prog, "shadow_mask");
  mask->scale = glGetUniformLocation(prog, "mask_scale");
  mask->slice_half = glGetUniformLocation(prog, "slice_half");
  mask->reach = glGetUniformLocation(prog, "mask_reach");
  mask->extent = glGetUniformLocation(prog, "mask_extent");
  mask->buffer = glGetUniformLocation(prog, "mask_buffer");
}

bool link_box_shadow_program(struct box_shadow_shader* shader, bool baked) {
  static const char kBakedDefine[] = "#define SHADOW_BAKED\n";
  GLchar shadow_src
      [sizeof(kBakedDefine)
       + sizeof(shadow_integral_frag_src)
       + sizeof(box_shadow_frag_src)
       + sizeof(corner_alpha_frag_src)
       + 2];
  snprintf(
      shadow_src, sizeof(shadow_src), "%s%s\n%s\n%s", baked ? kBakedDefine : "", shadow_integral_frag_src,
      box_shadow_frag_src, corner_alpha_frag_src
  );

  GLuint prog;
  shader->program = prog = link_program(shadow_src);
  if (!shader->program) {
    return false;
  }
  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->position = glGetUniformLocation(prog, "position");
  shader->size = glGetUniformLocation(prog, "size");
  shader->blur_sigma = glGetUniformLocation(prog, "blur_sigma");
  shader->inset = glGetUniformLocation(prog, "inset");
  shader->corner_radius = glGetUniformLocation(prog, "corner_radius");
  shader->clip_position = glGetUniformLocation(prog, "clip_position");
  shader->clip_size = glGetUniformLocation(prog, "clip_size");
  shader->clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  load_shadow_mask_uniforms(prog, &shader->mask);

  return true;
}

bool link_box_shadow_persp_program(struct box_shadow_persp_shader* shader) {
  GLchar frag_src[sizeof(shadow_integral_frag_src) + sizeof(box_shadow_persp_frag_src) + 1];
  snprintf(frag_src, sizeof(frag_src), "%s\n%s", shadow_integral_frag_src, box_shadow_persp_frag_src);

  GLuint prog;
  shader->program = prog = link_program_with_vert(common_persp_vert_src, frag_src);
  if (!shader->program) {
    return false;
  }
  shader->mvp = glGetUniformLocation(prog, "mvp");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->card_size = glGetUniformLocation(prog, "card_size");
  shader->shadow_offset = glGetUniformLocation(prog, "shadow_offset");
  shader->blur_sigma = glGetUniformLocation(prog, "blur_sigma");
  shader->corner_radius = glGetUniformLocation(prog, "corner_radius");
  load_shadow_mask_uniforms(prog, &shader->mask);
  return true;
}

bool link_blur1_program(struct blur_shader* shader) {
  GLuint prog;
  shader->program = prog = link_program(blur1_frag_src);
  if (!shader->program) {
    return false;
  }
  shader->proj = glGetUniformLocation(prog, "proj");
  shader->tex = glGetUniformLocation(prog, "tex");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->tex_proj = glGetUniformLocation(prog, "tex_proj");
  shader->radius = glGetUniformLocation(prog, "radius");
  shader->halfpixel = glGetUniformLocation(prog, "halfpixel");
  shader->sample_bounds = glGetUniformLocation(prog, "sample_bounds");
  shader->level_scale = glGetUniformLocation(prog, "level_scale");

  return true;
}

// Links one variant of blur2.frag and loads the uniforms every variant shares.
static bool link_blur2_variant(
    struct blur2_with_effects_shader* shader, bool effects, bool composite, bool corners, bool flares, bool glass,
    bool interior
) {
  GLchar frag_src_part[sizeof(blur2_frag_src)];
  GLchar frag_src[sizeof(frag_src_part) + sizeof(kFlaresDefine) + sizeof(corner_alpha_frag_src) + 3];
  snprintf(frag_src_part, sizeof(frag_src_part), blur2_frag_src, effects, composite, corners, glass, !interior);
  snprintf(
      frag_src, sizeof(frag_src), "%s\n%s%s\n", frag_src_part, corners && flares ? kFlaresDefine : "",
      corners ? corner_alpha_frag_src : ""
  );

  GLuint prog;
  shader->base.program = prog = link_program(frag_src);
  if (!shader->base.program) {
    return false;
  }

  shader->base.proj = glGetUniformLocation(prog, "proj");
  shader->base.tex = glGetUniformLocation(prog, "tex");
  shader->base.pos_attrib = glGetAttribLocation(prog, "pos");
  shader->base.tex_proj = glGetUniformLocation(prog, "tex_proj");
  shader->base.radius = glGetUniformLocation(prog, "radius");
  shader->base.halfpixel = glGetUniformLocation(prog, "halfpixel");
  shader->base.sample_bounds = glGetUniformLocation(prog, "sample_bounds");
  shader->base.level_scale = glGetUniformLocation(prog, "level_scale");
  shader->base.single_tap = glGetUniformLocation(prog, "single_tap");

  shader->linear = glGetUniformLocation(prog, "linear");
  shader->noise = glGetUniformLocation(prog, "noise");
  shader->brightness = glGetUniformLocation(prog, "brightness");
  shader->contrast = glGetUniformLocation(prog, "contrast");
  shader->saturation = glGetUniformLocation(prog, "saturation");

  return true;
}

bool link_blur2_program(struct blur_shader* shader) {
  struct blur2_with_effects_shader variant;
  if (!link_blur2_variant(&variant, false, false, false, false, false, false)) {
    return false;
  }
  *shader = variant.base;
  return true;
}

bool link_blur2_with_effects_program(struct blur2_with_effects_shader* shader) {
  return link_blur2_variant(shader, true, false, false, false, false, false);
}

static bool link_blur2_composite_program(
    struct blur2_composite_shader* shader, bool effects, bool corners, bool flares, bool glass, bool interior
) {
  if (!link_blur2_variant(&shader->blur, effects, true, corners, flares, glass, interior)) {
    return false;
  }
  GLuint prog = shader->blur.base.program;
  shader->alpha = glGetUniformLocation(prog, "alpha");
  shader->clamp_level = glGetUniformLocation(prog, "clamp_level");

  shader->corners.size = glGetUniformLocation(prog, "size");
  shader->corners.position = glGetUniformLocation(prog, "position");
  shader->corners.radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->corners.radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->corners.radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->corners.radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");
  shader->corners.exact_outline = glGetUniformLocation(prog, "exact_outline");
  shader->corners.flare_across = glGetUniformLocation(prog, "flare_across");

  shader->corners.clip_size = glGetUniformLocation(prog, "clip_size");
  shader->corners.clip_position = glGetUniformLocation(prog, "clip_position");
  shader->corners.clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->corners.clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->corners.clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->corners.clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");

  shader->glass.liquid = glGetUniformLocation(prog, "liquid");
  shader->glass.rim = glGetUniformLocation(prog, "rim");
  shader->glass.lens = glGetUniformLocation(prog, "lens");
  shader->glass.lens_tex = glGetUniformLocation(prog, "lens_tex");
  shader->glass.tint_mix = glGetUniformLocation(prog, "tint_mix");
  shader->glass.liquid_texel = glGetUniformLocation(prog, "liquid_texel");
  shader->glass.liquid_size = glGetUniformLocation(prog, "liquid_size");
  shader->glass.liquid_position = glGetUniformLocation(prog, "liquid_position");
  shader->glass.liquid_radius = glGetUniformLocation(prog, "liquid_radius");
  shader->glass.liquid_rotation = glGetUniformLocation(prog, "liquid_rotation");
  shader->glass.liquid_scale = glGetUniformLocation(prog, "liquid_scale");
  shader->glass.light = glGetUniformLocation(prog, "light");
  shader->glass.liquid_count = glGetUniformLocation(prog, "liquid_count");
  shader->glass.liquid_shapes = glGetUniformLocation(prog, "liquid_shapes");
  shader->glass.liquid_radii = glGetUniformLocation(prog, "liquid_radii");
  shader->glass.liquid_merge = glGetUniformLocation(prog, "liquid_merge");

  return true;
}

static bool link_glass_program(struct glass_shader* shader) {
  GLchar frag_src_part[sizeof(glass_frag_src)];
  GLchar frag_src[sizeof(frag_src_part) + sizeof(kFlaresDefine) + sizeof(corner_alpha_frag_src) + 3];
  static const int edges[] = {
      [GLASS_INTERIOR] = 0, [GLASS_EDGE] = 1, [GLASS_SHAPED] = 1, [GLASS_MAPPED] = 2, [GLASS_OUTLINE] = 3
  };
  const enum glass_part part = shader->variant.part;
  snprintf(frag_src_part, sizeof(frag_src_part), glass_frag_src, edges[part], part == GLASS_SHAPED);
  snprintf(
      frag_src, sizeof(frag_src), "%s\n%s%s\n", frag_src_part, part == GLASS_EDGE ? kFlaresDefine : "",
      part != GLASS_INTERIOR ? corner_alpha_frag_src : ""
  );
  GLuint prog = link_program(frag_src);
  shader->program = prog;
  if (prog == 0) {
    return false;
  }
  shader->proj = glGetUniformLocation(prog, "proj");
  shader->tex_proj = glGetUniformLocation(prog, "tex_proj");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->tex = glGetUniformLocation(prog, "tex");
  shader->reads = glGetUniformLocation(prog, "glass_reads");
  shader->alpha = glGetUniformLocation(prog, "alpha");
  shader->radius = glGetUniformLocation(prog, "radius");
  shader->halfpixel = glGetUniformLocation(prog, "halfpixel");
  shader->sample_bounds = glGetUniformLocation(prog, "sample_bounds");
  shader->level_scale = glGetUniformLocation(prog, "level_scale");
  shader->single_tap = glGetUniformLocation(prog, "single_tap");
  shader->source_tex = glGetUniformLocation(prog, "source_tex");
  shader->source_mix = glGetUniformLocation(prog, "source_mix");
  shader->shape_tex = glGetUniformLocation(prog, "shape_tex");
  shader->shape_box = glGetUniformLocation(prog, "shape_box");
  shader->shape_proj = glGetUniformLocation(prog, "shape_proj");
  shader->shape_spread = glGetUniformLocation(prog, "shape_spread");
  shader->shape_turn = glGetUniformLocation(prog, "shape_turn");
  shader->front_tex = glGetUniformLocation(prog, "front_tex");
  shader->front_strength = glGetUniformLocation(prog, "front_strength");
  shader->white = glGetUniformLocation(prog, "glass_white");
  shader->black = glGetUniformLocation(prog, "glass_black");
  shader->state = glGetUniformLocation(prog, "glass_state");
  shader->linear = glGetUniformLocation(prog, "glass_linear");
  shader->texel = glGetUniformLocation(prog, "glass_texel");
  shader->scale = glGetUniformLocation(prog, "glass_scale");
  shader->edge = glGetUniformLocation(prog, "glass_edge");
  shader->line = glGetUniformLocation(prog, "glass_line");
  shader->up = glGetUniformLocation(prog, "glass_up");
  shader->light = glGetUniformLocation(prog, "light");
  shader->count = glGetUniformLocation(prog, "glass_count");
  shader->shapes = glGetUniformLocation(prog, "glass_shapes");
  shader->radii = glGetUniformLocation(prog, "glass_radii");
  shader->merge = glGetUniformLocation(prog, "glass_merge");
  shader->rotation = glGetUniformLocation(prog, "glass_rotation");
  shader->size = glGetUniformLocation(prog, "size");
  shader->position = glGetUniformLocation(prog, "position");
  shader->corners.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->corners.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->corners.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->corners.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");
  shader->exact_outline = glGetUniformLocation(prog, "exact_outline");
  shader->flare_across = glGetUniformLocation(prog, "flare_across");
  shader->clip_size = glGetUniformLocation(prog, "clip_size");
  shader->clip_position = glGetUniformLocation(prog, "clip_position");
  shader->clip_corners.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->clip_corners.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->clip_corners.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->clip_corners.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  shader->outline_map = glGetUniformLocation(prog, "outline_map");
  shader->outline_texel = glGetUniformLocation(prog, "outline_texel");
  shader->outline_place = glGetUniformLocation(prog, "outline_place");
  shader->outline_size = glGetUniformLocation(prog, "outline_size");
  shader->outline_width = glGetUniformLocation(prog, "outline_width");
  shader->outline_reach = glGetUniformLocation(prog, "outline_reach");
  return true;
}

bool ensure_glass_program(struct glass_shader* shader) {
  if (program_claim(&shader->variant.state)) {
    const bool linked = link_glass_program(shader);
    if (!linked) {
      wlr_log(WLR_ERROR, "Could not link glass shader (part %d)", shader->variant.part);
    }
    program_settle(&shader->variant.state, linked);
  }
  return shader->variant.state == PROGRAM_READY;
}

bool ensure_tex_program(struct tex_shader* shader) {
  struct tex_shader_variant* v = &shader->variant;
  if (program_claim(&v->state)) {
    const bool linked = link_tex_program(
        shader, v->source, v->effects, v->sample_clamp, v->flares, v->perspective, v->content, v->curve, v->window_glass
    );
    if (!linked) {
      wlr_log(
          WLR_ERROR,
          "Could not link tex shader (source %d effects %d clamp %d flares %d persp %d content %d curve %d glass %d)",
          v->source, v->effects, v->sample_clamp, v->flares, v->perspective, v->content, v->curve, v->window_glass
      );
    }
    program_settle(&v->state, linked);
  }
  return v->state == PROGRAM_READY;
}

bool fill_tex_program(struct tex_shader* shader) {
  const struct tex_shader_variant* v = &shader->variant;
  struct tex_shader scratch = {0};
  fill_only = true;
  link_tex_program(
      &scratch, v->source, v->effects, v->sample_clamp, v->flares, v->perspective, v->content, v->curve, v->window_glass
  );
  fill_only = false;
  glDeleteProgram(scratch.program);
  return true;
}

bool fill_glass_program(struct glass_shader* shader) {
  struct glass_shader scratch = {.variant = {.part = shader->variant.part}};
  fill_only = true;
  link_glass_program(&scratch);
  fill_only = false;
  glDeleteProgram(scratch.program);
  return true;
}

bool fill_rare_programs(void) {
  struct quad_grad_shader grad = {0};
  struct quad_grad_round_shader grad_round = {0};
  struct output_shader output = {0};
  struct box_shadow_persp_shader persp = {0};
  fill_only = true;
  link_quad_grad_program(&grad, GRADIENT_MIN_COLORS);
  link_quad_grad_round_program(&grad_round, GRADIENT_MIN_COLORS);
  link_output_program(&output);
  link_box_shadow_persp_program(&persp);
  fill_only = false;
  glDeleteProgram(grad.program);
  glDeleteProgram(grad_round.program);
  glDeleteProgram(output.program);
  glDeleteProgram(persp.program);
  return true;
}

bool fill_blur2_composite_program(struct blur2_composite_shader* shader) {
  const struct blur2_composite_variant* v = &shader->variant;
  struct blur2_composite_shader scratch = {0};
  fill_only = true;
  link_blur2_composite_program(&scratch, v->effects, v->corners, v->flares, v->glass, v->interior);
  fill_only = false;
  glDeleteProgram(scratch.blur.base.program);
  return true;
}

bool ensure_blur2_composite_program(struct blur2_composite_shader* shader) {
  struct blur2_composite_variant* v = &shader->variant;
  if (program_claim(&v->state)) {
    const bool linked = link_blur2_composite_program(shader, v->effects, v->corners, v->flares, v->glass, v->interior);
    if (!linked) {
      wlr_log(WLR_ERROR, "Could not link blur composite shader (effects %d corners %d flares %d glass %d interior %d)",
          v->effects, v->corners, v->flares, v->glass, v->interior);
    }
    program_settle(&v->state, linked);
  }
  return v->state == PROGRAM_READY;
}
