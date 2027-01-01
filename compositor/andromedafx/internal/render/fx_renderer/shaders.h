#ifndef _FX_SHADERS_H
#define _FX_SHADERS_H

#include "types/fx/clipped_region.h"

#include <GLES2/gl2.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <andromedafx/types/fx/clipped_region.h>
#include <wayland-server-core.h>

struct fx_renderer;

#include "render/fx_renderer/effect.h"

// Frees what the driver keeps for compiling, when this thread compiled since the last call.
void release_shader_compiler(void);

GLuint link_program_with_vert(const GLchar* vert_src, const GLchar* frag_src);
GLuint link_program(const GLchar* frag_src);

// A program linked on demand: by the thread that draws with it or by the warm-up (program_warmup.h), whichever claims
// it first. The other fields of its shader belong to that thread until the state is ready.
enum program_state { PROGRAM_UNLINKED, PROGRAM_LINKING, PROGRAM_READY, PROGRAM_FAILED };

// True: the caller links the program now and ends with program_settle. False: it is ready or failed; a link that runs on
// another thread has ended.
bool program_claim(_Atomic(enum program_state)* state);
void program_settle(_Atomic(enum program_state)* state, bool linked);
static inline bool program_ready(const _Atomic(enum program_state)* state) {
  return atomic_load_explicit(state, memory_order_acquire) == PROGRAM_READY;
}

// Needs the renderer's context current.
void program_cache_init(const char* exts);
bool program_cache_usable(void);

bool check_gl_ext(const char* exts, const char* ext);

void load_gl_proc(void* proc_ptr, const char* name);

enum fx_tex_shader_source {
  SHADER_SOURCE_TEXTURE_RGBA = 1,
  SHADER_SOURCE_TEXTURE_RGBX = 2,
  SHADER_SOURCE_TEXTURE_EXTERNAL = 3,
};

struct shader_corner_radii {
  GLint top_left;
  GLint top_right;
  GLint bottom_left;
  GLint bottom_right;
};

void uniform_corner_radii_set(const struct shader_corner_radii* uniform, const struct fx_corner_fradii* corners);

struct quad_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;

  // Only used for the effects shader
  struct {
    GLint clip_size;
    GLint clip_position;
    struct shader_corner_radii clip_radius;
  } effects;
};

bool link_quad_program(struct quad_shader* shader, bool clip);

// The smallest color array a gradient program is linked for.
#define GRADIENT_MIN_COLORS 16

struct quad_grad_shader {
  int max_len;

  GLuint program;
  GLint proj;
  GLint colors;
  GLint size;
  GLint degree;
  GLint grad_box;
  GLint pos_attrib;
  GLint linear;
  GLint origin;
  GLint count;
  GLint blend;
};

bool link_quad_grad_program(struct quad_grad_shader* shader, int max_len);

struct quad_round_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint size;
  GLint position;

  struct shader_corner_radii radius;

  GLint clip_size;
  GLint clip_position;
  struct shader_corner_radii clip_radius;

  GLint fade;
  GLint fade_from;
  GLint fade_to;

  GLint border_width;
  GLint border_inner_width;
  GLint border_inner_color;
};

bool link_quad_round_program(struct quad_round_shader* shader);

struct border_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint clip_size;
  GLint clip_position;
  struct shader_corner_radii inner_radius;
  struct shader_corner_radii seam_radius;
  struct shader_corner_radii outer_radius;
  GLint inner_width;
  GLint outer_width;
  GLint inner_color;
};

bool link_border_program(struct border_shader* shader);

struct quad_grad_round_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint size;
  GLint position;

  GLint colors;
  GLint grad_size;
  GLint degree;
  GLint grad_box;
  GLint linear;
  GLint origin;
  GLint count;
  GLint blend;

  struct shader_corner_radii radius;

  int max_len;
};

bool link_quad_grad_round_program(struct quad_grad_round_shader* shader, int max_len);

// What a perspective program draws: the whole card with its rounded edge, ring and hairline, or only the plain texture
// of the part clear of them.
enum fx_tex_perspective {
  FX_TEX_FLAT,
  FX_TEX_PERSPECTIVE_CARD,
  FX_TEX_PERSPECTIVE_BODY,
};

// Link parameters of a variant that links on its first draw (0 program until then).
struct tex_shader_variant {
  enum fx_tex_shader_source source;
  bool effects;
  bool sample_clamp;
  bool flares;
  enum fx_tex_perspective perspective;
  bool content;
  bool curve;
  bool window_glass;
  _Atomic(enum program_state) state;
};

struct tex_shader {
  GLuint program;
  struct tex_shader_variant variant;
  GLint proj;
  GLint mvp;
  GLint tex_proj;
  GLint tex;
  GLint alpha;
  GLint source_tf;
  GLint primaries_matrix;
  GLint lum_multiplier;
  GLint source_luminances;
  GLint curve_line;
  GLint curve_toe;
  GLint curve_knee;
  GLint target_tf;
  GLint map_hdr_to_sdr;
  GLint tint_mix;
  GLint source_tex;
  GLint source_mix;
  GLint pos_attrib;

  GLint discard_transparent;
  GLint sample_bounds;

  // -1 outside the CONTENT programs
  struct {
    GLint proj;
    GLint tex;
    GLint alpha;
    GLint corners;
    GLint solid;
  } content;

  // Only used for the effects shader
  struct {
    GLint size;
    GLint position;
    struct shader_corner_radii radius;
    GLint exact_outline;
    GLint flare_across; // -1 outside the CORNER_FLARES programs

    GLint clip_size;
    GLint clip_position;
    struct shader_corner_radii clip_radius;
    GLint liquid;
    GLint rim;
    GLint lens;
    GLint lens_tex;
    GLint lens_grade;
    GLint lens_grade_tf;
    GLint bend_inside;
    GLint liquid_texel;
    GLint liquid_size;
    GLint liquid_position;
    GLint liquid_radius;
    GLint liquid_rotation;
    GLint liquid_scale;
    GLint light;
    GLint liquid_count;
    GLint liquid_shapes;
    GLint liquid_radii;
    GLint liquid_merge;
  } effects;

  struct {
    GLint card_size;
    struct shader_corner_radii radius;
    GLint border_width;
    GLint border_color;
    GLint halo_width;
    GLint halo_color;
    GLint hairline_width;
    GLint hairline_color;
  } persp;
};

// Links the recorded variant if it has no program yet: each linked variant holds about 0.6 MiB of driver memory.
// A failed link is logged once and never retried.
bool ensure_tex_program(struct tex_shader* shader);
bool fill_tex_program(struct tex_shader* shader);

struct output_shader {
  GLuint program;
  GLint proj;
  GLint tex_proj;
  GLint tex;
  GLint matrix;
  GLint inverse_eotf;
  GLint lut;
  GLint lut_dim;
  GLint has_lut;
  GLint lut_3d;
  GLint lut_3d_dim;
  GLint has_lut_3d;
  GLint pos_attrib;
};

bool link_output_program(struct output_shader* shader);

// A shadow's baked mask (baked_shadow in shadow_integral.frag).
struct shadow_mask_uniforms {
  GLint texture;
  GLint scale;
  GLint slice_half;
  GLint reach;
  GLint extent;
  GLint buffer;
};

struct box_shadow_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint position;
  GLint size;
  GLint blur_sigma;
  GLint inset;
  GLint corner_radius;

  GLint clip_position;
  GLint clip_size;
  struct shader_corner_radii clip_radius;
  struct shadow_mask_uniforms mask;
};

// `baked`: the variant that reads the shadow from its mask instead of integrating it.
bool link_box_shadow_program(struct box_shadow_shader* shader, bool baked);

// Shadow evaluated in card-local pixels on the perspective quad.
struct box_shadow_persp_shader {
  GLuint program;
  GLint mvp;
  GLint color;
  GLint pos_attrib;
  GLint card_size;
  GLint shadow_offset;
  GLint blur_sigma;
  GLint corner_radius;
  struct shadow_mask_uniforms mask;
};

bool link_box_shadow_persp_program(struct box_shadow_persp_shader* shader);

struct blur_shader {
  GLuint program;
  GLint proj;
  GLint tex_proj;
  GLint tex;
  GLint pos_attrib;
  GLint radius;
  GLint halfpixel;
  GLint sample_bounds;
  GLint level_scale;
  GLint single_tap; // blur2 only
};

bool link_blur1_program(struct blur_shader* shader);
bool link_blur2_program(struct blur_shader* shader);

struct blur2_with_effects_shader {
  struct blur_shader base;
  GLint linear;
  GLint noise;
  GLint brightness;
  GLint contrast;
  GLint saturation;
};

bool link_blur2_with_effects_program(struct blur2_with_effects_shader* shader);

// The final blur upsample drawn straight into the pass target. The effects
// uniforms are -1 without blur effects, the corner ones without corners.
struct blur2_composite_variant {
  bool effects;
  bool corners;
  bool flares;
  bool glass;
  bool interior; // glass only: draws just the part past its rim band and corners (glass_interior)
  _Atomic(enum program_state) state;
};

struct blur2_composite_shader {
  struct blur2_with_effects_shader blur;
  struct blur2_composite_variant variant;
  GLint alpha;
  GLint clamp_level;

  struct {
    GLint size;
    GLint position;
    struct shader_corner_radii radius;
    GLint exact_outline;
    GLint flare_across; // -1 outside the CORNER_FLARES programs

    GLint clip_size;
    GLint clip_position;
    struct shader_corner_radii clip_radius;
  } corners;

  // -1 outside the glass variants.
  struct {
    GLint liquid;
    GLint rim;
    GLint lens;
    GLint lens_tex;
    GLint tint_mix;
    GLint liquid_texel;
    GLint liquid_size;
    GLint liquid_position;
    GLint liquid_radius;
    GLint liquid_rotation;
    GLint liquid_scale;
    GLint light;
    GLint liquid_count;
    GLint liquid_shapes;
    GLint liquid_radii;
    GLint liquid_merge;
  } glass;
};

bool ensure_blur2_composite_program(struct blur2_composite_shader* shader);
bool fill_blur2_composite_program(struct blur2_composite_shader* shader);

// Samples a backdrop (backdrop_probe.h): one point per sample pixel of a prepared level, or the mean and spread of a
// whole cell of a frame.
struct probe_shader {
  GLuint program;
  bool cell;
  _Atomic(enum program_state) state;
  GLint pos;
  GLint src;
  GLint turned;
  GLint tex;
};

bool ensure_probe_program(struct probe_shader* shader);

// The flat face past the bezel and corners (glass_interior), the face with its outline (plain or flared), the face in
// the shape of a texture (with or without something standing in front of it), the face with an outline read from its
// map, and that map.
enum glass_part {
  GLASS_INTERIOR,
  GLASS_EDGE,
  GLASS_SHAPED,
  GLASS_MAPPED,
  GLASS_OUTLINE,
  GLASS_PARTS,
};
// Runtime value of glass_reads in glass.frag: finished blur, half-resolution level, or that level already toned.
enum glass_source { GLASS_FINISHED, GLASS_LEVEL, GLASS_TONED };

// glass.frag. A uniform its part has no use for is -1.
struct glass_shader {
  GLuint program;
  struct {
    enum glass_part part;
    _Atomic(enum program_state) state;
  } variant;
  GLint proj;
  GLint tex_proj;
  GLint pos_attrib;
  GLint tex;
  GLint reads;
  GLint shape_tex;
  GLint shape_box;
  GLint shape_proj;
  GLint shape_spread;
  GLint shape_turn;
  GLint front_tex;
  GLint front_strength;
  GLint alpha;
  GLint radius;
  GLint halfpixel;
  GLint sample_bounds;
  GLint level_scale;
  GLint single_tap;
  GLint source_tex;
  GLint source_mix;
  GLint white;
  GLint black;
  GLint state;
  GLint linear;
  GLint texel;
  GLint scale;
  GLint edge;
  GLint line;
  GLint up;
  GLint light;
  GLint count;
  GLint shapes;
  GLint radii;
  GLint merge;
  GLint rotation;
  GLint size;
  GLint position;
  struct shader_corner_radii corners;
  GLint exact_outline;
  GLint flare_across;
  GLint clip_size;
  GLint clip_position;
  struct shader_corner_radii clip_corners;
  GLint outline_map;
  GLint outline_texel;
  GLint outline_place;
  GLint outline_size;
  GLint outline_width;
  GLint outline_reach;
};

// Links the recorded variant if it has no program yet; a failed link is logged once and never retried.
bool ensure_glass_program(struct glass_shader* shader);
bool fill_glass_program(struct glass_shader* shader);
// The programs that link at their first draw: gradients, the output transform and the perspective shadow.
bool fill_rare_programs(void);

#endif
