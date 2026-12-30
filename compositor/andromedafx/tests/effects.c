// Effect program kinds, generic uniforms, and the composition slots, rendered
// on a headless output. Each case name is a meson test; the executable
// returns 77 without an FP16-capable render node.
#include "andromedafx/render/effect.h"
#include "andromedafx/render/frame_stats.h"
#include "andromedafx/render/pass.h"
#include "render/fx_renderer/backdrop_probe.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_render_thread.h"
#include "render/pass.h"
#include "render_fixture.h"
#include "types/format_view.h"
#include "util/time.h"

#include <math.h>
#include <stdarg.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

static const char* const kSources[] = {
    [FX_EFFECT_ANIMATION] = "vec4 animation(vec2 uv) { return vec4(uv.x, andromeda_clamped_progress, 0.0, 1.0); }",
    [FX_EFFECT_BORDER] =
        "vec4 border(vec2 uv) { return vec4(andromeda_border_distance(uv) < 0.0 ? 1.0 : 0.0, 0.0, 0.0, 1.0); }",
    [FX_EFFECT_WINDOW] = "vec4 window(vec2 uv) { return andromeda_sample(uv).bgra; }",
    [FX_EFFECT_SCREEN] = "vec4 screen(vec2 uv) { return andromeda_sample(uv) * 0.5; }",
    [FX_EFFECT_CURSOR] = "vec4 cursor(vec2 uv) { return vec4(andromeda_pointer, 0.0, 1.0); }",
};

static bool test_kinds(struct fixture* fixture) {
  bool ok = true;
  for (int kind = FX_EFFECT_ANIMATION; kind <= FX_EFFECT_CURSOR; kind++) {
    struct fx_effect_shader* shader = fx_effect_shader_create(fixture->renderer, kind, kSources[kind], "kinds");
    ok &= check(shader != NULL, "every kind compiles its own entry point");
    ok &= check(shader == NULL || fx_effect_shader_kind(shader) == (enum fx_effect_kind)kind, "kind is retained");
    fx_effect_shader_unref(shader);
  }
  // A source for the wrong kind has no entry point and must be rejected, not silently accepted.
  struct fx_effect_shader* wrong =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kSources[FX_EFFECT_ANIMATION], "wrong-kind");
  ok &= check(wrong == NULL, "a border program without vec4 border(vec2) is rejected");
  fx_effect_shader_unref(wrong);
  return ok;
}

static bool test_reads(struct fixture* fixture) {
  struct fx_effect_shader* timed = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return andromeda_sample(uv) * (0.5 + 0.5 * sin(andromeda_time)); }", "reads-time"
  );
  struct fx_effect_shader* still = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return andromeda_sample(uv); }", "reads-none"
  );
  bool ok = check(timed != NULL && still != NULL, "both window programs compile");
  if (ok) {
    ok &= check(fx_effect_shader_reads(timed, "andromeda_time"), "andromeda_time is an active uniform");
    ok &= check(!fx_effect_shader_reads(still, "andromeda_time"), "an unused andromeda_time is eliminated");
    ok &= check(!fx_effect_shader_reads(still, "no_such_uniform"), "unknown names are not read");
  }
  fx_effect_shader_unref(timed);
  fx_effect_shader_unref(still);
  return ok;
}

// Renders `shader` over a 16x16 capture of a solid magenta rect and returns the
// centre pixel through `out` (B, G, R, A).
static bool render_animation(
    struct fixture* fixture, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    int expand, uint8_t out[4]
) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(target != NULL, "target buffer")) {
    return false;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "pass")) {
    wlr_buffer_drop(target);
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  bool ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "offscreen buffers");
  ok &= check(fx_render_pass_begin_animation(fx_pass), "capture begins");
  const struct wlr_box box = {.x = 4, .y = 4, .width = 8, .height = 8};
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = box, .color = {.r = 1, .g = 0, .b = 1, .a = 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE
      }
  );
  fx_render_pass_end_animation(fx_pass, shader, parameters, &box, &box, WL_OUTPUT_TRANSFORM_NORMAL, NULL, expand);
  ok &= check(wlr_render_pass_submit(pass), "submit");
  ok &= fixture_read_pixel(fixture, target, 8, 8, out);
  wlr_buffer_drop(target);
  return ok;
}

// Long-running effects feed large angles into the GPU's native trigonometry.
// On Intel these can stop following the angle or collapse a rotation entirely.
// Check rendered values against CPU math, including every GLSL overload and
// negative angles, without depending on a particular cursor's artwork.
static bool test_long_running_trig(struct fixture* fixture) {
  static const char* const sources[] = {
      "const float zero = sin(0.0); const float one = cos(0.0);\n"
      "vec4 animation(vec2 uv) { float a = andromeda_time * 1.8 + zero; "
      "return vec4(0.5 + 0.5 * vec3(sin(a), cos(a), sin(-a)), one); }",
      "vec4 animation(vec2 uv) { float a = andromeda_time * 1.8; "
      "vec2 s = sin(vec2(a, -a)); vec2 c = cos(vec2(a, -a)); "
      "return vec4(0.5 + 0.5 * vec3(s.x, c.y, s.y), 1.0); }",
      "vec4 animation(vec2 uv) { float a = andromeda_time * 1.8; "
      "vec3 s = sin(vec3(a, a + 1.0, -a)); vec3 c = cos(vec3(-a, a, a + 1.0)); "
      "return vec4(0.5 + 0.5 * vec3(s.x, c.y, s.z), 1.0); }",
      "vec4 animation(vec2 uv) { float a = andromeda_time * 1.8; "
      "vec4 s = sin(vec4(a + 1.0, a, a + 2.0, -a)); vec4 c = cos(vec4(a + 1.0, -a, a, a + 2.0)); "
      "return vec4(0.5 + 0.5 * vec3(s.y, c.z, s.w), 1.0); }",
  };
  static const float times[] = {0.0f, 1.0f, -1.0f, 63320.0f, 63320.125f, 63320.25f, -63320.0f, 100000.0f};
  bool ok = true;
  for (unsigned kind = 0; kind < sizeof(sources) / sizeof(sources[0]); kind++) {
    struct fx_effect_shader* shader =
        fx_effect_shader_create(fixture->renderer, FX_EFFECT_ANIMATION, sources[kind], "long-running-trig");
    if (!check(shader != NULL, "trigonometry overload compiles")) {
      return false;
    }
    struct fx_animation_parameters parameters = {0};
    struct fx_uniform* time = fx_parameters_add_uniform(&parameters, "andromeda_time", FX_UNIFORM_FLOAT, 1);
    for (unsigned i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
      time->floats[0] = times[i];
      uint8_t pixel[4];
      if (!render_animation(fixture, shader, &parameters, 0, pixel)) {
        ok = false;
        break;
      }
      const float angle = times[i] * 1.8f;
      const float expected[] = {sinf(-angle), cosf(angle), sinf(angle)}; // B, G, R
      for (unsigned channel = 0; channel < 3; channel++) {
        const float encoded = 127.5f * (1.0f + expected[channel]);
        if (fabsf(pixel[channel] - encoded) > 3.0f) {
          fprintf(
              stderr, "FAIL: trig overload %u time %.3f channel %u: got %u, expected %.2f\n", kind, times[i], channel,
              pixel[channel], encoded
          );
          ok = false;
        }
      }
    }
    fx_effect_shader_unref(shader);
  }
  return ok;
}

static int clamp_logs;

// Counts the binder's oversized-count message for `pal` on the oversized-count program.
static void count_clamp_logs(enum wlr_log_importance importance, const char* fmt, va_list args) {
  char message[512];
  vsnprintf(message, sizeof(message), fmt, args);
  if (strstr(message, "oversized-count") != NULL && strstr(message, "'pal'") != NULL) {
    clamp_logs++;
  }
  if (importance == WLR_ERROR) {
    fprintf(stderr, "%s\n", message);
  }
}

static int failure_logs;
static const char* failure_log_needle;

// Counts messages containing `failure_log_needle`.
static void count_failure_logs(enum wlr_log_importance importance, const char* fmt, va_list args) {
  char message[512];
  vsnprintf(message, sizeof(message), fmt, args);
  if (strstr(message, failure_log_needle) != NULL) {
    failure_logs++;
  }
}

static bool test_uniforms(struct fixture* fixture) {
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform float gain; uniform vec3 tint; uniform int steps;\n"
      "vec4 animation(vec2 uv) { return vec4(tint * gain * float(steps), 1.0); }",
      "uniforms"
  );
  if (!check(shader != NULL, "uniform program compiles")) {
    return false;
  }
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* gain = fx_parameters_add_uniform(&parameters, "gain", FX_UNIFORM_FLOAT, 1);
  struct fx_uniform* tint = fx_parameters_add_uniform(&parameters, "tint", FX_UNIFORM_VEC3, 1);
  struct fx_uniform* steps = fx_parameters_add_uniform(&parameters, "steps", FX_UNIFORM_INT, 1);
  bool ok = check(gain != NULL && tint != NULL && steps != NULL, "three uniforms fit");
  gain->floats[0] = 0.5f;
  tint->floats[0] = 1.0f;
  tint->floats[1] = 0.0f;
  tint->floats[2] = 0.0f;
  steps->ints[0] = 2;
  uint8_t pixel[4];
  ok &= render_animation(fixture, shader, &parameters, 0, pixel)
      && check(pixel[2] > 250 && pixel[1] < 5 && pixel[0] < 5, "float, vec3 and int uniforms bind by name");

  // A type mismatch is skipped: the uniform keeps its previous value on this
  // program, so `gain` stays 0.5 from the draw above and only `tint` changes.
  struct fx_animation_parameters mismatch = parameters;
  mismatch.uniforms[0].type = FX_UNIFORM_INT; // gain declared float
  mismatch.uniforms[0].ints[0] = 9;
  mismatch.uniforms[1].floats[0] = 0.0f;
  mismatch.uniforms[1].floats[2] = 1.0f; // blue tint
  ok &= render_animation(fixture, shader, &mismatch, 0, pixel)
      && check(pixel[0] > 250 && pixel[2] < 5, "a mismatched uniform is skipped while the others still bind");

  // Unknown names are ignored without failing the draw.
  struct fx_animation_parameters unknown = parameters;
  fx_parameters_add_uniform(&unknown, "missing", FX_UNIFORM_FLOAT, 1);
  ok &= render_animation(fixture, shader, &unknown, 0, pixel)
      && check(pixel[2] > 250, "an unknown uniform name is ignored");
  fx_effect_shader_unref(shader);

  // The palette preamble: andromeda_palette_at wraps over the supplied entries and is transparent black without any.
  struct fx_effect_shader* palette = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return andromeda_palette_at(1.25); }", "palette"
  );
  ok &= check(palette != NULL, "palette program compiles");
  struct fx_animation_parameters colours = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* entries = fx_parameters_add_uniform(&colours, "andromeda_palette", FX_UNIFORM_VEC4, 4);
  struct fx_uniform* count = fx_parameters_add_uniform(&colours, "andromeda_palette_count", FX_UNIFORM_INT, 1);
  ok &= check(entries != NULL && count != NULL, "palette uniforms fit");
  const float table[16] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1, 0, 1};
  memcpy(entries->floats, table, sizeof(table));
  count->ints[0] = 4;
  // t = 1.25 wraps to 0.25 -> entry 1 (green).
  ok &= render_animation(fixture, palette, &colours, 0, pixel)
      && check(pixel[1] > 250 && pixel[2] < 5, "andromeda_palette_at wraps into the palette");
  struct fx_animation_parameters none = {.progress = 1, .linear_progress = 1, .direction = 1};
  ok &= render_animation(fixture, palette, &none, 0, pixel)
      && check(pixel[3] < 5, "without a palette the lookup is transparent black");
  fx_effect_shader_unref(palette);

  // A count above the program's active array size binds the active elements and is logged once per program and name.
  struct fx_effect_shader* oversized = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform vec4 pal[2];\nvec4 animation(vec2 uv) { return vec4(pal[0].r, 0.0, pal[1].b, 1.0); }", "oversized-count"
  );
  ok &= check(oversized != NULL, "oversized-count program compiles");
  struct fx_animation_parameters exact = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* pal_exact = fx_parameters_add_uniform(&exact, "pal", FX_UNIFORM_VEC4, 2);
  ok &= check(pal_exact != NULL, "a count matching the declared array size fits");
  if (pal_exact != NULL) {
    pal_exact->floats[0] = 1.0f;
    pal_exact->floats[3] = 1.0f; // red
  }
  ok &= render_animation(fixture, oversized, &exact, 0, pixel)
      && check(pixel[2] > 250 && pixel[0] < 5, "pal[0] and pal[1] bind when count matches the declared array size");
  struct fx_animation_parameters over = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* pal_over = fx_parameters_add_uniform(&over, "pal", FX_UNIFORM_VEC4, 4);
  ok &= check(pal_over != NULL, "a count larger than the declared array size still fits fx_uniform storage");
  if (pal_over != NULL) {
    const float values[16] = {1, 0, 0, 1, 0, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0, 1}; // red, blue, green, green
    memcpy(pal_over->floats, values, sizeof(values));
  }
  clamp_logs = 0;
  wlr_log_init(WLR_DEBUG, count_clamp_logs);
  ok &= render_animation(fixture, oversized, &over, 0, pixel)
      && check(
            pixel[2] > 250 && pixel[0] > 250 && pixel[1] < 5,
            "an oversized count binds pal[0] and pal[1] from its first two values"
      );
  ok &= render_animation(fixture, oversized, &over, 0, pixel);
  wlr_log_init(WLR_ERROR, NULL);
  ok &= check(clamp_logs == 1, "an oversized count is logged once per program and name");
  fx_effect_shader_unref(oversized);

  // A constant index folds the reads to pal[0], so drivers may report an active size of 1 for a declared pal[2].
  struct fx_effect_shader* folded = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "uniform vec4 pal[2];\nvec4 animation(vec2 uv) { return pal[0]; }",
      "folded-count"
  );
  ok &= check(folded != NULL, "folded-count program compiles");
  struct fx_animation_parameters pair = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* pal_pair = fx_parameters_add_uniform(&pair, "pal", FX_UNIFORM_VEC4, 2);
  ok &= check(pal_pair != NULL, "a two-element palette fits");
  if (pal_pair != NULL) {
    pal_pair->floats[1] = 1.0f;
    pal_pair->floats[3] = 1.0f; // green
    pal_pair->floats[4] = 1.0f;
    pal_pair->floats[7] = 1.0f; // red
  }
  ok &= render_animation(fixture, folded, &pair, 0, pixel)
      && check(pixel[1] > 250 && pixel[2] < 5, "count 2 binds pal[0] when only pal[0] is read");
  fx_effect_shader_unref(folded);

  // A name too long for the cache is skipped, never cached as a truncated alias of a real uniform.
  struct fx_effect_shader* long_name = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform vec4 abcdefghijklmnopqrstuvwxyz0123456789ABCD;\n"
      "uniform float abcdefghijklmnopqrstuvwxyz01234;\n"
      "vec4 animation(vec2 uv) {\n"
      "  return vec4(abcdefghijklmnopqrstuvwxyz01234, 0.0, 0.0, 1.0) + abcdefghijklmnopqrstuvwxyz0123456789ABCD;\n"
      "}",
      "long-name"
  );
  ok &= check(long_name != NULL, "long-uniform-name program compiles");
  ok &= check(
      !fx_effect_shader_reads(long_name, "abcdefghijklmnopqrstuvwxyz0123456789ABCD"),
      "a 40-character uniform name is not cached under a truncated alias"
  );
  ok &= check(
      fx_effect_shader_reads(long_name, "abcdefghijklmnopqrstuvwxyz01234"),
      "the real 31-character uniform sharing that prefix is still cached under its own name"
  );
  unsigned name_matches = 0;
  for (unsigned i = 0; i < long_name->uniform_count; i++) {
    if (strcmp(long_name->uniforms[i].name, "abcdefghijklmnopqrstuvwxyz01234") == 0) {
      name_matches++;
      ok &= check(
          long_name->uniforms[i].type == GL_FLOAT,
          "the cached entry for the 31-character name keeps its declared float type"
      );
    }
  }
  ok &= check(
      name_matches == 1, "the 31-character name is cached exactly once, not aliased by the truncated 40-character name"
  );
  struct fx_animation_parameters named = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* short_uniform =
      fx_parameters_add_uniform(&named, "abcdefghijklmnopqrstuvwxyz01234", FX_UNIFORM_FLOAT, 1);
  ok &= check(short_uniform != NULL, "the 31-character name fits fx_uniform storage");
  if (short_uniform != NULL) {
    short_uniform->floats[0] = 1.0f;
  }
  ok &= render_animation(fixture, long_name, &named, 0, pixel)
      && check(
            pixel[2] > 250 && pixel[3] > 250,
            "binding the real short uniform by name is not blocked by the skipped long alias"
      );
  fx_effect_shader_unref(long_name);

  // Hand-built entries whose count exceeds their own storage are rejected, leaving the previous binding.
  struct fx_effect_shader* bounded = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform int steps[8]; uniform vec4 tints[9];\n"
      "vec4 animation(vec2 uv) { return vec4(tints[0].rgb * float(steps[0]), 1.0); }",
      "bounded-count"
  );
  ok &= check(bounded != NULL, "bounded-count program compiles");
  struct fx_animation_parameters fitting = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* fitting_steps = fx_parameters_add_uniform(&fitting, "steps", FX_UNIFORM_INT, 1);
  struct fx_uniform* fitting_tints = fx_parameters_add_uniform(&fitting, "tints", FX_UNIFORM_VEC4, 1);
  ok &= check(fitting_steps != NULL && fitting_tints != NULL, "fitting entries fit");
  if (fitting_steps != NULL && fitting_tints != NULL) {
    fitting_steps->ints[0] = 1;
    fitting_tints->floats[0] = 1.0f;
    fitting_tints->floats[3] = 1.0f; // red
  }
  ok &= render_animation(fixture, bounded, &fitting, 0, pixel)
      && check(pixel[2] > 250 && pixel[1] < 5, "fitting int and vec4 array entries bind");
  struct fx_animation_parameters too_many_ints = fitting;
  too_many_ints.uniforms[0].count = 5; // ints[] holds 4
  too_many_ints.uniforms[0].ints[0] = 0;
  ok &= render_animation(fixture, bounded, &too_many_ints, 0, pixel)
      && check(pixel[2] > 250, "an INT entry with count > 4 is rejected");
  struct fx_animation_parameters too_many_floats = fitting;
  too_many_floats.uniforms[1].count = 9; // 36 floats; floats[] holds 32
  too_many_floats.uniforms[1].floats[0] = 0.0f;
  too_many_floats.uniforms[1].floats[1] = 1.0f; // green
  ok &= render_animation(fixture, bounded, &too_many_floats, 0, pixel)
      && check(pixel[2] > 250 && pixel[1] < 5, "a float entry past FX_UNIFORM_FLOATS_MAX is rejected");
  // Dedicated arrays share the same checks without enlarging every fx_uniform.
  struct wlr_egl_context previous;
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  if (check(wlr_egl_make_current(renderer->egl, &previous), "external uniform context")) {
    float values[9][4] = {{0.0f, 1.0f, 0.0f, 1.0f}};
    float actual[4] = {0};
    glUseProgram(bounded->program);
    fx_effect_shader_bind_uniform_data(bounded, "tints", FX_UNIFORM_VEC4, 9, values, sizeof(values));
    glGetUniformfv(bounded->program, glGetUniformLocation(bounded->program, "tints[0]"), actual);
    ok &= check(
        actual[1] == 1.0f && actual[0] == 0.0f,
        "external array larger than inline storage binds and clamps to active size"
    );
    values[0][0] = 1.0f;
    values[0][1] = 0.0f;
    fx_effect_shader_bind_uniform_data(
        bounded, "tints", FX_UNIFORM_VEC4, 9, values, sizeof(values) - sizeof(values[0])
    );
    fx_effect_shader_bind_uniform_data(bounded, "tints", FX_UNIFORM_VEC4, 1, NULL, sizeof(values));
    fx_effect_shader_bind_uniform_data(bounded, "tints", FX_UNIFORM_VEC3, 1, values, sizeof(values));
    glGetUniformfv(bounded->program, glGetUniformLocation(bounded->program, "tints[0]"), actual);
    ok &= check(
        actual[1] == 1.0f && actual[0] == 0.0f,
        "short storage, null data and wrong external types preserve the previous binding"
    );
    wlr_egl_restore_context(&previous);
  } else {
    ok = false;
  }
  fx_effect_shader_unref(bounded);
  return ok;
}

// Clears `target`, captures a green rect over `box` (buffer coordinates), and
// composites `shader` over it with `expand`.
static bool render_expand(
    struct fixture* fixture, struct wlr_buffer* target, struct fx_effect_shader* shader, const struct wlr_box* box,
    const struct wlr_box* logical_box, enum wl_output_transform transform, int expand
) {
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "pass")) {
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TEST_WIDTH, .height = TEST_HEIGHT}, .color = {0}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE
      }
  );
  bool ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "offscreen buffers");
  ok &= check(fx_render_pass_begin_animation(fx_pass), "capture begins");
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = *box, .color = {.r = 0, .g = 1, .b = 0, .a = 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE
      }
  );
  fx_render_pass_end_animation(fx_pass, shader, &parameters, box, logical_box, transform, NULL, expand);
  ok &= check(wlr_render_pass_submit(pass), "submit");
  return ok;
}

static bool painted(struct fixture* fixture, struct wlr_buffer* target, int x, int y) {
  uint8_t pixel[4];
  return fixture_read_pixel(fixture, target, x, y, pixel) && pixel[2] > 250 && pixel[3] > 250;
}

static bool blank(struct fixture* fixture, struct wlr_buffer* target, int x, int y) {
  uint8_t pixel[4];
  return fixture_read_pixel(fixture, target, x, y, pixel) && pixel[2] < 5 && pixel[3] < 5;
}

static bool test_expand(struct fixture* fixture) {
  // Solid red everywhere the program is drawn: with expand, red must reach past the node box.
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0) * andromeda_expand.x * 4.0 + andromeda_sample(uv) * 0.0; "
      "}",
      "expand"
  );
  struct fx_effect_shader* scaled = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { return vec4(andromeda_scale, 0.0, 0.0, 1.0) + andromeda_sample(uv) * 0.0; }",
      "expand-scale"
  );
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(shader != NULL && scaled != NULL && target != NULL, "expand programs compile and the target exists")) {
    fx_effect_shader_unref(shader);
    fx_effect_shader_unref(scaled);
    wlr_buffer_drop(target);
    return false;
  }
  // expand = 2 logical px on an unscaled target: the drawn box is 8x8 at (4,4), so andromeda_expand.x == 0.25.
  const struct wlr_box box = {.x = 6, .y = 6, .width = 4, .height = 4};
  bool ok = render_expand(fixture, target, shader, &box, &box, WL_OUTPUT_TRANSFORM_NORMAL, 2);
  ok &= check(
      painted(fixture, target, 8, 8) && painted(fixture, target, 4, 4),
      "the program paints the node box and its expand margin"
  );
  ok &= check(blank(fixture, target, 2, 2), "nothing is drawn past the expanded box");

  // An 8x4 node at (4,6) on a 90-degree output: its buffer box is 4x8, and the
  // 2 px margin holds on both buffer axes with andromeda_scale == 1.
  const struct wlr_box logical = {.x = 4, .y = 6, .width = 8, .height = 4};
  struct wlr_box rotated;
  wlr_box_transform(&rotated, &logical, wlr_output_transform_invert(WL_OUTPUT_TRANSFORM_90), TEST_WIDTH, TEST_HEIGHT);
  ok &= render_expand(fixture, target, scaled, &rotated, &logical, WL_OUTPUT_TRANSFORM_90, 2);
  const int left = rotated.x - 2, right = rotated.x + rotated.width + 1;
  const int top = rotated.y - 2, bottom = rotated.y + rotated.height + 1;
  const int mid_x = rotated.x + rotated.width / 2, mid_y = rotated.y + rotated.height / 2;
  ok &= check(painted(fixture, target, mid_x, mid_y), "the rotated node box is painted with andromeda_scale 1");
  ok &= check(
      painted(fixture, target, left, mid_y) && painted(fixture, target, right, mid_y),
      "the rotated margin covers 2 px on the buffer x axis"
  );
  ok &= check(
      painted(fixture, target, mid_x, top) && painted(fixture, target, mid_x, bottom),
      "the rotated margin covers 2 px on the buffer y axis"
  );
  ok &= check(
      blank(fixture, target, left - 1, mid_y)
          && blank(fixture, target, right + 1, mid_y)
          && blank(fixture, target, mid_x, top - 1)
          && blank(fixture, target, mid_x, bottom + 1),
      "nothing is drawn past the rotated expanded box"
  );
  wlr_buffer_drop(target);
  fx_effect_shader_unref(shader);
  fx_effect_shader_unref(scaled);
  return ok;
}

static bool test_renderer_destroy(struct fixture* fixture) {
  int fd = fcntl(fixture->drm_fd, F_DUPFD_CLOEXEC, 0);
  struct wlr_renderer* renderer = fx_renderer_create_with_drm_fd(fd);
  if (!check(renderer != NULL, "second renderer")) {
    close(fd);
    return false;
  }
  struct fx_effect_shader* shader =
      fx_effect_shader_create(renderer, FX_EFFECT_WINDOW, kSources[FX_EFFECT_WINDOW], "destroy");
  bool ok = check(shader != NULL, "program on the second renderer");
  wlr_renderer_destroy(renderer);
  // The scene may still hold references after the context is gone; unref must not touch GL names.
  fx_effect_shader_unref(shader);
  return ok;
}

// A persistent slot on one node must not disturb an unrelated node's culling
// and must draw only inside its own bounds. Layout (16x16 output):
//   background: opaque blue rect covering everything
//   effect node: opaque rect 4x4 at (2,2) with a persistent (window slot) program returning green
//   bystander: opaque red rect 4x4 at (10,10), no effect
static bool test_persistent_scene(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* background = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* effect = wlr_scene_rect_create(&scene->tree, 4, 4, white);
  wlr_scene_node_set_position(&effect->node, 2, 2);
  struct wlr_scene_rect* bystander = wlr_scene_rect_create(&scene->tree, 4, 4, red);
  wlr_scene_node_set_position(&bystander->node, 10, 10);
  struct fx_effect_shader* green = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }",
      "persistent-scene"
  );
  bool ok = check(green != NULL, "window program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&effect->node, FX_SLOT_WINDOW, green, &parameters);
  struct fx_effect_requirements requirements = wlr_scene_node_effect_requirements(&scene->tree.node);
  ok &= check(
      requirements.persistent && requirements.in_place && !requirements.light,
      "subtree requirements include the bound window program"
  );
  // Only the effect's own subtree stops culling: the bystander still hides
  // the background beneath it.
  ok &= check(
      pixman_region32_contains_point(&background->node.visible, 3, 3, NULL),
      "the background stays visible under the effect node"
  );
  ok &= check(
      !pixman_region32_contains_point(&background->node.visible, 12, 12, NULL),
      "the bystander still culls the background"
  );

  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "scene renders with a persistent slot");
  if (rendered != NULL) {
    uint8_t at_effect[4], at_bystander[4], at_background[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 3, 3, at_effect)
        && fixture_read_pixel(fixture, rendered, 12, 12, at_bystander)
        && fixture_read_pixel(fixture, rendered, 8, 2, at_background);
    ok &= pixels_read;
    if (pixels_read) {
      ok &= check(at_effect[1] > 250 && at_effect[2] < 5, "the persistent program paints its node");
      ok &= check(at_bystander[2] > 250 && at_bystander[1] < 5, "an unrelated node is untouched");
      ok &= check(at_background[0] > 250, "the background outside the node is untouched");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  struct fx_offscreen_buffers* captured = fx_offscreen_buffers_try_get(fixture->output);
  ok &= check(
      captured != NULL && captured->output.in_place_source != NULL && captured->output.animation_buffers[0] == NULL,
      "the in-place window slot copies its target without a capture"
  );

  // With the slot removed nothing keeps the scene's effect list: the next
  // render must not re-add offscreen buffers (a second render succeeds and the
  // output's fx_offscreen_buffers hold no effect buffers).
  wlr_scene_node_set_animation(&effect->node, FX_SLOT_WINDOW, NULL, NULL);
  requirements = wlr_scene_node_effect_requirements(&scene->tree.node);
  ok &= check(
      !requirements.persistent && !requirements.in_place && !requirements.light,
      "removing the final bound program clears subtree requirements"
  );
  struct wlr_output_state again;
  struct wlr_buffer* plain = fixture_render_scene(fixture, scene_output, &again);
  ok &= check(plain != NULL, "scene renders after the slot is removed");
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok &= check(
      fbos == NULL || (fbos->output.animation_buffers[0] == NULL && fbos->output.in_place_source == NULL),
      "effect buffers are released without effects"
  );
  if (plain != NULL)
    wlr_buffer_unlock(plain);
  wlr_output_state_finish(&again);

  // Scene teardown finishes the root's effect state before the nodes that
  // still carry slots.
  wlr_scene_node_set_animation(&effect->node, FX_SLOT_WINDOW, green, &parameters);
  fx_effect_shader_unref(green);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A persistent window effect reads its input under an opaque node above it.
// Layout: blue background, a white 8x8 effect node at (4,4) whose window slot
// mirrors it horizontally, and an opaque red 8x8 rect at (8,4) over its right half.
static bool test_occlusion(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* effect = wlr_scene_rect_create(&scene->tree, 8, 8, white);
  wlr_scene_node_set_position(&effect->node, 4, 4);
  struct wlr_scene_rect* cover = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&cover->node, 8, 4);
  struct fx_effect_shader* mirror = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return andromeda_sample(vec2(1.0 - uv.x, uv.y)); }",
      "occlusion"
  );
  bool ok = check(mirror != NULL, "mirror program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&effect->node, FX_SLOT_WINDOW, mirror, &parameters);
  ok &= check(
      pixman_region32_contains_point(&effect->node.visible, 10, 8, NULL),
      "the covered half stays in the effect node's visible region"
  );

  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "scene renders");
  if (rendered != NULL) {
    uint8_t mirrored[4], covered[4];
    const bool pixels_read =
        fixture_read_pixel(fixture, rendered, 5, 8, mirrored) && fixture_read_pixel(fixture, rendered, 10, 8, covered);
    ok &= pixels_read;
    if (pixels_read) {
      ok &= check(
          mirrored[0] > 250 && mirrored[1] > 250 && mirrored[2] > 250,
          "the covered input is captured and mirrored into the left half"
      );
      ok &= check(covered[2] > 250 && covered[0] < 5 && covered[1] < 5, "the red rect still covers the right half");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(mirror);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static struct wlr_swapchain* create_swapchain(struct fixture* fixture) {
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  return format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
}

// Builds a frame on `swapchain`, which outlives the frame so buffer age limits
// render damage, and acknowledges its damage as a commit would. The caller
// unlocks the returned buffer and finishes `state`.
static struct wlr_buffer* render_frame_pending(
    struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, bool capture_pending,
    struct wlr_output_state* state
) {
  wlr_output_state_init(state);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = capture_pending};
  if (!wlr_scene_output_build_state(scene_output, state, &options) || state->buffer == NULL) {
    return NULL;
  }
  wlr_scene_output_acknowledge_damage_for_test(scene_output, state);
  return wlr_buffer_lock(state->buffer);
}

static struct wlr_buffer*
render_frame(struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, struct wlr_output_state* state) {
  return render_frame_pending(scene_output, swapchain, false, state);
}

// Moving a node must replace its old pixels even when the scene background
// has alpha. Keep the swapchain alive and verify that the target is reused.
static bool test_background_clear(struct fixture* fixture) {
  static const float alphas[] = {0.0f, 0.5f, 1.0f};
  bool ok = true;
  for (size_t i = 0; i < sizeof(alphas) / sizeof(alphas[0]); ++i) {
    struct wlr_swapchain* swapchain = create_swapchain(fixture);
    struct wlr_scene* scene = wlr_scene_create();
    if (!check(swapchain != NULL && scene != NULL, "background clear scene and swapchain")) {
      wlr_swapchain_destroy(swapchain);
      if (scene != NULL) {
        wlr_scene_node_destroy(&scene->tree.node);
      }
      return false;
    }
    const float background[] = {0.0f, 0.0f, 0.0f, alphas[i]};
    const float red[] = {1.0f, 0.0f, 0.0f, 1.0f};
    wlr_scene_set_background_color(scene, background);
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 4, 4, red);
    if (!check(scene_output != NULL && rect != NULL, "background clear output and moving rect")) {
      wlr_swapchain_destroy(swapchain);
      wlr_scene_node_destroy(&scene->tree.node);
      return false;
    }
    wlr_scene_node_set_position(&rect->node, 2, 2);

    struct wlr_output_state state;
    struct wlr_buffer* before = render_frame(scene_output, swapchain, &state);
    uint8_t pixel[4];
    bool seeded = check(before != NULL, "initial background clear frame renders");
    if (before != NULL) {
      seeded &= fixture_read_display_pixel(fixture, before, 3, 3, pixel)
          && check(pixel[2] > 250 && pixel[0] < 5 && pixel[1] < 5, "old location initially contains the red rect");
      wlr_buffer_unlock(before);
    }
    wlr_output_state_finish(&state);
    ok &= seeded;

    wlr_scene_node_set_position(&rect->node, 10, 2);
    struct wlr_buffer* after = render_frame(scene_output, swapchain, &state);
    ok &= check(after != NULL, "moved background clear frame renders");
    if (after != NULL) {
      ok &= check(after == before, "moving the rect reuses the seeded framebuffer");
      if (seeded && fixture_read_display_pixel(fixture, after, 3, 3, pixel)) {
        const int alpha = lroundf(alphas[i] * 255.0f);
        if (!check(
                pixel[0] < 3 && pixel[1] < 3 && pixel[2] < 3 && abs(pixel[3] - alpha) <= 1,
                "old location is replaced by the configured background"
            )) {
          fprintf(
              stderr, "  background alpha %.2f: old location BGRA = %u,%u,%u,%u\n", alphas[i], pixel[0], pixel[1],
              pixel[2], pixel[3]
          );
          ok = false;
        }
      } else {
        ok = false;
      }
      ok &= fixture_read_display_pixel(fixture, after, 11, 3, pixel)
          && check(pixel[2] > 250 && pixel[0] < 5 && pixel[1] < 5, "new location contains the moved red rect");
      wlr_buffer_unlock(after);
    }
    wlr_output_state_finish(&state);
    wlr_swapchain_destroy(swapchain);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  return ok;
}

// One whole-damage frame per swapchain buffer, so the next frame carries only its own damage.
static bool warm_up(struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain) {
  bool ok = true;
  for (int i = 0; i < 4; i++) {
    wlr_scene_output_damage_whole_for_test(scene_output);
    struct wlr_output_state state;
    struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
    ok &= buffer != NULL;
    if (buffer != NULL) {
      wlr_buffer_unlock(buffer);
    }
    wlr_output_state_finish(&state);
  }
  return check(ok, "warm-up frames render");
}

// Renders one frame and checks its commit damage extents against (x1,y1)-(x2,y2), x2/y2 exclusive.
static bool frame_damage_is(
    struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, int x1, int y1, int x2, int y2,
    const char* message
) {
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  const pixman_box32_t* extents = pixman_region32_extents(&state.damage);
  bool ok = buffer != NULL
      && (state.committed & WLR_OUTPUT_STATE_DAMAGE)
      && extents->x1 == x1
      && extents->y1 == y1
      && extents->x2 == x2
      && extents->y2 == y2;
  if (!ok) {
    fprintf(
        stderr, "  damage (%d,%d)-(%d,%d), expected (%d,%d)-(%d,%d)\n", extents->x1, extents->y1, extents->x2,
        extents->y2, x1, y1, x2, y2
    );
  }
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  return check(ok, message);
}

static const char kGainSource[] = "uniform float gain;\nvec4 window(vec2 uv) { return andromeda_sample(uv) * gain; }";

// A persistent parameter change damages only its own node's box.
static bool test_damage_confinement(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(fixture->renderer, FX_EFFECT_WINDOW, kGainSource, "gain");
  if (!check(swapchain != NULL && shader != NULL, "swapchain and gain program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&rect->node, 5, 5);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* gain = fx_parameters_add_uniform(&parameters, "gain", FX_UNIFORM_FLOAT, 1);
  gain->floats[0] = 1.0f;
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);
  bool ok = warm_up(scene_output, swapchain);
  gain->floats[0] = 0.5f;
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);
  ok &= frame_damage_is(scene_output, swapchain, 5, 5, 11, 11, "a uniform change damages only the effect box");
  fx_effect_shader_unref(shader);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Damage touching a persistent effect box grows to the whole box, and on to
// every box the grown damage touches.
static bool test_whole_box_invalidation(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(fixture->renderer, FX_EFFECT_WINDOW, kGainSource, "gain");
  if (!check(swapchain != NULL && shader != NULL, "swapchain and gain program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  const float white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1};
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* gain = fx_parameters_add_uniform(&parameters, "gain", FX_UNIFORM_FLOAT, 1);
  gain->floats[0] = 1.0f;

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&rect->node, 5, 5);
  struct wlr_scene_rect* marker = wlr_scene_rect_create(&scene->tree, 1, 1, red);
  wlr_scene_node_set_position(&marker->node, 6, 6);
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);
  bool ok = warm_up(scene_output, swapchain);
  wlr_scene_node_set_position(&marker->node, 7, 7);
  ok &= frame_damage_is(scene_output, swapchain, 5, 5, 11, 11, "damage inside an effect box covers the whole box");
  wlr_scene_node_destroy(&scene->tree.node);

  // A at (2,2) and B at (6,6), both 6x6, overlap at (6,6)-(8,8); the marker at (3,3) is in A only.
  scene = wlr_scene_create();
  scene_output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_rect* a = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&a->node, 2, 2);
  struct wlr_scene_rect* b = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&b->node, 6, 6);
  marker = wlr_scene_rect_create(&scene->tree, 1, 1, red);
  wlr_scene_node_set_position(&marker->node, 3, 3);
  wlr_scene_node_set_animation(&a->node, FX_SLOT_WINDOW, shader, &parameters);
  wlr_scene_node_set_animation(&b->node, FX_SLOT_WINDOW, shader, &parameters);
  ok &= warm_up(scene_output, swapchain);
  const float green[4] = {0, 1, 0, 1};
  wlr_scene_rect_set_color(marker, green);
  ok &= frame_damage_is(scene_output, swapchain, 2, 2, 12, 12, "damage in A grows through A to the overlapping B");
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// A transient slot keeps whole-output damage every frame and never culls what its node covers.
static bool test_transient_policy(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* identity = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return andromeda_sample(uv); }",
      "transient-identity"
  );
  struct fx_effect_shader* clear = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return andromeda_sample(uv) * 0.0; }",
      "transient-clear"
  );
  bool ok = check(swapchain != NULL && identity != NULL && clear != NULL, "swapchain and transient programs");
  if (!ok) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(identity);
    fx_effect_shader_unref(clear);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene_rect* background = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&rect->node, 4, 4);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1};
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOWS_IN, identity, &parameters);
  ok &= warm_up(scene_output, swapchain);
  ok &= frame_damage_is(
      scene_output, swapchain, 0, 0, TEST_WIDTH, TEST_HEIGHT,
      "an unchanged frame with a transient slot is damaged whole"
  );
  ok &= check(
      pixman_region32_contains_point(&background->node.visible, 8, 8, NULL),
      "the background under the transient node is not culled"
  );

  // A program that drops its input shows whatever was drawn beneath the node.
  parameters.transition_id = 2;
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOWS_IN, clear, &parameters);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = render_frame(scene_output, swapchain, &state);
  ok &= check(rendered != NULL, "transient frame renders");
  if (rendered != NULL) {
    uint8_t under[4];
    ok &= fixture_read_pixel(fixture, rendered, 8, 8, under)
        && check(under[0] > 250 && under[2] < 5, "the covered background was drawn into the target");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(identity);
  fx_effect_shader_unref(clear);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

enum margin_removal { MARGIN_DISABLE, MARGIN_DISABLE_PARENT, MARGIN_DESTROY };

// Disabling or destroying a node damages its drawn box including the expand margin.
static bool test_margin_damage(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return andromeda_sample(uv); }", "margin"
  );
  bool ok = check(swapchain != NULL && shader != NULL, "swapchain and drag program");
  if (!ok) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  static const char* const kNames[] = {
      [MARGIN_DISABLE] = "disabling the node damages its expand margin",
      [MARGIN_DISABLE_PARENT] = "disabling an ancestor damages a descendant's expand margin",
      [MARGIN_DESTROY] = "destroying the node damages its expand margin",
  };
  for (int removal = MARGIN_DISABLE; removal <= MARGIN_DESTROY; removal++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    struct wlr_scene_tree* parent = wlr_scene_tree_create(&scene->tree);
    const float white[4] = {1, 1, 1, 1};
    struct wlr_scene_rect* rect = wlr_scene_rect_create(parent, 6, 6, white);
    wlr_scene_node_set_position(&rect->node, 5, 5);
    struct fx_animation_parameters parameters = {
        .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 3
    };
    wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, shader, &parameters);
    ok &= warm_up(scene_output, swapchain);
    // A disabled node's slot is cleared too, so the frame carries no transient whole-output damage.
    switch (removal) {
    case MARGIN_DISABLE:
      wlr_scene_node_set_enabled(&rect->node, false);
      wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, NULL, NULL);
      break;
    case MARGIN_DISABLE_PARENT:
      wlr_scene_node_set_enabled(&parent->node, false);
      wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, NULL, NULL);
      break;
    case MARGIN_DESTROY:
      wlr_scene_node_destroy(&rect->node);
      break;
    }
    ok &= frame_damage_is(scene_output, swapchain, 2, 2, 14, 14, kNames[removal]);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  fx_effect_shader_unref(shader);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Moving an ancestor damages the expand margin its descendant drew at the old position.
static bool test_move_margin_damage(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER, "vec4 border(vec2 uv) { return vec4(1.0); }", "move-margin"
  );
  bool ok = check(swapchain != NULL && shader != NULL, "swapchain and border program");
  if (!ok) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&frame->node, 4, 5);
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* rect = wlr_scene_rect_create(frame, 6, 6, white);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .expand = 3};
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_BORDER_EFFECT, shader, &parameters);
  ok &= warm_up(scene_output, swapchain);
  // Drawn box (1,2)-(13,14) before the move and (3,2)-(15,14) after it.
  wlr_scene_node_set_position(&frame->node, 6, 5);
  ok &= frame_damage_is(scene_output, swapchain, 1, 2, 15, 14, "moving the parent damages the old and new margins");
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// A node wholly outside the output still draws the part of its expand margin that reaches the output, for a
// persistent border effect and a transient drag slot alike. Layout (16x16 output): opaque blue background; a 6x6
// rect at (-6,5) whose margin of 3 reaches columns 0-2.
static bool test_offscreen_margin(struct fixture* fixture) {
  struct fx_effect_shader* border = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER, "vec4 border(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }",
      "offscreen-border"
  );
  struct fx_effect_shader* drag = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }",
      "offscreen-drag"
  );
  bool ok = check(border != NULL && drag != NULL, "border and drag programs compile");
  const struct {
    unsigned slot;
    struct fx_effect_shader* shader;
    const char* name;
  } cases[] = {
      {FX_SLOT_BORDER_EFFECT, border, "a border effect margin reaches the output from a node outside it"},
      {FX_SLOT_DRAG, drag, "a drag margin reaches the output from a node outside it"},
  };
  const bool compiled = ok;
  for (size_t i = 0; compiled && i < sizeof(cases) / sizeof(cases[0]); i++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    const float blue[4] = {0, 0, 1, 1}, white[4] = {1, 1, 1, 1};
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
    struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 6, 6, white);
    wlr_scene_node_set_position(&rect->node, -6, 5);
    struct fx_animation_parameters parameters = {
        .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 3
    };
    wlr_scene_node_set_animation(&rect->node, cases[i].slot, cases[i].shader, &parameters);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "scene renders with a node outside the output");
    if (rendered != NULL) {
      uint8_t margin[4], beyond[4];
      const bool pixels_read =
          fixture_read_pixel(fixture, rendered, 1, 8, margin) && fixture_read_pixel(fixture, rendered, 4, 8, beyond);
      ok &= pixels_read;
      if (pixels_read) {
        ok &= check(margin[2] > 250 && margin[0] < 5, cases[i].name);
        ok &= check(beyond[0] > 250 && beyond[2] < 5, "the margin ends at its expand");
      }
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  fx_effect_shader_unref(border);
  fx_effect_shader_unref(drag);
  return ok;
}

// A node's effect bounds are its enabled leaves' extents in node-local coordinates, and its animation expand is
// the largest expand among its own slots.
static bool test_effect_bounds(struct fixture* fixture) {
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return andromeda_sample(uv); }", "effect-bounds"
  );
  bool ok = check(shader != NULL, "program compiles");
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_tree* tree = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&tree->node, 7, 7);
  struct wlr_box box;
  ok &= check(!wlr_scene_node_effect_bounds(&tree->node, &box) && box.width == 0, "an empty tree has no bounds");
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* ring = wlr_scene_rect_create(tree, 10, 8, white);
  wlr_scene_node_set_position(&ring->node, -2, -1);
  struct wlr_scene_rect* hidden = wlr_scene_rect_create(tree, 4, 4, white);
  wlr_scene_node_set_position(&hidden->node, 9, 9);
  wlr_scene_node_set_enabled(&hidden->node, false);
  ok &= check(
      wlr_scene_node_effect_bounds(&tree->node, &box)
          && box.x == -2
          && box.y == -1
          && box.width == 10
          && box.height == 8,
      "bounds are node-local and skip disabled leaves"
  );
  ok &= check(wlr_scene_node_animation_expand(&tree->node) == 0, "no slots, no expand");
  struct fx_animation_parameters parameters = {
      .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 5
  };
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_DRAG, shader, &parameters);
  parameters.expand = 9;
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_WINDOWS_IN, shader, &parameters);
  ok &= check(wlr_scene_node_animation_expand(&tree->node) == 5, "only expanding slots count");
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  return ok;
}

// A border program sees the client hole through andromeda_border_hole and
// andromeda_border_distance, and its result is cut out of the hole.
static bool test_border_geometry(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // 12x12 ring at (2,2) with a 2px wall: the hole is 8x8 at (2,2) node-local.
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, white);
  wlr_scene_border_set_geometry(
      border, 12, 12, 2, 0, (struct clipped_region){.area = {2, 2, 8, 8}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, 2, 2);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "vec4 border(vec2 uv) { return vec4(0.0, 0.0, 1.0, 1.0) * step(0.0, andromeda_border_distance(uv)); }",
      "border-geometry"
  );
  bool ok = check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&border->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t ring[4], hole[4], outside[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 3, 8, ring) // inside the 2px wall
        && fixture_read_pixel(fixture, rendered, 8, 8, hole)                   // hole centre
        && fixture_read_pixel(fixture, rendered, 0, 0, outside);               // past the node
    ok &= pixels_read;
    if (pixels_read) {
      ok &= check(ring[0] > 250 && ring[2] < 5, "the ring is blue where the distance is positive");
      ok &= check(hole[0] < 5 && hole[1] < 5 && hole[2] < 5, "the hole is cut out of the result");
      ok &= check(outside[0] < 5, "nothing draws past the border box");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // Drawn again without geometry, the program sees no hole: the centre the
  // last composite cut is painted.
  uint8_t centre[4];
  ok &= render_animation(fixture, program, &parameters, 0, centre)
      && check(centre[0] > 250 && centre[3] > 250, "a draw without geometry does not reuse the previous hole");
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A view's border tree: the ring sits at a negative offset inside the tree, a
// sibling widens the tree's bounds past the ring, and the slot expands the
// drawn box. Absolute layout (16x16 output):
//   tree at (4,4); 1x1 rect child at (-3,-3) -> bounds start at (1,1)
//   12x13 border child at (-2,-2) -> (2,2); hole {2,3,8,8} -> x [4,12), y [5,13)
//   bottom-right hole radius 4, every other corner square; expand 2
static bool test_border_geometry_tree(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_tree* tree = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&tree->node, 4, 4);
  struct wlr_scene_rect* sibling = wlr_scene_rect_create(tree, 1, 1, white);
  wlr_scene_node_set_position(&sibling->node, -3, -3);
  struct wlr_scene_border* border = wlr_scene_border_create(tree, white, white);
  wlr_scene_border_set_geometry(
      border, 12, 13, 2, 0, (struct clipped_region){.area = {2, 3, 8, 8}, .corners = {.bottom_right = 4}},
      (struct fx_corner_radii){0}, (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, -2, -2);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "vec4 border(vec2 uv) { return vec4(0.0, 0.0, 1.0, 1.0) * step(0.0, andromeda_border_distance(uv)); }",
      "border-geometry-tree"
  );
  bool ok = check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .expand = 2};
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t offset[4], shift[4], inside[4], rounded[4], square[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 3, 9, offset)
        && fixture_read_pixel(fixture, rendered, 2, 9, shift)
        && fixture_read_pixel(fixture, rendered, 11, 9, inside)
        && fixture_read_pixel(fixture, rendered, 11, 12, rounded)
        && fixture_read_pixel(fixture, rendered, 4, 5, square);
    ok &= pixels_read;
    if (pixels_read) {
      ok &= check(offset[0] > 250, "the hole starts at the ring's offset within the tree bounds");
      ok &= check(shift[0] > 250, "the hole moves with the expanded drawn box");
      ok &= check(inside[0] < 5, "the hole's right column is cut");
      ok &= check(rounded[0] > 250, "the bottom-right hole corner is rounded");
      ok &= check(square[0] < 5, "the top-left hole corner stays square");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A ring whose border program emits only along its left `edge` logical px.
struct light_ring {
  struct wlr_box box; // logical
  int wall;           // logical
  float scale;
  enum wl_output_transform transform;
  float spread;
};

static const char kLeftEdgeSource[] =
    "uniform float edge;\n"
    "vec4 border(vec2 uv) { return uv.x * andromeda_size.x < edge ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0); }";

// The buffer pixel under logical pixel (x, y) of a 16x16 output.
static void light_probe_at(const struct light_ring* ring, int x, int y, int* bx, int* by) {
  struct wlr_box box = {.x = x, .y = y, .width = 1, .height = 1};
  struct wlr_box scaled = {
      .x = (int)(box.x * ring->scale),
      .y = (int)(box.y * ring->scale),
      .width = (int)ring->scale,
      .height = (int)ring->scale
  };
  wlr_box_transform(&box, &scaled, wlr_output_transform_invert(ring->transform), TEST_WIDTH, TEST_HEIGHT);
  *bx = box.x;
  *by = box.y;
}

// Renders `ring` over black, with a light layer when `with_layer`, and reads
// the buffer pixels under the logical `probes`.
static bool render_light_ring(
    struct fixture* fixture, const struct light_ring* ring, bool with_layer, const int probes[][2], int probe_count,
    uint8_t out[][4]
) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, white);
  wlr_scene_border_set_geometry(
      border, ring->box.width, ring->box.height, ring->wall, 0,
      (struct clipped_region){
          .area = {ring->wall, ring->wall, ring->box.width - 2 * ring->wall, ring->box.height - 2 * ring->wall}
      },
      (struct fx_corner_radii){0}, (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, ring->box.x, ring->box.y);
  if (with_layer) {
    wlr_scene_set_effect_light_layer(scene, wlr_scene_tree_create(&scene->tree));
  }
  struct fx_effect_shader* program =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kLeftEdgeSource, "border-light");
  bool ok = check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {
      .progress = 1,
      .linear_progress = 1,
      .direction = 1,
      .light = {.enabled = true, .spread = ring->spread, .intensity = 4, .threshold = 0.1f},
  };
  fx_parameters_add_uniform(&parameters, "edge", FX_UNIFORM_FLOAT, 1)->floats[0] = ring->wall;
  wlr_scene_node_set_animation(&border->node, FX_SLOT_BORDER_EFFECT, program, &parameters);

  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_scale(&state, ring->scale);
  wlr_output_state_set_transform(&state, ring->transform);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain =
      format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
  struct wlr_buffer* rendered = NULL;
  struct wlr_scene_output_state_options options = {.swapchain = swapchain};
  if (swapchain != NULL && wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL) {
    rendered = wlr_buffer_lock(state.buffer);
  }
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    for (int i = 0; i < probe_count; i++) {
      int x, y;
      light_probe_at(ring, probes[i][0], probes[i][1], &x, &y);
      ok &= fixture_read_pixel(fixture, rendered, x, y, out[i]);
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_swapchain_destroy(swapchain);
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// FP16 border captures retain very small alpha values around antialiased
// corners. Unpremultiplying them must not turn a below-threshold pixel into
// infinite emission which the blur spreads into a bright HDR patch.
static bool test_border_light_hdr_low_alpha(struct fixture* fixture) {
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  bool ok = check(wlr_output_commit_state(fixture->output, &enable), "enable HDR light test output");
  wlr_output_state_finish(&enable);
  if (!ok) {
    return false;
  }

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, white);
  wlr_scene_border_set_geometry(
      border, 8, 8, 2, 0, (struct clipped_region){.area = {2, 2, 4, 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, 4, 4);
  wlr_scene_set_effect_light_layer(scene, wlr_scene_tree_create(&scene->tree));
  wlr_scene_output_set_sdr_white_level(scene_output, 203.0f);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "uniform float level; vec4 border(vec2 uv) { return vec4(level, 0.0, level, level); }",
      "border-light-hdr-low-alpha"
  );
  ok = check(program != NULL, "low-alpha border program compiles");
  if (ok) {
    struct fx_animation_parameters parameters = {
        .progress = 1,
        .linear_progress = 1,
        .direction = 1,
        .light = {.enabled = true, .spread = 3, .intensity = 0.1f, .threshold = 0.4f},
    };
    struct fx_uniform* level = fx_parameters_add_uniform(&parameters, "level", FX_UNIFORM_FLOAT, 1);
    const float levels[] = {0.0f, 1.0f / 16777216.0f, 1.0f / 1048576.0f, 1.0f / 65536.0f, 1.0f / 16384.0f, 1.0f};
    const enum wlr_color_transfer_function curves[] = {
        WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
        WLR_COLOR_TRANSFER_FUNCTION_SRGB,
    };
    for (size_t curve = 0; curve < sizeof(curves) / sizeof(curves[0]); curve++) {
      ok &= check(wlr_scene_output_set_sdr_transfer_function(scene_output, curves[curve]), "select HDR SDR curve");
      for (size_t sample = 0; sample < sizeof(levels) / sizeof(levels[0]); sample++) {
        level->floats[0] = levels[sample];
        wlr_scene_node_set_animation(&border->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        ok &= check(
            wlr_output_state_set_image_description(
                &state,
                &(struct wlr_output_image_description){
                    .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
                    .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
                }
            ),
            "stage HDR output"
        );
        uint8_t pixel[4] = {0};
        const bool read = wlr_scene_output_build_state(scene_output, &state, NULL)
            && state.buffer != NULL
            && fixture_read_display_pixel(fixture, state.buffer, 2, 8, pixel);
        ok &= check(read, "read light outside the HDR border");
        if (read) {
          if (levels[sample] < 0.4f) {
            const bool dark = pixel[0] <= 1 && pixel[1] <= 1 && pixel[2] <= 1;
            if (!dark) {
              fprintf(
                  stderr, "curve %d alpha %a: outside pixel %u %u %u\n", curves[curve], (double)levels[sample],
                  pixel[0], pixel[1], pixel[2]
              );
            }
            ok &= check(dark, "below-threshold HDR border creates no light");
          } else {
            ok &= check(pixel[0] > 1 || pixel[2] > 1, "opaque control border emits visible light");
          }
        }
        wlr_output_state_finish(&state);
      }
    }
  }
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Light from a border slot spills past the border box on the emitting side
// only, into the light layer, only when the scene has one. The glow keeps its
// place on a scaled output and the same logical profile on a rotated one.
static bool test_border_light(struct fixture* fixture) {
  enum { SPILL, RING, FAR, ABOVE, CORNER, PROBES };
  uint8_t lit[PROBES][4], dark[PROBES][4];
  const struct light_ring square = {.box = {4, 4, 8, 8}, .wall = 2, .scale = 1, .spread = 3};
  // 2 px left of the ring, inside its left wall, 2 px right of the ring.
  const int square_probes[FAR + 1][2] = {{2, 8}, {5, 8}, {13, 8}};
  const bool square_read = render_light_ring(fixture, &square, true, square_probes, FAR + 1, lit)
      && render_light_ring(fixture, &square, false, square_probes, FAR + 1, dark);
  bool ok = square_read;
  if (square_read) {
    ok &= check(lit[RING][2] > 250 && dark[RING][2] > 250, "the emitting wall is red with and without light");
    ok &= check(lit[SPILL][2] > 20, "light spills red past the emitting side");
    ok &= check(lit[SPILL][2] < lit[RING][2], "the spill is dimmer than the ring");
    ok &= check(lit[FAR][2] < 8, "no light past the side that emits nothing");
    ok &= check(dark[SPILL][2] < 5 && dark[SPILL][1] < 5, "without a light layer nothing spills");
  }

  // The same buffer layout at scale 2: a 4x4 logical ring with 1 px walls.
  const struct light_ring scaled = {.box = {2, 2, 4, 4}, .wall = 1, .scale = 2, .spread = 3};
  const int scaled_probes[FAR + 1][2] = {{1, 4}, {2, 4}, {7, 4}};
  const bool scaled_read = render_light_ring(fixture, &scaled, true, scaled_probes, FAR + 1, lit);
  ok &= scaled_read;
  if (scaled_read) {
    ok &= check(lit[RING][2] > 250, "the scaled emitting wall is red");
    ok &=
        check(lit[SPILL][2] > 20 && lit[SPILL][2] < lit[RING][2], "light spills past the scaled ring's emitting side");
    ok &= check(lit[FAR][2] < 8, "no light past the scaled ring's dark side");
  }

  // A wide ring glows the same on a 90-degree output as on a normal one.
  const struct light_ring wide = {.box = {2, 6, 12, 4}, .wall = 1, .scale = 1, .spread = 4};
  struct light_ring rotated = wide;
  rotated.transform = WL_OUTPUT_TRANSFORM_90;
  const int wide_probes[PROBES][2] = {{1, 8}, {2, 8}, {15, 8}, {2, 3}, {0, 4}};
  const bool wide_read = render_light_ring(fixture, &wide, true, wide_probes, PROBES, lit)
      && render_light_ring(fixture, &rotated, true, wide_probes, PROBES, dark);
  ok &= wide_read;
  if (wide_read) {
    ok &= check(dark[RING][2] > 250, "the rotated emitting wall is red");
    ok &= check(lit[SPILL][2] > 12 && dark[SPILL][2] > 12, "light spills past the wide ring's emitting side");
    ok &= check(lit[FAR][2] < 8 && dark[FAR][2] < 8, "no light past the wide ring's dark side");
    bool same = true;
    for (int i = 0; i < PROBES; i++) {
      same &= abs(lit[i][2] - dark[i][2]) <= 4;
    }
    ok &= check(same, "the rotated glow matches the normal one");
  }
  return ok;
}

// The single light proxy in `layer`, or NULL when it holds none.
static struct wlr_scene_rect* light_proxy(struct wlr_scene_tree* layer) {
  if (wl_list_length(&layer->children) != 1) {
    return NULL;
  }
  struct wlr_scene_node* node = wl_container_of(layer->children.next, node, link);
  return node->type == WLR_SCENE_NODE_RECT ? wlr_scene_rect_from_node(node) : NULL;
}

static bool light_proxy_is(struct wlr_scene_tree* layer, int x, int y, int width, int height) {
  struct wlr_scene_rect* rect = light_proxy(layer);
  return rect != NULL && rect->node.x == x && rect->node.y == y && rect->width == width && rect->height == height;
}

// The red channel at (x, y) after a whole-damage frame, or -1 when the frame
// could not be rendered or read, so a "no light" check cannot pass on a failure.
static int light_spill_red(struct fixture* fixture, struct wlr_scene_output* scene_output, int x, int y) {
  uint8_t pixel[4];
  wlr_scene_output_damage_whole_for_test(scene_output);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  int red = -1;
  if (rendered != NULL) {
    if (fixture_read_pixel(fixture, rendered, x, y, pixel)) {
      red = pixel[2];
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  return red;
}

static bool light_spill_absent(struct fixture* fixture, struct wlr_scene_output* scene_output, int x, int y) {
  const int red = light_spill_red(fixture, scene_output, x, y);
  return red >= 0 && red < 5;
}

// A view-like border tree in a window tree below the light layer. The proxy
// covers the tree's bounds plus ceil(spread * 2 + 8) logical px, follows its
// placement, and exists only while the rules of the light layer allow it.
static bool test_border_light_lifecycle(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_tree* layer = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_tree* frame = wlr_scene_tree_create(window);
  wlr_scene_node_set_position(&frame->node, 4, 4);
  struct wlr_scene_border* border = wlr_scene_border_create(frame, white, white);
  const struct clipped_region hole = {.area = {2, 2, 4, 4}};
  wlr_scene_border_set_geometry(border, 8, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  struct fx_effect_shader* program =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kLeftEdgeSource, "border-light-lifecycle");
  bool ok = check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {
      .progress = 1,
      .linear_progress = 1,
      .direction = 1,
      .light = {.enabled = true, .spread = 3, .intensity = 4, .threshold = 0.1f},
  };
  fx_parameters_add_uniform(&parameters, "edge", FX_UNIFORM_FLOAT, 1)->floats[0] = 2;
  wlr_scene_set_effect_light_layer(scene, layer);
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  ok &= check(light_proxy_is(layer, -10, -10, 36, 36), "the proxy covers the bounds plus the margin");
  ok &= check(light_spill_red(fixture, scene_output, 2, 8) > 20, "the proxy draws the light");

  wlr_scene_border_set_geometry(border, 10, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  ok &= check(light_proxy_is(layer, -10, -10, 38, 36), "the proxy follows a resized border child");
  wlr_scene_node_set_position(&window->node, 1, 0);
  ok &= check(light_proxy_is(layer, -9, -10, 38, 36), "the proxy follows a moved ancestor");

  struct wlr_scene_border* snapshot = wlr_scene_border_create(window, white, white);
  wlr_scene_border_set_geometry(snapshot, 8, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  wlr_scene_node_copy_animations_for_snapshot(&snapshot->node, &frame->node);
  const struct fx_effect_requirements live_requirements = wlr_scene_node_effect_requirements(&frame->node);
  const struct fx_effect_requirements copied_requirements = wlr_scene_node_effect_requirements(&snapshot->node);
  ok &= check(
      live_requirements.persistent && live_requirements.light && !live_requirements.in_place,
      "live border requirements retain light"
  );
  ok &= check(
      copied_requirements.persistent && !copied_requirements.light && !copied_requirements.in_place,
      "snapshot requirements describe the frozen copy without adding light"
  );
  ok &= check(light_proxy(layer) != NULL, "a snapshot adds no light");
  wlr_scene_node_destroy(&snapshot->node);

  struct wlr_scene_rect* kept = light_proxy(layer);
  const struct fx_animation_parameters opening = {.transition_id = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_IN, program, &opening);
  ok &= check(
      kept != NULL && light_proxy(layer) == kept && !kept->node.enabled,
      "a transient ancestor disables the proxy without destroying it"
  );
  ok &= check(light_spill_absent(fixture, scene_output, 3, 8), "nothing spills under a transient ancestor");
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_IN, NULL, NULL);
  ok &= check(
      light_proxy_is(layer, -9, -10, 38, 36) && light_proxy(layer) == kept && kept->node.enabled,
      "the same proxy returns when the ancestor settles"
  );

  wlr_scene_node_raise_to_top(&window->node);
  ok &= check(wl_list_empty(&layer->children), "a border above the light layer emits nothing");
  ok &= check(light_spill_absent(fixture, scene_output, 3, 8), "nothing spills from above the layer");
  wlr_scene_node_raise_to_top(&layer->node);
  ok &= check(light_proxy(layer) != NULL, "raising the layer restores the light");

  struct wlr_scene_tree* other = wlr_scene_tree_create(&scene->tree);
  wlr_scene_set_effect_light_layer(scene, other);
  ok &= check(wl_list_empty(&layer->children), "switching layers empties the old one");
  ok &= check(light_proxy_is(other, -9, -10, 38, 36), "the new layer holds the proxy");
  wlr_scene_set_effect_light_layer(scene, NULL);
  ok &= check(wl_list_empty(&other->children), "unregistering the layer removes the proxy");
  ok &= check(light_spill_absent(fixture, scene_output, 3, 8), "no light without a layer");

  wlr_scene_set_effect_light_layer(scene, other);
  ok &= check(light_proxy(other) != NULL, "registering again restores the proxy");
  wlr_scene_node_destroy(&other->node);
  wlr_scene_node_set_position(&window->node, 2, 0);
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, NULL, NULL);
  wlr_scene_set_effect_light_layer(scene, layer);
  ok &= check(wl_list_empty(&layer->children), "no proxy without a border slot");
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  ok &= check(light_proxy(layer) != NULL, "a new border slot gets a proxy");

  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Moving a workspace must repaint unlit siblings outside the border light's damage.
static bool border_light_motion(struct fixture* fixture, bool horizontal, int direction) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* program =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kLeftEdgeSource, "border-light-motion");
  if (!check(swapchain != NULL && program != NULL, "swapchain and border program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(program);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, green[4] = {0, 1, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_tree* workspace = wlr_scene_tree_create(&scene->tree);
  wlr_scene_rect_create(workspace, horizontal ? 12 : 16, horizontal ? 16 : 12, green);
  struct wlr_scene_tree* frame = wlr_scene_tree_create(workspace);
  wlr_scene_node_set_position(&frame->node, horizontal ? 0 : 20, horizontal ? 20 : 0);
  struct wlr_scene_border* border = wlr_scene_border_create(frame, white, white);
  const struct clipped_region hole = {.area = {2, 2, 4, 4}};
  wlr_scene_border_set_geometry(border, 8, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  struct wlr_scene_tree* layer = wlr_scene_tree_create(&scene->tree);
  wlr_scene_set_effect_light_layer(scene, layer);
  struct fx_animation_parameters parameters = {
      .progress = 1,
      .linear_progress = 1,
      .direction = 1,
      .light = {.enabled = true, .spread = 3, .intensity = 4, .threshold = 0.1f},
  };
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  bool ok = warm_up(output, swapchain);
  wlr_scene_node_set_position(&workspace->node, horizontal ? 2 * direction : 0, horizontal ? 0 : 2 * direction);
  const int vacated = direction < 0 ? 11 : 0;
  const int x = horizontal ? vacated : 2, y = horizontal ? 2 : vacated;
  ok &= check(
      pixman_region32_contains_point(&output->pending_commit_damage, x, y, NULL),
      "workspace motion damages the unfocused window's old pixels outside the light"
  );
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
  ok &= check(buffer != NULL, "workspace motion frame");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, x, y, pixel)
        && check(pixel[1] < 5, "workspace motion leaves no unfocused window trail");
    ok &=
        fixture_read_pixel(fixture, buffer, 5, 5, pixel) && check(pixel[1] > 250, "the moving window remains visible");
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(program);
  return ok;
}

static bool test_border_light_motion(struct fixture* fixture) {
  bool ok = true;
  for (int axis = 0; axis < 2; axis++) {
    for (int direction = -1; direction <= 1; direction += 2) {
      if (!border_light_motion(fixture, axis == 0, direction)) {
        fprintf(
            stderr, "FAIL: border light motion axis=%s direction=%d\n", axis == 0 ? "horizontal" : "vertical", direction
        );
        ok = false;
      }
    }
  }
  return ok;
}

// The visibility query tests a subtree's leaf visible regions against a layout box.
static bool test_visible_in_box(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  wlr_scene_output_create(scene, fixture->output);
  const float white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&frame->node, 4, 4);
  struct wlr_scene_rect* leaf = wlr_scene_rect_create(frame, 8, 8, white);
  const struct wlr_box output = {0, 0, TEST_WIDTH, TEST_HEIGHT};
  const struct wlr_box right = {10, 0, 6, TEST_HEIGHT};
  const struct wlr_box beyond = {TEST_WIDTH, 0, TEST_WIDTH, TEST_HEIGHT};
  bool ok = check(wlr_scene_node_visible_in_box(&frame->node, &output), "a tree with a visible leaf is visible");
  ok &= check(wlr_scene_node_visible_in_box(&leaf->node, &right), "a leaf partly inside the box is visible");
  ok &= check(!wlr_scene_node_visible_in_box(&frame->node, &beyond), "nothing is visible outside the box");
  struct wlr_scene_rect* cover = wlr_scene_rect_create(&scene->tree, 6, TEST_HEIGHT, red);
  wlr_scene_node_set_position(&cover->node, 10, 0);
  ok &= check(!wlr_scene_node_visible_in_box(&frame->node, &right), "an occluded part is not visible");
  ok &= check(wlr_scene_node_visible_in_box(&frame->node, &output), "the uncovered part still is");
  wlr_scene_node_set_enabled(&frame->node, false);
  ok &= check(!wlr_scene_node_visible_in_box(&leaf->node, &output), "a leaf under a disabled tree is not visible");
  ok &= check(!wlr_scene_node_visible_in_box(NULL, &output), "a null node is not visible");
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// An in-place window program reads what is already on the target (the blue
// background through a translucent client) and rewrites only its own
// rectangle, keeping the corner fringe.
static bool test_in_place(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, quarter_red[4] = {0.25f, 0, 0, 0.25f};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, quarter_red);
  wlr_scene_node_set_position(&window->node, 4, 4);
  wlr_scene_rect_set_corner_radius(window, 3);
  // Swap red and blue of whatever is under the window: 0.25 red over blue becomes 0.75 red, 0.25 blue.
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return andromeda_sample(uv).bgra; }", "in-place"
  );
  bool ok = check(program != NULL, "window program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, program, &parameters);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t centre[4], corner[4], outside[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 8, 8, centre)
        && fixture_read_pixel(fixture, rendered, 4, 4, corner)
        && fixture_read_pixel(fixture, rendered, 2, 2, outside);
    ok &= pixels_read;
    if (pixels_read) {
      // Under the window: 0.25 red + 0.75 blue, swapped. Unswapped would be the reverse, a capture pure blue.
      ok &= check(
          centre[2] > 170 && centre[2] < 210 && centre[0] > 45 && centre[0] < 85,
          "the program read the backdrop through the translucent window"
      );
      ok &= check(corner[0] > 250 && corner[2] < 5, "the rounded corner keeps the untouched background");
      ok &= check(outside[0] > 250 && outside[2] < 5, "nothing outside the window changes");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // When the target cannot be copied the window keeps its plain rendering, and the failure is logged once.
  fx_renderer_fail_target_copies_for_test(fixture->renderer, true);
  failure_logs = 0;
  failure_log_needle = "in-place effect";
  wlr_log_init(WLR_DEBUG, count_failure_logs);
  for (int frame = 0; frame < 2; frame++) {
    wlr_scene_output_damage_whole_for_test(scene_output);
    rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "renders with a failed target copy");
    if (rendered != NULL) {
      uint8_t centre[4];
      ok &= fixture_read_pixel(fixture, rendered, 8, 8, centre)
          && check(
                centre[2] > 45 && centre[2] < 85 && centre[0] > 170 && centre[0] < 210,
                "a failed copy leaves the window as drawn"
          );
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
  }
  wlr_log_init(WLR_ERROR, NULL);
  fx_renderer_fail_target_copies_for_test(fixture->renderer, false);
  ok &= check(failure_logs == 1, "a repeated copy failure is logged once");
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A mirror program reads the far side of its rectangle. After a small change
// on one side, the mirrored pixels on the other side must update too, even
// though only the small area was damaged.
static bool test_damage_expansion(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* mirror = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return andromeda_sample(vec2(1.0 - uv.x, uv.y)); }",
      "mirror"
  );
  if (!check(swapchain != NULL && mirror != NULL, "swapchain and mirror program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(mirror);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // The effect node: a 12x12 tree at (2,2) holding a white background and a 2x2 marker that moves.
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&window->node, 2, 2);
  wlr_scene_rect_create(window, 12, 12, white);
  struct wlr_scene_rect* marker = wlr_scene_rect_create(window, 2, 2, red);
  wlr_scene_node_set_position(&marker->node, 0, 5); // left edge, middle rows
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, mirror, &parameters);
  bool ok = warm_up(scene_output, swapchain);
  wlr_scene_output_damage_whole_for_test(scene_output);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "whole-damage frame");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, 12, 8, pixel)
        && check(pixel[2] > 250 && pixel[1] < 5, "a whole-damage frame mirrors the marker to the right edge");
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  pixman_region32_t* pending = &scene_output->pending_commit_damage;
  ok &= check(pixman_region32_empty(pending), "acknowledged frames leave no pending damage");
  // Move the marker down by 4 rows. Only the two small rects are damaged by the scene; the mirrored copy at
  // the right edge lies outside that damage and must still update.
  wlr_scene_node_set_position(&marker->node, 0, 9);
  ok &= check(
      pixman_region32_not_empty(pending) && !pixman_region32_contains_point(pending, 12, 8, NULL),
      "the move damages only the marker's rows on the left"
  );
  buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "partial-damage frame");
  if (buffer != NULL) {
    uint8_t old_spot[4], new_spot[4];
    ok &= fixture_read_pixel(fixture, buffer, 12, 8, old_spot)
        && check(old_spot[2] > 250 && old_spot[1] > 250, "the stale mirrored marker was repainted white");
    ok &= fixture_read_pixel(fixture, buffer, 12, 12, new_spot)
        && check(new_spot[2] > 250 && new_spot[1] < 5, "the moved marker is mirrored at its new rows");
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(mirror);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// With in_capture off and a capture pending, a dmabuf import of the rendered
// buffer sees the unfiltered composition while the display keeps the effect.
static bool test_capture_policy(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&window->node, 4, 4);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }", "capture-policy"
  );
  bool ok = check(program != NULL, "window program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, program, &parameters);
  wlr_scene_output_set_effect_capture_policy(scene_output, false);

  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = true};
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders with a pending capture"
  );
  if (ok) {
    uint8_t display[4], captured[4];
    // The swapchain buffer holds the display composition. Read it through its framebuffer: a texture import
    // of the same buffer is exactly what the capture policy redirects.
    ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display)
        && check(display[1] > 250 && display[2] < 5, "the display shows the window effect");
    // A dmabuf import (what screencopy and image-copy do) resolves to the unfiltered capture.
    struct wlr_texture* import = wlr_texture_from_buffer(fixture->renderer, state.buffer);
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
    const bool imported = import != NULL
        && wlr_texture_read_pixels(
                              import,
                              &(struct wlr_texture_read_pixels_options){
                                  .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                              }
        );
    ok &= check(imported, "import reads");
    if (imported) {
      memcpy(captured, &pixels[(8 * TEST_WIDTH + 8) * 4], 4);
    }
    ok &= imported && check(captured[2] > 250 && captured[1] < 5, "the capture sees the plain red window");
    wlr_texture_destroy(import);
  }
  wlr_output_state_finish(&state);
  // A capture that cannot be saved leaves the frame unfiltered for display and capture alike, logged once.
  fx_renderer_fail_effect_capture_for_test(fixture->renderer, true);
  failure_logs = 0;
  failure_log_needle = "effect capture";
  wlr_log_init(WLR_DEBUG, count_failure_logs);
  for (int frame = 0; ok && frame < 2; frame++) {
    wlr_output_state_init(&state);
    wlr_scene_output_damage_whole_for_test(scene_output);
    ok &= check(
        wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
        "renders with a failed capture save"
    );
    if (ok) {
      uint8_t display[4], captured[4];
      ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display)
          && check(display[2] > 250 && display[1] < 5, "without a capture the display shows the plain window");
      ok &= fixture_read_pixel(fixture, state.buffer, 8, 8, captured)
          && check(captured[2] > 250 && captured[1] < 5, "without a capture the import sees the plain window");
    }
    wlr_output_state_finish(&state);
  }
  wlr_log_init(WLR_ERROR, NULL);
  fx_renderer_fail_effect_capture_for_test(fixture->renderer, false);
  ok &= check(failure_logs == 1, "a repeated save failure is logged once");
  // in_capture = true: the import sees the effect too.
  wlr_scene_output_set_effect_capture_policy(scene_output, true);
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders again");
  if (state.buffer != NULL) {
    struct wlr_texture* import = wlr_texture_from_buffer(fixture->renderer, state.buffer);
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
    const bool imported = import != NULL
        && wlr_texture_read_pixels(
                              import,
                              &(struct wlr_texture_read_pixels_options){
                                  .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                              }
        );
    ok &= check(imported, "import reads");
    ok &= imported
        && check(pixels[(8 * TEST_WIDTH + 8) * 4 + 1] > 250, "with in_capture the capture includes the effect");
    wlr_texture_destroy(import);
  }
  wlr_output_state_finish(&state);
  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A change that comes while the render thread holds a frame is missing from it: the frame's commit leaves it pending.
static bool test_damage_behind_built_frame(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, red);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  bool ok = check(blur != NULL && swapchain != NULL, "live blur and swapchain") && warm_up(scene_output, swapchain);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain};
  for (int frame = 0; ok && frame < 2; frame++) {
    const bool changed = frame == 0;
    if (changed) {
      wlr_scene_rect_set_color(rect, green);
    }
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    ok = check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders");
    if (changed) {
      wlr_scene_rect_set_color(rect, blue);
    }
    uint8_t shown[4] = {0};
    ok = ok && fixture_read_display_pixel(fixture, state.buffer, 5, 5, shown);
    // B G R A byte order.
    ok = ok && check(shown[changed ? 1 : 0] > 250, changed ? "the first frame is green" : "the next frame is blue");
    wlr_scene_output_acknowledge_damage_for_test(scene_output, &state);
    wlr_output_state_finish(&state);
    ok = ok
        && check(
            pixman_region32_not_empty(&scene_output->pending_commit_damage) == changed,
            changed ? "a change behind a built frame stays pending" : "a shown change is no longer pending"
        )
        && check(
            pixman_region32_not_empty(&scene_output->pending_backdrop_damage) == changed,
            changed ? "a change under a blur behind a built frame stays pending" : "a shown blur is no longer pending"
        );
  }
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Builds a frame over the scene of test_capture_exclusion: the display must show the red panel, and an import of the
// buffer what lies under it when `left_out`.
static bool exclusion_frame(
    struct fixture* fixture, struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain,
    enum wlr_scene_capture_exclusion expected, bool left_out, const char* message
) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .hide_capture_excluded = true};
  bool ok = wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL;
  ok = ok && wlr_scene_output_capture_exclusion(scene_output) == expected;
  uint8_t shown[4], over_green[4], over_blue[4];
  ok = ok && fixture_read_display_pixel(fixture, state.buffer, 5, 5, shown)
      && fixture_read_pixel(fixture, state.buffer, 5, 5, over_green)
      && fixture_read_pixel(fixture, state.buffer, 10, 10, over_blue);
  // B G R A byte order.
  ok = ok && shown[2] > 250 && shown[1] < 5;
  ok = ok
      && (left_out ? over_green[1] > 250 && over_green[2] < 5 && over_blue[0] > 250 && over_blue[2] < 5
                   : over_green[2] > 250 && over_blue[2] > 250);
  if (state.buffer != NULL) {
    wlr_scene_output_acknowledge_damage_for_test(scene_output, &state);
  }
  wlr_output_state_finish(&state);
  return check(ok, message);
}

// A node left out of captures stays on the display and is missing from the buffer's capture copy, also in a frame that
// damaged something else; a copy that cannot be kept is reported.
static bool test_capture_exclusion(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  // The opaque panel covers the green rect whole: a node left out of captures may not hide what lies below it.
  struct wlr_scene_rect* below = wlr_scene_rect_create(&scene->tree, 4, 4, green);
  wlr_scene_node_set_position(&below->node, 4, 4);
  struct wlr_scene_tree* panel = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&panel->node, 4, 4);
  wlr_scene_rect_create(panel, 8, 8, red);
  struct wlr_scene_rect* elsewhere = wlr_scene_rect_create(&scene->tree, 2, 2, red);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  bool ok = check(swapchain != NULL, "swapchain") && warm_up(scene_output, swapchain);

  wlr_scene_node_set_capture_excluded(&panel->node, true);
  ok = ok
      && exclusion_frame(
          fixture, scene_output, swapchain, WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN, true, "the capture copy lacks the panel"
      );
  for (int frame = 0; ok && frame < 4; frame++) {
    wlr_scene_rect_set_color(elsewhere, frame % 2 == 0 ? green : red);
    ok = exclusion_frame(
        fixture, scene_output, swapchain, WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN, true,
        "a frame that damaged something else still leaves the panel out"
    );
  }
  // Each buffer of the swapchain first redraws what the frames above changed.
  for (int frame = 0; ok && frame < 6; frame++) {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    struct wlr_scene_output_state_options options = {.swapchain = swapchain, .hide_capture_excluded = true};
    ok = check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders at rest");
    if (ok && frame >= 4) {
      ok = check(pixman_region32_empty(&state.damage), "a frame drawn only for the capture copy reports no change");
    }
    if (state.buffer != NULL) {
      wlr_scene_output_acknowledge_damage_for_test(scene_output, &state);
    }
    wlr_output_state_finish(&state);
  }
  ok = ok
      && exclusion_frame(
          fixture, scene_output, swapchain, WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN, true,
          "a frame drawn only for the capture copy leaves the panel out"
      );

  fx_renderer_fail_effect_capture_for_test(fixture->renderer, true);
  wlr_scene_output_damage_whole_for_test(scene_output);
  ok = ok
      && exclusion_frame(
          fixture, scene_output, swapchain, WLR_SCENE_CAPTURE_EXCLUSION_FAILED, false,
          "a copy that cannot be kept is reported"
      );
  fx_renderer_fail_effect_capture_for_test(fixture->renderer, false);

  wlr_scene_node_set_capture_excluded(&panel->node, false);
  ok = ok
      && exclusion_frame(
          fixture, scene_output, swapchain, WLR_SCENE_CAPTURE_EXCLUSION_NONE, false, "the panel is captured again"
      );

  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Feedback history is keyed by composition role: the unfiltered capture pass
// never reads or advances the display's history, and a role without history
// yet reads its own current input.
static bool test_capture_feedback(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, blue);
  wlr_scene_node_set_position(&window->node, 4, 4);
  // Each frame adds 0.25 red to the previous result and moves the previous blue into green; the first
  // frame sees its input as the previous result.
  struct fx_effect_shader* accumulate = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { vec4 p = andromeda_sample_previous(uv); "
      "return vec4(min(p.r + 0.25, 1.0), p.b, andromeda_sample(uv).b, 1.0); }",
      "accumulate"
  );
  struct fx_effect_shader* green = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }", "green"
  );
  bool ok = check(accumulate != NULL && green != NULL, "programs compile");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 7};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, green, &parameters);
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_IN, accumulate, &parameters);
  wlr_scene_output_set_effect_capture_policy(scene_output, false);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  uint8_t display[4], captured[4];
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  // Holding frame 1's buffer makes frame 2 render into another one.
  struct wlr_buffer* held = NULL;
  for (int frame = 0; frame < 3; frame++) {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    // Frames 0 and 1 have a capture pending; frame 2 does not.
    struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = frame < 2};
    wlr_scene_output_damage_whole_for_test(scene_output);
    ok &= check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders");
    if (!ok) {
      wlr_output_state_finish(&state);
      break;
    }
    const bool shown = fixture_read_display_pixel(fixture, state.buffer, 8, 8, display);
    if (frame < 2) {
      struct wlr_texture* import = wlr_texture_from_buffer(fixture->renderer, state.buffer);
      const bool imported = import != NULL
          && wlr_texture_read_pixels(
                                import,
                                &(struct wlr_texture_read_pixels_options){
                                    .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                                }
          );
      ok &= check(imported, "import reads");
      wlr_texture_destroy(import);
      if (imported) {
        memcpy(captured, &pixels[(8 * TEST_WIDTH + 8) * 4], 4);
        // Capture role: first frame red 0.25 (fallback to its own input), second 0.5; blue from the plain client.
        ok &= check(captured[0] > 250, "the capture role sees the plain client");
        // Green is the previous blue: the capture's own (blue client), never the display's (green client).
        ok &= check(captured[1] > 250, "the capture role reads only its own history");
        ok &= check(
            captured[2] > 52 + 64 * frame && captured[2] < 76 + 64 * frame, "the capture role accumulates on its own"
        );
      }
    }
    // Display role: red grows by 0.25 per frame regardless of captures, and the window is green underneath (blue 0).
    const int expected = 64 * (frame + 1);
    ok &= shown
        && check(
              display[2] > expected - 12 && display[2] < expected + 12, "the display role accumulates once per frame"
        );
    ok &= shown && check(display[0] < 5, "the display role never sees the capture's plain client");
    if (frame == 1) {
      held = wlr_buffer_lock(state.buffer);
    }
    wlr_output_state_finish(&state);
  }
  // The capture ended with frame 2: no swapchain buffer keeps a copy.
  struct fx_framebuffer* framebuffer;
  wl_list_for_each(framebuffer, &fx_get_renderer(fixture->renderer)->buffers, link) {
    ok &= check(framebuffer->effect_capture_buffer == NULL, "no capture buffer outlives the capture");
  }
  if (held != NULL) {
    wlr_buffer_unlock(held);
  }
  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(accumulate);
  fx_effect_shader_unref(green);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// The capture is encoded like what an import reads without one: the plain
// frame, the transformed frame, or the SDR view of a transformed output.
static bool test_capture_policy_encoding(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float half_blue[4] = {0, 0, 0.5f, 1}, red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, half_blue);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&window->node, 4, 4);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }",
      "capture-policy-encoding"
  );
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  bool ok = check(program != NULL && transform != NULL && swapchain != NULL, "program, transform and swapchain");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, program, &parameters);
  // A second window swaps red and blue in place: its half red must come back as half blue, not decoded twice.
  const float half_red[4] = {0.5f, 0, 0, 1};
  struct wlr_scene_rect* swapped = wlr_scene_rect_create(&scene->tree, 3, 3, half_red);
  wlr_scene_node_set_position(&swapped->node, 13, 13);
  struct fx_effect_shader* swap = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, kSources[FX_EFFECT_WINDOW], "capture-policy-encoding-swap"
  );
  ok &= check(swap != NULL, "swap program");
  wlr_scene_node_set_animation(&swapped->node, FX_SLOT_WINDOW, swap, &parameters);
  // Mode 0 renders without a transform, 1 with one, 2 with one and the SDR view.
  for (int mode = 0; ok && mode < 3; mode++) {
    uint8_t backgrounds[2][4];
    // Frame 0 has a capture pending; frame 1 does not, so its import reads the usual view.
    for (int frame = 0; ok && frame < 2; frame++) {
      struct wlr_output_state state;
      wlr_output_state_init(&state);
      struct wlr_scene_output_state_options options = {
          .swapchain = swapchain,
          .color_transform = mode > 0 ? transform : NULL,
          .capture_sdr = mode == 2,
          .effect_capture_pending = frame == 0
      };
      wlr_scene_output_damage_whole_for_test(scene_output);
      ok &= check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders");
      if (ok) {
        ok &= fixture_read_pixel(fixture, state.buffer, 1, 1, backgrounds[frame]);
      }
      if (ok && frame == 0) {
        uint8_t display[4], captured[4];
        ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display)
            && check(display[1] > 250 && display[2] < 5, "the display shows the window effect");
        ok &= fixture_read_pixel(fixture, state.buffer, 8, 8, captured)
            && check(captured[2] > 250 && captured[1] < 5, "the capture sees the plain red window");
      }
      if (ok && frame == 0 && mode == 1) {
        uint8_t display[4];
        ok &= fixture_read_display_pixel(fixture, state.buffer, 14, 14, display)
            && check(
                  display[0] > 122 && display[0] < 134 && display[2] < 5,
                  "an in-place swap under a colour transform keeps the encoding"
            );
      }
      wlr_output_state_finish(&state);
    }
    ok = ok && check(abs(backgrounds[0][0] - backgrounds[1][0]) <= 2, "the capture is encoded like the usual view");
  }
  wlr_swapchain_destroy(swapchain);
  wlr_color_transform_unref(transform);
  fx_effect_shader_unref(swap);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Feedback window and border programs keep their history through frames whose
// damage misses their boxes: each run adds 1/16 red to its previous result.
static bool test_in_place_feedback(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* feedback = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return vec4(min(andromeda_sample_previous(uv).r + 0.0625, 1.0), 0.0, 0.0, 1.0); }",
      "feedback"
  );
  struct fx_effect_shader* border_feedback = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "vec4 border(vec2 uv) { return vec4(min(andromeda_sample_previous(uv).r + 0.0625, 1.0), 0.0, 0.0, 1.0); }",
      "border-feedback"
  );
  if (!check(swapchain != NULL && feedback != NULL && border_feedback != NULL, "swapchain and feedback programs")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(feedback);
    fx_effect_shader_unref(border_feedback);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, grey[4] = {0.5f, 0.5f, 0.5f, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 6, 6, black);
  wlr_scene_node_set_position(&window->node, 2, 2);
  struct wlr_scene_rect* elsewhere = wlr_scene_rect_create(&scene->tree, 2, 2, white);
  wlr_scene_node_set_position(&elsewhere->node, 12, 12);
  struct wlr_scene_rect* framed = wlr_scene_rect_create(&scene->tree, 2, 6, black);
  wlr_scene_node_set_position(&framed->node, 9, 2);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, feedback, &parameters);
  wlr_scene_node_set_animation(&framed->node, FX_SLOT_BORDER_EFFECT, border_feedback, &parameters);
  // Four whole-damage runs: 4/16 red.
  bool ok = warm_up(scene_output, swapchain);
  wlr_scene_rect_set_color(elsewhere, grey);
  ok &= frame_damage_is(scene_output, swapchain, 12, 12, 14, 14, "the change damages only its own rect");
  wlr_scene_output_damage_whole_for_test(scene_output);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "whole-damage frame");
  if (buffer != NULL) {
    static const int probes[][2] = {{5, 5}, {10, 5}};
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      uint8_t pixel[4];
      if (!fixture_read_pixel(fixture, buffer, probes[i][0], probes[i][1], pixel)) {
        ok = false;
        continue;
      }
      if (pixel[2] < 72 || pixel[2] > 88) {
        fprintf(stderr, "  red %d at (%d,%d), expected 80\n", pixel[2], probes[i][0], probes[i][1]);
      }
      ok &= check(pixel[2] >= 72 && pixel[2] <= 88, "the fifth run reads the fourth run's result");
    }
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(feedback);
  fx_effect_shader_unref(border_feedback);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// A transient slot's history covers its drawn box: each run adds 1/16 red to the previous result, margin included.
static bool test_expand_feedback(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* feedback = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { return vec4(min(andromeda_sample_previous(uv).r + 0.0625, 1.0), 0.0, 0.0, 1.0); }",
      "expand-feedback"
  );
  if (!check(swapchain != NULL && feedback != NULL, "swapchain and expand feedback program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(feedback);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1};
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 4, 4, black);
  wlr_scene_node_set_position(&rect->node, 6, 6);
  struct fx_animation_parameters parameters = {
      .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 2
  };
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, feedback, &parameters);
  // Four warm-up runs and a fifth: 5/16 red over the drawn box (4,4)-(12,12).
  bool ok = warm_up(scene_output, swapchain);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "fifth frame");
  if (buffer != NULL) {
    static const int probes[][2] = {{8, 8}, {4, 4}, {11, 8}};
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      uint8_t pixel[4];
      if (!fixture_read_pixel(fixture, buffer, probes[i][0], probes[i][1], pixel)) {
        ok = false;
        continue;
      }
      if (pixel[2] < 72 || pixel[2] > 88) {
        fprintf(stderr, "  red %d at (%d,%d), expected 80\n", pixel[2], probes[i][0], probes[i][1]);
      }
      ok &= check(pixel[2] >= 72 && pixel[2] <= 88, "the fifth run reads the fourth run's result at its texel");
    }
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(feedback);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

static bool capture_saved(struct fixture* fixture) {
  struct fx_framebuffer* framebuffer;
  wl_list_for_each(framebuffer, &fx_get_renderer(fixture->renderer)->buffers, link) {
    if (framebuffer->effect_capture_buffer != NULL) {
      return true;
    }
  }
  return false;
}

// With a capture pending, only a visible window or overlay slot composes the
// frame a second time: a border effect stays in captures.
static bool test_capture_composition(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* border = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER, kSources[FX_EFFECT_BORDER], "capture-composition-border"
  );
  struct fx_effect_shader* window_program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, kSources[FX_EFFECT_WINDOW], "capture-composition-window"
  );
  if (!check(swapchain != NULL && border != NULL && window_program != NULL, "swapchain and programs")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(border);
    fx_effect_shader_unref(window_program);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, grey[4] = {0.5f, 0.5f, 0.5f, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* framed = wlr_scene_rect_create(&scene->tree, 4, 4, white);
  wlr_scene_node_set_position(&framed->node, 2, 2);
  struct wlr_scene_rect* elsewhere = wlr_scene_rect_create(&scene->tree, 2, 2, white);
  wlr_scene_node_set_position(&elsewhere->node, 12, 12);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&framed->node, FX_SLOT_BORDER_EFFECT, border, &parameters);
  wlr_scene_output_set_effect_capture_policy(scene_output, false);
  bool ok = warm_up(scene_output, swapchain);
  // Border only: one composition, so the frame keeps its own damage and saves no capture.
  wlr_scene_rect_set_color(elsewhere, grey);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame_pending(scene_output, swapchain, true, &state);
  const pixman_box32_t* extents = pixman_region32_extents(&state.damage);
  ok &= check(buffer != NULL, "border-only frame with a capture pending");
  if (extents->x1 != 12 || extents->y1 != 12 || extents->x2 != 14 || extents->y2 != 14) {
    fprintf(stderr, "  damage (%d,%d)-(%d,%d)\n", extents->x1, extents->y1, extents->x2, extents->y2);
  }
  ok &= check(
      extents->x1 == 12 && extents->y1 == 12 && extents->x2 == 14 && extents->y2 == 14,
      "a border-only frame keeps its own damage"
  );
  ok &= check(!capture_saved(fixture), "a border-only frame saves no unfiltered capture");
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  // A window slot: the unfiltered composition runs and its capture is saved.
  wlr_scene_node_set_animation(&framed->node, FX_SLOT_WINDOW, window_program, &parameters);
  buffer = render_frame_pending(scene_output, swapchain, true, &state);
  ok &= check(buffer != NULL, "window frame with a capture pending");
  ok &= check(capture_saved(fixture), "a window slot saves the unfiltered capture");
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(border);
  fx_effect_shader_unref(window_program);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Renders one whole-damage frame at `scale` and `transform` and returns the locked buffer.
static struct wlr_buffer* render_transformed(
    struct fixture* fixture, struct wlr_scene_output* scene_output, float scale, enum wl_output_transform transform
) {
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain =
      format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
  if (swapchain == NULL) {
    return NULL;
  }
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_scale(&state, scale);
  wlr_output_state_set_transform(&state, transform);
  wlr_scene_output_damage_whole_for_test(scene_output);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain};
  struct wlr_buffer* rendered = NULL;
  if (wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL) {
    rendered = wlr_buffer_lock(state.buffer);
  }
  wlr_output_state_finish(&state);
  wlr_swapchain_destroy(swapchain);
  return rendered;
}

// Reads the buffer pixel holding logical point (x, y) at scale 2 on a square output.
static bool read_logical(
    struct fixture* fixture, struct wlr_buffer* buffer, enum wl_output_transform transform, float x, float y,
    uint8_t out[4]
) {
  struct wlr_box box = {.x = (int)(x * 2), .y = (int)(y * 2), .width = 1, .height = 1};
  wlr_box_transform(&box, &box, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
  return fixture_read_pixel(fixture, buffer, box.x, box.y, out);
}

static bool is_colour(const uint8_t pixel[4], int red, int green, int blue, const char* message) {
  const bool ok = abs(pixel[2] - red) < 6 && abs(pixel[1] - green) < 6 && abs(pixel[0] - blue) < 6;
  if (!ok) {
    fprintf(stderr, "  rgb (%d,%d,%d), expected (%d,%d,%d)\n", pixel[2], pixel[1], pixel[0], red, green, blue);
  }
  return check(ok, message);
}

// An in-place window at scale 2: the mask edge is one buffer pixel wide, and a
// buffer's corner box (the window's content inside client-side margins) is the
// shaped rectangle, also on a rotated output.
static bool test_in_place_shape(struct fixture* fixture) {
  // Mirrors the rectangle horizontally and swaps red and blue: red content turns blue, the blue desktop red.
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return andromeda_sample(vec2(1.0 - uv.x, uv.y)).bgra; }", "in-place-shape"
  );
  struct wlr_buffer* content = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, 16, 12);
  struct wlr_render_pass* pass =
      content != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, content, NULL) : NULL;
  if (pass != NULL) {
    wlr_render_pass_add_rect(
        pass, &(struct wlr_render_rect_options){.box = {.width = 16, .height = 12}, .color = {.r = 1, .a = 1}}
    );
  }
  bool ok = check(program != NULL && pass != NULL && wlr_render_pass_submit(pass), "program and content buffer");
  if (!ok) {
    wlr_buffer_drop(content);
    fx_effect_shader_unref(program);
    return false;
  }
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};

  // A plain 4x4 window at (2,2): buffer pixels 4..11. Every edge pixel matches the interior.
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_rect_create(&scene->tree, 8, 8, blue);
  struct wlr_scene_rect* plain = wlr_scene_rect_create(&scene->tree, 4, 4, red);
  wlr_scene_node_set_position(&plain->node, 2, 2);
  wlr_scene_node_set_animation(&plain->node, FX_SLOT_WINDOW, program, &parameters);
  struct wlr_buffer* rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(rendered != NULL, "scale-2 frame");
  if (rendered != NULL) {
    static const int probes[][2] = {{8, 8}, {4, 8}, {11, 8}, {8, 4}, {8, 11}};
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, rendered, probes[i][0], probes[i][1], pixel)
          && is_colour(pixel, 0, 0, 255, "the outermost buffer pixels are fully in the mask");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_scene_node_destroy(&scene->tree.node);

  // A surface tree at (0,1) whose 8x6 buffer has a one-pixel margin around its 6x4 content box, rounded by 2,
  // with a green marker in the content's left column. Logical coordinates; the output is 8x8 at scale 2.
  for (int rotated = 0; rotated < 2; rotated++) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    scene = wlr_scene_create();
    scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, 8, 8, blue);
    struct wlr_scene_tree* surface = wlr_scene_tree_create(&scene->tree);
    wlr_scene_node_set_position(&surface->node, 0, 1);
    struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(surface, content);
    wlr_scene_buffer_set_dest_size(buffer, 8, 6);
    wlr_scene_buffer_set_corner_radii(buffer, corner_radii_all(2));
    wlr_scene_buffer_set_corner_box(buffer, &(struct wlr_box){1, 1, 6, 4});
    struct wlr_scene_rect* marker = wlr_scene_rect_create(surface, 1, 2, green);
    wlr_scene_node_set_position(&marker->node, 1, 2);
    wlr_scene_node_set_animation(&surface->node, FX_SLOT_WINDOW, program, &parameters);
    rendered = render_transformed(fixture, scene_output, 2, transform);
    ok &= check(rendered != NULL, rotated ? "rotated frame" : "margin frame");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, transform, 6.25f, 4.25f, pixel)
          && is_colour(pixel, 0, 255, 0, "the marker is mirrored across the content box");
      ok &= read_logical(fixture, rendered, transform, 1.75f, 4.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the marker's own column shows the mirrored content");
      ok &= read_logical(fixture, rendered, transform, 0.25f, 4.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the side margin keeps the desktop");
      ok &= read_logical(fixture, rendered, transform, 4.25f, 1.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the top margin keeps the desktop");
      ok &= read_logical(fixture, rendered, transform, 1.25f, 2.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the content box's rounded corner keeps the desktop");
      ok &= read_logical(fixture, rendered, transform, 4.25f, 2.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the content's top row is fully in the mask");
      wlr_buffer_unlock(rendered);
    }
    wlr_scene_node_destroy(&scene->tree.node);
  }

  // A corner box larger than the node bounds (a client buffer lagging a resize): the
  // intersection cuts the box's right and bottom edges, so only its bottom-right corner
  // must lose its mask radius.
  struct fx_effect_shader* paint = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(1.0, 0.0, 1.0, 1.0); }",
      "in-place-shape-paint"
  );
  ok &= check(paint != NULL, "paint program compiles");
  if (paint != NULL) {
    scene = wlr_scene_create();
    scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, 8, 8, blue);
    struct wlr_scene_tree* surface = wlr_scene_tree_create(&scene->tree);
    wlr_scene_node_set_position(&surface->node, 0, 1);
    struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(surface, content);
    wlr_scene_buffer_set_dest_size(buffer, 8, 6);
    wlr_scene_buffer_set_corner_radii(buffer, corner_radii_all(2));
    // Node bounds are the buffer's own dest box, (0,1,8,6): this corner box, (1,2,11,8) once
    // positioned, is cut on the right and bottom, well past the buffer's own (uncut) rounded
    // corner, so the two corners' arcs do not overlap.
    wlr_scene_buffer_set_corner_box(buffer, &(struct wlr_box){1, 1, 10, 6});
    wlr_scene_node_set_animation(&surface->node, FX_SLOT_WINDOW, paint, &parameters);
    rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
    ok &= check(rendered != NULL, "cut-corner frame");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, WL_OUTPUT_TRANSFORM_NORMAL, 7.9f, 6.8f, pixel)
          && is_colour(pixel, 255, 0, 255, "the node-bounds-cut corner is fully shaded");
      wlr_buffer_unlock(rendered);
    }
    wlr_scene_node_destroy(&scene->tree.node);
    fx_effect_shader_unref(paint);
  }
  wlr_buffer_drop(content);
  fx_effect_shader_unref(program);
  return ok;
}

// Captures a solid texture into the probe in one pass, submits it, and polls until the fenced sample arrives.
static bool backdrop_probe_sample(
    struct fixture* fixture, struct fx_backdrop_probe* probe, const uint8_t rgba[4], struct fx_backdrop_luminance* luminance
) {
  uint8_t pixels[8 * 8 * 4];
  for (int i = 0; i < 8 * 8; i++) {
    memcpy(&pixels[i * 4], rgba, 4);
  }
  struct wlr_texture* source = wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, 8 * 4, 8, 8, pixels);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_render_pass* pass =
      source != NULL && target != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL) : NULL;
  bool ok = check(pass != NULL, "probe source, target and pass");
  if (ok) {
    const struct fx_texture* texture = fx_get_texture(source);
    // The default mipmap min filter leaves the texture incomplete; the blur pass sets its own filter.
    glBindTexture(texture->target, texture->tex);
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    fx_backdrop_probe_capture(
        probe, texture->tex, texture->target, 8, 8, &(struct wlr_box){.x = 2, .y = 2, .width = 4, .height = 4}, false,
        &(struct fx_backdrop_probe_source){0}
    );
    ok &= check(fx_backdrop_probe_pending(probe), "capture leaves a sample in flight");
    ok &= check(wlr_render_pass_submit(pass), "submit");
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    bool done = false;
    do {
      done = fx_backdrop_probe_poll(probe, luminance);
      clock_gettime(CLOCK_MONOTONIC, &now);
    } while (!done && fx_backdrop_probe_pending(probe) && now.tv_sec - start.tv_sec < 5);
    ok &= check(done, "poll returns the sample once its fence signalled");
  }
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  if (source != NULL) {
    wlr_texture_destroy(source);
  }
  return ok;
}

// Two colours in a row: a poll that reads an unpacked or stale buffer reports the wrong luminance.
static bool test_backdrop_probe(struct fixture* fixture) {
  struct fx_backdrop_probe* probe = fx_backdrop_probe_create(fixture->renderer);
  if (!check(probe != NULL, "probe")) {
    return false;
  }
  static const uint8_t colours[][4] = {{200, 100, 50, 255}, {20, 240, 90, 255}, {250, 0, 75, 255}};
  bool ok = true;
  for (size_t i = 0; ok && i < sizeof(colours) / sizeof(colours[0]); i++) {
    const uint8_t* c = colours[i];
    double lin[3];
    for (int k = 0; k < 3; k++) {
      const double v = c[k] / 255.0;
      lin[k] = v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    }
    const float expected = (float)pow(0.2126 * lin[0] + 0.7152 * lin[1] + 0.0722 * lin[2], 1.0 / 2.2);
    struct fx_backdrop_luminance luminance = {-1.0f, -1.0f, -1.0f};
    ok &= backdrop_probe_sample(fixture, probe, c, &luminance);
    // A flat colour: both quartiles equal the mean.
    const float error = fmaxf(fabsf(luminance.mean - expected),
                              fmaxf(fabsf(luminance.lower - expected), fabsf(luminance.upper - expected)));
    if (ok && error > 1.5f / 255.0f) {
      fprintf(stderr, "  colour %zu: luminance %.4f %.4f %.4f, expected %.4f\n", i, luminance.mean, luminance.lower,
              luminance.upper, expected);
      ok = false;
    }
  }
  fx_backdrop_probe_destroy(probe);
  return ok;
}

// A driver without native fences (software drawing): the plain fence still brings the samples, submitted by this thread
// and by the render thread. A driver with no fence at all has no probes, and its passes still submit.
static bool test_backdrop_probe_no_native_fence(struct fixture* fixture) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct wlr_egl* egl = renderer->egl;
  egl->procs.eglDupNativeFenceFDANDROID = NULL;
  bool ok = check(test_backdrop_probe(fixture), "samples without native fences");
  struct wl_event_loop* loop = wl_event_loop_create();
  ok = ok
      && check(fx_renderer_start_render_thread(fixture->renderer, loop), "start the render thread")
      && check(test_backdrop_probe(fixture), "samples from the render thread without native fences");

  egl->procs.eglCreateSyncKHR = NULL;
  egl->procs.eglDestroySyncKHR = NULL;
  egl->eglClientWaitSyncKHR = NULL;
  ok = ok && check(fx_backdrop_probe_create(fixture->renderer) == NULL, "no probe without fences");
  for (int threaded = 1; ok && threaded >= 0; threaded--) {
    struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
    struct wlr_render_pass* pass =
        target != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL) : NULL;
    ok = check(pass != NULL && wlr_render_pass_submit(pass), "a pass submits without fences");
    if (target != NULL) {
      wlr_buffer_drop(target);
    }
    if (threaded) {
      fx_render_thread_destroy(renderer->render_thread);
      renderer->render_thread = NULL;
    }
  }
  if (renderer->render_thread != NULL) {
    fx_render_thread_destroy(renderer->render_thread);
    renderer->render_thread = NULL;
  }
  wl_event_loop_destroy(loop);
  return ok;
}

// A finished frame sampled outside any pass: a one-pixel checkerboard reads as its mean, and only the box counts.
static bool test_backdrop_probe_frame(struct fixture* fixture) {
  enum { kSide = 64 };
  static uint8_t pixels[kSide * kSide * 4];
  for (int i = 0; i < kSide * kSide; i++) {
    const int x = i % kSide;
    const int y = i / kSide;
    // Left half: black and white pixels in turn. Right half: white, its lowest quarter black.
    const bool white = x < kSide / 2 ? (x + y) % 2 == 0 : y < kSide * 3 / 4;
    memset(&pixels[i * 4], white ? 255 : 0, 3);
    pixels[i * 4 + 3] = 255;
  }
  struct wlr_texture* source =
      wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, kSide * 4, kSide, kSide, pixels);
  struct fx_backdrop_probe* probe = fx_backdrop_probe_create(fixture->renderer);
  bool ok = check(source != NULL && probe != NULL, "probe and source");
  const struct {
    struct wlr_box box;
    float darkest;
    float brightest;
  } cases[] = {
      // Encoded 0.5 is 0.214 of the light, 0.496 again once encoded for the glass.
      {{.x = 0, .y = 0, .width = kSide / 2, .height = kSide}, 0.496f, 0.496f},
      {{.x = kSide / 2, .y = 0, .width = kSide / 2, .height = kSide / 2}, 1.0f, 1.0f},
      // Half of each lower cell is black; the part of the box past the frame does not count.
      {{.x = kSide / 2, .y = 0, .width = kSide, .height = kSide * 2}, 0.496f, 1.0f},
  };
  for (size_t i = 0; ok && i < sizeof(cases) / sizeof(cases[0]); i++) {
    ok &= check(fx_backdrop_probe_sample(probe, source, &cases[i].box), "the sample starts");
    ok &= check(!fx_backdrop_probe_sample(probe, source, &cases[i].box), "one sample at a time");
    struct fx_backdrop_luminance luminance = {-1.0f, -1.0f, -1.0f};
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    bool done = false;
    do {
      done = fx_backdrop_probe_poll(probe, &luminance);
      clock_gettime(CLOCK_MONOTONIC, &now);
    } while (!done && fx_backdrop_probe_pending(probe) && now.tv_sec - start.tv_sec < 5);
    ok &= check(done, "the sample arrives");
    if (ok && (fabsf(luminance.samples[0] - cases[i].darkest) > 0.02f
               || fabsf(luminance.samples[FX_BACKDROP_SAMPLES - 1] - cases[i].brightest) > 0.02f)) {
      fprintf(stderr, "  box %zu: samples %.3f to %.3f, expected %.3f to %.3f\n", i, luminance.samples[0],
              luminance.samples[FX_BACKDROP_SAMPLES - 1], cases[i].darkest, cases[i].brightest);
      ok = false;
    }
  }
  ok &= check(
      !fx_backdrop_probe_sample(probe, source, &(struct wlr_box){.x = kSide, .y = 0, .width = 8, .height = 8}),
      "nothing to sample off the frame"
  );
  fx_backdrop_probe_destroy(probe);
  if (source != NULL) {
    wlr_texture_destroy(source);
  }
  return ok;
}

// Two probes drawn in one batch over a texture whose halves differ: each must read its own half, not its neighbour's
// slot of the shared readback.
static bool test_backdrop_probe_batch(struct fixture* fixture) {
  static const uint8_t halves[2][4] = {{200, 100, 50, 255}, {20, 240, 90, 255}};
  uint8_t pixels[8 * 8 * 4];
  for (int i = 0; i < 8 * 8; i++) {
    memcpy(&pixels[i * 4], halves[(i % 8) / 4], 4);
  }
  struct fx_backdrop_probe* probes[2] = {
      fx_backdrop_probe_create(fixture->renderer), fx_backdrop_probe_create(fixture->renderer)
  };
  struct wlr_texture* source = wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, 8 * 4, 8, 8, pixels);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_render_pass* pass = probes[0] != NULL && probes[1] != NULL && source != NULL && target != NULL
      ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL)
      : NULL;
  bool ok = check(pass != NULL, "probes, source, target and pass");
  if (ok) {
    const struct fx_texture* texture = fx_get_texture(source);
    glBindTexture(texture->target, texture->tex);
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
    // The right half first: a slot mixup would hand each probe the other's colour.
    ok &= check(
        fx_backdrop_probe_queue(
            probes[0], &(struct wlr_box){.x = 4, .y = 0, .width = 4, .height = 8}, false,
            &(struct fx_backdrop_probe_source){0}
        ),
        "queue right half"
    );
    ok &= check(
        fx_backdrop_probe_queue(
            probes[1], &(struct wlr_box){.x = 0, .y = 0, .width = 4, .height = 8}, false,
            &(struct fx_backdrop_probe_source){0}
        ),
        "queue left half"
    );
    fx_backdrop_probes_flush(renderer, texture->tex, texture->target, 8, 8);
    ok &= check(wlr_render_pass_submit(pass), "submit");
    struct fx_backdrop_luminance luminance[2] = {{-1.0f, -1.0f, -1.0f}, {-1.0f, -1.0f, -1.0f}};
    bool done[2] = {false, false};
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    do {
      for (int i = 0; i < 2; i++) {
        done[i] = done[i] || fx_backdrop_probe_poll(probes[i], &luminance[i]);
      }
      clock_gettime(CLOCK_MONOTONIC, &now);
    } while (!(done[0] && done[1]) && now.tv_sec - start.tv_sec < 5);
    ok &= check(done[0] && done[1], "both samples arrive");
    for (int i = 0; ok && i < 2; i++) {
      const uint8_t* c = halves[1 - i];
      double lin[3];
      for (int k = 0; k < 3; k++) {
        const double v = c[k] / 255.0;
        lin[k] = v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
      }
      const float expected = (float)pow(0.2126 * lin[0] + 0.7152 * lin[1] + 0.0722 * lin[2], 1.0 / 2.2);
      const float error = fmaxf(fabsf(luminance[i].mean - expected),
                                fmaxf(fabsf(luminance[i].lower - expected), fabsf(luminance[i].upper - expected)));
      if (error > 1.5f / 255.0f) {
        fprintf(stderr, "  probe %d: luminance %.4f %.4f %.4f, expected %.4f\n", i, luminance[i].mean,
                luminance[i].lower, luminance[i].upper, expected);
        ok = false;
      }
    }
  }
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  if (source != NULL) {
    wlr_texture_destroy(source);
  }
  fx_backdrop_probe_destroy(probes[0]);
  fx_backdrop_probe_destroy(probes[1]);
  return ok;
}

static int error_logs;

static void count_error_logs(enum wlr_log_importance importance, const char* fmt, va_list args) {
  if (importance == WLR_ERROR) {
    error_logs++;
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
  }
}

// A blur node whose strength leaves no blur pass logs no error each frame: a plain blur draws nothing, glass (here a
// tint) draws over the sharp backdrop.
static bool faded_blur_case(struct fixture* fixture, float tint) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, white[3] = {1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_set_blur_data(scene, 3, 5, 0, 1, 1, 1);
  wlr_scene_blur_set_tint_mix(blur, white, tint);
  wlr_scene_blur_set_strength(blur, 0.02f);

  error_logs = 0;
  wlr_log_init(WLR_DEBUG, count_error_logs);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  wlr_log_init(WLR_ERROR, NULL);
  bool ok = check(rendered != NULL, "scene renders");
  ok &= check(error_logs == 0, "a faded blur node logs no error");
  if (rendered != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, rendered, TEST_WIDTH / 2, TEST_HEIGHT / 2, pixel)
        && (tint == 0.0f ? check(pixel[0] > 250 && pixel[1] < 5 && pixel[2] < 5, "a plain faded blur draws nothing")
                         : check(pixel[0] > 250 && pixel[1] > 100 && pixel[1] < 155, "clear glass tints the sharp backdrop"));
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_faded_blur(struct fixture* fixture) {
  bool ok = faded_blur_case(fixture, 0.0f);
  ok &= faded_blur_case(fixture, 0.5f);
  return ok;
}

// Renders 1 px red/blue stripes under live blur nodes at the given x (3 px wide, full height) and reads the frame.
static bool shared_blur_frame(
    struct fixture* fixture, const int* xs, int count, uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4], uint32_t* blurs
) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  for (int x = 0; x < TEST_WIDTH; x++) {
    struct wlr_scene_rect* stripe = wlr_scene_rect_create(&scene->tree, 1, TEST_HEIGHT, x % 2 ? red : blue);
    wlr_scene_node_set_position(&stripe->node, x, 0);
  }
  for (int i = 0; i < count; i++) {
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, 3, TEST_HEIGHT);
    wlr_scene_node_set_position(&blur->node, xs[i], 0);
  }
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  fx_frame_stats_take();
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  *blurs = fx_frame_stats_take().blurs;
  bool ok = check(rendered != NULL, "scene renders");
  if (rendered != NULL) {
    ok &= check(read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels), "pixel readback");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Two live blur nodes beyond each other's blur reach (6 px here) blur their backdrop once, and each looks as it does
// alone.
static bool test_shared_blur(struct fixture* fixture) {
  static uint8_t both[TEST_WIDTH * TEST_HEIGHT * 4], left[sizeof(both)], right[sizeof(both)];
  uint32_t blurs_both = 0, blurs_left = 0, blurs_right = 0;
  bool ok = shared_blur_frame(fixture, (const int[]){0, 13}, 2, both, &blurs_both)
      && shared_blur_frame(fixture, (const int[]){0}, 1, left, &blurs_left)
      && shared_blur_frame(fixture, (const int[]){13}, 1, right, &blurs_right);
  if (!ok) {
    return false;
  }
  ok &= check(blurs_left == 1 && blurs_right == 1, "a lone node blurs once");
  ok &= check(blurs_both == 1, "two nodes in one run blur once");
  int differ = 0;
  for (int y = 0; y < TEST_HEIGHT; y++) {
    for (int x = 0; x < TEST_WIDTH; x++) {
      const uint8_t* alone = x < 8 ? left : right;
      for (int c = 0; c < 4; c++) {
        const int i = (y * TEST_WIDTH + x) * 4 + c;
        differ += abs(both[i] - alone[i]) > 2;
      }
    }
  }
  ok &= check(differ == 0, "each node of a shared run draws what it draws alone");
  return ok;
}

static bool paint_buffer(struct fixture* fixture, struct wlr_buffer* buffer, struct wlr_render_color color) {
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, buffer, NULL);
  if (!check(pass != NULL, "paint pass begins")) {
    return false;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = buffer->width, .height = buffer->height},
          .color = color,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  return check(wlr_render_pass_submit(pass), "paint pass submits");
}

static struct wlr_buffer* painted_buffer(struct fixture* fixture, const float premultiplied[4]) {
  struct wlr_buffer* buffer = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  const struct wlr_render_color color = {premultiplied[0], premultiplied[1], premultiplied[2], premultiplied[3]};
  if (buffer != NULL && !paint_buffer(fixture, buffer, color)) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  return buffer;
}

// An opaque wallpaper and a translucent icon layer under a translucent fill, against the same two buffers tinted with
// the fill: both pixels (icon over wallpaper, bare wallpaper) must match.
static bool tint_case(struct fixture* fixture, bool tinted, uint8_t out[2][4]) {
  static const float wallpaper[4] = {0.8f, 0.4f, 0.2f, 1.0f}, icon[4] = {0.3f, 0.0f, 0.25f, 0.5f};
  static const float fill[4] = {0.054f, 0.162f, 0.108f, 0.27f}, none[4] = {0}, blue[4] = {0, 0, 1, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_buffer* wall_buffer = painted_buffer(fixture, wallpaper);
  struct wlr_buffer* icon_buffer = painted_buffer(fixture, icon);
  bool ok = check(wall_buffer != NULL && icon_buffer != NULL, "buffers paint");
  if (ok) {
    struct wlr_scene_buffer* wall = wlr_scene_buffer_create(&scene->tree, wall_buffer);
    struct wlr_scene_buffer* icons = wlr_scene_buffer_create(&scene->tree, icon_buffer);
    wlr_scene_buffer_set_dest_size(icons, TEST_WIDTH / 2, TEST_HEIGHT);
    wlr_scene_buffer_set_tint(wall, tinted ? fill : none);
    wlr_scene_buffer_set_tint(icons, tinted ? fill : none);
    if (!tinted) {
      wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, fill);
    }
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "scene renders");
    if (rendered != NULL) {
      ok &= fixture_read_pixel(fixture, rendered, 4, 8, out[0]) && fixture_read_pixel(fixture, rendered, 12, 8, out[1]);
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
  }
  if (wall_buffer != NULL) {
    wlr_buffer_drop(wall_buffer);
  }
  if (icon_buffer != NULL) {
    wlr_buffer_drop(icon_buffer);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_buffer_tint(struct fixture* fixture) {
  uint8_t over[2][4], tinted[2][4];
  bool ok = tint_case(fixture, false, over) && tint_case(fixture, true, tinted);
  for (int i = 0; ok && i < 2; i++) {
    for (int c = 0; c < 4; c++) {
      if (abs(over[i][c] - tinted[i][c]) > 1) {
        fprintf(stderr, "  pixel %d channel %d: fill over %u, tinted %u\n", i, c, over[i][c], tinted[i][c]);
        ok = false;
      }
    }
  }
  return ok;
}

// At scale 2 a buffer whose exact box starts and ends on half logical pixels fills exactly the odd device pixels between
// them, and an opaque buffer still shows what lies around its exact box.
static bool test_buffer_exact_box(struct fixture* fixture) {
  static const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH / 2, TEST_HEIGHT / 2, blue);
  struct wlr_buffer* icon = painted_buffer(fixture, red);
  struct wlr_scene_buffer* node = wlr_scene_buffer_create(&scene->tree, icon);
  wlr_scene_buffer_set_dest_size(node, TEST_WIDTH / 2, TEST_HEIGHT / 2);
  const struct wlr_fbox exact = {.x = 1.5, .y = 1.5, .width = 5, .height = 5};
  wlr_scene_buffer_set_exact_box(node, &exact);

  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_scale(&state, 2);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain =
      format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
  struct wlr_scene_output_state_options options = {.swapchain = swapchain};
  bool ok = check(
      swapchain != NULL && wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "scene renders"
  );
  static const struct {
    int at;
    bool inside;
  } probes[] = {{2, false}, {3, true}, {12, true}, {13, false}};
  for (size_t i = 0; ok && i < sizeof(probes) / sizeof(probes[0]); i++) {
    uint8_t pixel[4];
    ok = fixture_read_pixel(fixture, state.buffer, probes[i].at, probes[i].at, pixel)
        && check((pixel[2] > 250 && pixel[0] < 5) == probes[i].inside, "the exact box ends on its device pixel");
  }
  wlr_swapchain_destroy(swapchain);
  wlr_output_state_finish(&state);
  wlr_buffer_drop(icon);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// An opaque wallpaper under a half faded-in optimized blur, under a translucent fill, against the wallpaper and the
// blur each tinted with the fill in its own pass: the optimized blur must sample the wallpaper untinted.
static bool blur_tint_case(struct fixture* fixture, bool folded, uint8_t out[4]) {
  static const float wallpaper[4] = {0.8f, 0.4f, 0.2f, 1.0f}, fill[4] = {0.054f, 0.162f, 0.108f, 0.27f};
  static const float straight[3] = {0.2f, 0.6f, 0.4f}, none[4] = {0}, blue[4] = {0, 0, 1, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_buffer* wall_buffer = painted_buffer(fixture, wallpaper);
  bool ok = check(wall_buffer != NULL, "buffer paints");
  if (ok) {
    struct wlr_scene_buffer* wall = wlr_scene_buffer_create(&scene->tree, wall_buffer);
    wlr_scene_buffer_set_tint(wall, folded ? fill : none);
    // The compositor marks the cache when the background changes; a bare scene renders it only once marked.
    wlr_scene_optimized_blur_mark_dirty(wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT));
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);
    wlr_scene_blur_set_alpha(blur, 0.5f);
    wlr_scene_blur_set_tint_mix(blur, straight, folded ? fill[3] : 0.0f);
    if (!folded) {
      wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, fill);
    }
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "scene renders");
    if (rendered != NULL) {
      ok &= fixture_read_pixel(fixture, rendered, TEST_WIDTH / 2, TEST_HEIGHT / 2, out);
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_buffer_drop(wall_buffer);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_blur_tint_fold(struct fixture* fixture) {
  uint8_t over[4], folded[4];
  bool ok = blur_tint_case(fixture, false, over) && blur_tint_case(fixture, true, folded);
  for (int c = 0; ok && c < 4; c++) {
    if (abs(over[c] - folded[c]) > 1) {
      fprintf(stderr, "  channel %d: fill over %u, folded %u\n", c, over[c], folded[c]);
      ok = false;
    }
  }
  return ok;
}

// A wallpaper split red | green under a half faded-in optimized blur, blended over the live wallpaper or faded in from
// the cache's sharp source: the same pixels across the edge. A white square above the cache source and under the blur
// shows through the blend; the source fade is opaque and hides it.
static bool blur_fade_case(struct fixture* fixture, bool from_source, uint8_t out[3][4]) {
  static const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1}, white[4] = {1, 1, 1, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 2, 4, 0, 1, 1, 1);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH / 2, TEST_HEIGHT, red);
  struct wlr_scene_rect* right = wlr_scene_rect_create(&scene->tree, TEST_WIDTH - TEST_WIDTH / 2, TEST_HEIGHT, green);
  wlr_scene_node_set_position(&right->node, TEST_WIDTH / 2, 0);
  wlr_scene_optimized_blur_mark_dirty(wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT));
  wlr_scene_rect_create(&scene->tree, 4, 4, white);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);
  wlr_scene_blur_set_fade_from_source(blur, from_source);
  wlr_scene_blur_set_alpha(blur, 0.5f);
  bool ok = true;
  // The first frame renders the cache; the second is the one a fade draws.
  for (int frame = 0; frame < 2 && ok; frame++) {
    wlr_scene_blur_set_alpha(blur, frame == 0 ? 0.6f : 0.5f);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "scene renders");
    if (rendered != NULL) {
      ok &= fixture_read_pixel(fixture, rendered, TEST_WIDTH / 2 - 2, TEST_HEIGHT / 2, out[0])
          && fixture_read_pixel(fixture, rendered, TEST_WIDTH / 2 + 1, TEST_HEIGHT / 2, out[1])
          && fixture_read_pixel(fixture, rendered, 1, 1, out[2]);
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_blur_fade_source(struct fixture* fixture) {
  uint8_t over[3][4], faded[3][4];
  bool ok = blur_fade_case(fixture, false, over) && blur_fade_case(fixture, true, faded);
  // Green: white adds it, the wallpaper (red at that corner) has almost none.
  ok &= check(over[2][1] > 120 && faded[2][1] < 60, "the blend shows the square, the source fade hides it");
  for (int i = 0; ok && i < 2; i++) {
    for (int c = 0; c < 4; c++) {
      if (abs(over[i][c] - faded[i][c]) > 1) {
        fprintf(stderr, "  pixel %d channel %d: blend over %u, source fade %u\n", i, c, over[i][c], faded[i][c]);
        ok = false;
      }
    }
  }
  return ok;
}

static uint32_t blur_model_next(uint32_t* state) {
  *state ^= *state << 13;
  *state ^= *state >> 17;
  *state ^= *state << 5;
  return *state;
}

static bool blur_model_render(struct fixture* fixture, struct wlr_scene_output* output, uint8_t* pixels) {
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
  bool ok = check(rendered != NULL, "scene renders")
      && check(read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, rendered->width * 4, pixels), "pixel readback");
  if (rendered != NULL) {
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  return ok;
}

// Model: random changes under a registered blur source tree, with no hand marks. After every change the cache the
// scene kept current draws the same pixels as a cache re-rendered whole.
static bool blur_source_model_seed(struct fixture* fixture, uint32_t seed) {
  enum { MAX_RECTS = 8, STEPS = 48, OPS = 12 };
  const uint32_t start = seed;
  static const float paint_a[4] = {0.9f, 0.2f, 0.1f, 1}, paint_b[4] = {0.1f, 0.3f, 0.8f, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 2, 2, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_tree* inner = wlr_scene_tree_create(source);
  struct wlr_scene_tree* hidden = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_enabled(&hidden->node, false);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);
  struct wlr_buffer* buffers[2] = {painted_buffer(fixture, paint_a), painted_buffer(fixture, paint_b)};
  bool ok = check(buffers[0] != NULL && buffers[1] != NULL, "buffers paint");
  struct wlr_scene_buffer* image = ok ? wlr_scene_buffer_create(source, buffers[0]) : NULL;
  if (image != NULL) {
    wlr_scene_buffer_set_dest_size(image, 6, 6);
  }
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_rect* rects[MAX_RECTS];
  int count = 0, shown = 0;
  uint8_t kept[TEST_WIDTH * TEST_HEIGHT * 4], whole[TEST_WIDTH * TEST_HEIGHT * 4];
  ok = ok && blur_model_render(fixture, output, kept);
  for (int step = 0; ok && step < STEPS; step++) {
    uint32_t op = blur_model_next(&seed) % OPS;
    struct wlr_scene_rect* rect = count > 0 ? rects[blur_model_next(&seed) % count] : NULL;
    int x = (int)(blur_model_next(&seed) % 18) - 2, y = (int)(blur_model_next(&seed) % 18) - 2;
    float colour[4] = {(blur_model_next(&seed) % 5) / 4.0f, (blur_model_next(&seed) % 5) / 4.0f,
                       (blur_model_next(&seed) % 5) / 4.0f, 1};
    struct wlr_scene_tree* parents[3] = {source, inner, hidden};
    if (op == 0 || rect == NULL) {
      if (count < MAX_RECTS) {
        rect = wlr_scene_rect_create(parents[blur_model_next(&seed) % 2], 1 + x % 8 + 2, 1 + y % 8 + 2, colour);
        wlr_scene_node_set_position(&rect->node, x, y);
        rects[count++] = rect;
      }
    } else if (op == 1) {
      for (int i = 0; i < count; i++) {
        if (rects[i] == rect) {
          rects[i] = rects[--count];
        }
      }
      wlr_scene_node_destroy(&rect->node);
    } else if (op == 2) {
      wlr_scene_node_set_position(&rect->node, x, y);
    } else if (op == 3) {
      wlr_scene_node_set_enabled(&rect->node, !rect->node.enabled);
    } else if (op == 4) {
      wlr_scene_node_reparent(&rect->node, parents[blur_model_next(&seed) % 3]);
    } else if (op == 5) {
      wlr_scene_rect_set_size(rect, 1 + (x + 2) % 9, 1 + (y + 2) % 9);
    } else if (op == 6) {
      wlr_scene_rect_set_color(rect, colour);
    } else if (op == 7) {
      if (x % 2 == 0) {
        wlr_scene_node_raise_to_top(&rect->node);
      } else {
        wlr_scene_node_lower_to_bottom(&rect->node);
      }
    } else if (op == 8) {
      x % 3 == 0 ? wlr_scene_node_set_enabled(&inner->node, !inner->node.enabled)
                 : wlr_scene_node_set_position(&inner->node, x / 2, y / 2);
    } else if (op == 9) {
      wlr_scene_set_background_color(scene, colour);
    } else if (op == 10) {
      shown ^= 1;
      wlr_scene_buffer_set_buffer(image, buffers[shown]);
      wlr_scene_node_set_position(&image->node, x, y);
    } else {
      wlr_scene_output_set_sdr_white_level(output, 80.0f + (float)(x + 2) * 20.0f);
    }
    ok = blur_model_render(fixture, output, kept);
    wlr_scene_optimized_blur_mark_dirty(cache);
    ok = ok && blur_model_render(fixture, output, whole);
    for (int i = 0; ok && i < TEST_WIDTH * TEST_HEIGHT * 4; i++) {
      if (abs(kept[i] - whole[i]) > 1) {
        fprintf(stderr, "  seed %u step %d op %u: pixel (%d, %d) channel %d kept %u, whole %u\n", start, step, op,
                i / 4 % TEST_WIDTH, i / 4 / TEST_WIDTH, i % 4, kept[i], whole[i]);
        ok = false;
      }
    }
  }
  wlr_scene_node_destroy(&scene->tree.node);
  for (int i = 0; i < 2; i++) {
    if (buffers[i] != NULL) {
      wlr_buffer_drop(buffers[i]);
    }
  }
  return ok;
}

static bool test_blur_source_model(struct fixture* fixture) {
  bool ok = true;
  for (uint32_t seed = 1; seed <= 16; seed++) {
    ok &= blur_source_model_seed(fixture, seed * 2654435761u);
  }
  return ok;
}

// A headless output of its own size. NULL when it cannot render.
static struct wlr_output* model_output(struct fixture* fixture, int width, int height) {
  struct wlr_output* output = wlr_headless_add_output(fixture->backend, width, height);
  if (!check(output != NULL && wlr_output_init_render(output, fixture->allocator, fixture->renderer), "model output")) {
    return NULL;
  }
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, width, height, 60000);
  const bool on = check(wlr_output_commit_state(output, &enable), "model output turns on");
  wlr_output_state_finish(&enable);
  if (!on) {
    wlr_output_destroy(output);
    return NULL;
  }
  return output;
}

static const struct fx_glass kRoleGlass;

// The red of a glass pixel (8,4) over a stored green backdrop, with a red window from row `top` down. The glass is a
// node of rows 0 to 7 whose shape starts at row 1 and is `height` rows tall. `role`: role glass, which draws inside
// its shape only; else a plain blur, which draws all of its node.
static bool glass_beside_case(struct fixture* fixture, bool role, float height, int top, int* red_shown) {
  static const float green[4] = {0, 1, 0, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 2, 2, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, green);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  wlr_scene_node_set_position(&wlr_scene_rect_create(&scene->tree, TEST_WIDTH, 8, red)->node, 0, top);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, 10, 8);
  wlr_scene_node_set_position(&glass->node, 3, 0);
  wlr_scene_blur_set_adaptive(glass, true);
  wlr_scene_blur_set_liquid_shape_exact(
      glass, &(struct wlr_fbox){.x = 1, .y = 1, .width = 8, .height = height}, 3.0f, 0.0f
  );
  if (role) {
    struct fx_glass recipe = kRoleGlass;
    recipe.blur = 2.5f;
    wlr_scene_blur_set_glass(glass, &recipe);
  }
  static uint8_t shown[TEST_WIDTH * TEST_HEIGHT * 4];
  const bool ok = blur_model_render(fixture, output, shown);
  *red_shown = shown[(4 * TEST_WIDTH + 8) * 4 + 2];
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Role glass keeps the stored backdrop while a window lies beside its shape, also in the pixel of room its node has
// around the shape. A window under the shape shows through, and so does one under a plain blur's node.
static bool test_glass_beside_window(struct fixture* fixture) {
  int alone = 0, beside = 0, under = 0, noise = 0, into = 0, plain_alone = 0, plain_under = 0;
  // The shape covers rows 1 to 6: no window on screen, one from row 7, one from row 6. A shape that reaches 1/128 px
  // into the window's first row lies on it; 1/512 px is within the noise of a still shape.
  const bool ok = glass_beside_case(fixture, true, 6, TEST_HEIGHT, &alone)
      && glass_beside_case(fixture, true, 6, 7, &beside)
      && glass_beside_case(fixture, true, 6, 6, &under)
      && glass_beside_case(fixture, true, 6 + 1.0f / 512.0f, 7, &noise)
      && glass_beside_case(fixture, true, 6 + 1.0f / 128.0f, 7, &into)
      && glass_beside_case(fixture, false, 6, TEST_HEIGHT, &plain_alone)
      && glass_beside_case(fixture, false, 6, 7, &plain_under);
  if (!ok) {
    return false;
  }
  if (abs(beside - alone) > 1
      || abs(noise - alone) > 1
      || under - alone < 8
      || into - alone < 8
      || plain_under - plain_alone < 8) {
    fprintf(
        stderr,
        "  red in role glass: no window %d, beside %d, under %d, shape 1/512 px in %d, 1/128 px in %d; in a plain "
        "blur: no window %d, under its node %d\n",
        alone, beside, under, noise, into, plain_alone, plain_under
    );
    return false;
  }
  return true;
}

// An output's layout serial follows what is visible on that output only.
static bool test_output_layout_serial(struct fixture* fixture) {
  static const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_buffer* first = painted_buffer(fixture, red);
  struct wlr_buffer* second = painted_buffer(fixture, green);
  bool ok = check(output != NULL && first != NULL && second != NULL, "buffers paint");
  if (ok) {
    struct wlr_scene_buffer* window = wlr_scene_buffer_create(&scene->tree, first);
    struct wlr_scene_tree* hidden = wlr_scene_tree_create(&scene->tree);
    wlr_scene_node_set_enabled(&hidden->node, false);
    const uint64_t shown = wlr_scene_output_layout_serial(output);
    wlr_scene_buffer_set_buffer_with_damage(window, second, NULL);
    ok = check(wlr_scene_output_layout_serial(output) == shown, "new content leaves the layout serial");
    struct wlr_scene_buffer* other = wlr_scene_buffer_create(hidden, first);
    wlr_scene_node_set_position(&other->node, 3, 0);
    ok = check(wlr_scene_output_layout_serial(output) == shown, "a window in a hidden tree leaves the layout serial") && ok;
    wlr_scene_node_set_position(&other->node, 100000, 0);
    wlr_scene_node_set_enabled(&hidden->node, true);
    ok = check(wlr_scene_output_layout_serial(output) == shown, "a window outside the output leaves its layout serial") && ok;
    wlr_scene_node_set_position(&other->node, 3, 0);
    const uint64_t entered = wlr_scene_output_layout_serial(output);
    ok = check(entered != shown, "a window that enters the output changes its layout serial") && ok;
    wlr_scene_node_set_enabled(&hidden->node, false);
    ok = check(wlr_scene_output_layout_serial(output) != entered, "a window that hides changes the layout serial") && ok;
  }
  wlr_scene_node_destroy(&scene->tree.node);
  if (first != NULL) {
    wlr_buffer_drop(first);
  }
  if (second != NULL) {
    wlr_buffer_drop(second);
  }
  return ok;
}

// What lies at a point stays the same through new content of the same size, and changes with a move.
static bool test_scene_hit_serial(struct fixture* fixture) {
  static const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_buffer* first = painted_buffer(fixture, red);
  struct wlr_buffer* second = painted_buffer(fixture, green);
  bool ok = check(first != NULL && second != NULL, "buffers paint");
  if (ok) {
    struct wlr_scene_buffer* window = wlr_scene_buffer_create(&scene->tree, first);
    const uint64_t shown = wlr_scene_hit_serial(scene);
    wlr_scene_buffer_set_buffer_with_damage(window, second, NULL);
    ok = check(wlr_scene_hit_serial(scene) == shown, "new content of the same size leaves the hit serial");
    wlr_scene_node_set_position(&window->node, 3, 0);
    ok = check(wlr_scene_hit_serial(scene) != shown, "a moved node changes the hit serial") && ok;
  }
  wlr_scene_node_destroy(&scene->tree.node);
  if (first != NULL) {
    wlr_buffer_drop(first);
  }
  if (second != NULL) {
    wlr_buffer_drop(second);
  }
  return ok;
}

// Model: glass at strengths below 1 over the cached backdrop while random changes rebuild parts of it and the nodes
// move. Every frame draws what a cache re-rendered whole draws, so a strength slot never shows a stale backdrop.
// A wide blur (wide_size > 0) runs on an output that holds several times its reach, so parts of the stored blur outlive
// each change. An even size stores it at half size, and an odd one, or noise, at full size.
static bool blur_strength_model_seed(struct fixture* fixture, uint32_t seed, int wide_size) {
  const bool wide = wide_size > 0;
  enum { NODES = 3, STEPS = 40 };
  const uint32_t OPS = wide ? 6 : 5;
  const uint32_t start = seed;
  static const float strengths[2] = {0.5f, 0.25f};
  const int width = wide ? wide_size : TEST_WIDTH, height = wide ? wide_size + 2 : TEST_HEIGHT, unit = wide ? 16 : 1;
  struct wlr_output* screen = wide ? model_output(fixture, width, height) : fixture->output;
  if (screen == NULL) {
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, screen);
  wlr_scene_set_blur_data(scene, wide ? 3 : 2, wide ? 5 : 2, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1};
  wlr_scene_rect_create(source, width, height, base);
  struct wlr_scene_rect* spot = wlr_scene_rect_create(source, wide ? 24 : 2, wide ? 24 : 2, base);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, width, height);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_blur* nodes[NODES];
  for (int i = 0; i < NODES; i++) {
    nodes[i] = wlr_scene_blur_create(&scene->tree, 4 * unit, 4 * unit);
    wlr_scene_blur_set_should_only_blur_bottom_layer(nodes[i], true);
    // One node of the wide blur samples the optimized blur itself.
    wlr_scene_blur_set_strength(nodes[i], wide && i == 2 ? 1.0f : strengths[i % 2]);
    wlr_scene_node_set_position(&nodes[i]->node, i * 5 * unit, i * 5 * unit);
  }
  uint8_t *kept = malloc((size_t)width * height * 4), *whole = malloc((size_t)width * height * 4);
  bool ok = check(kept != NULL && whole != NULL, "pixel memory") && blur_model_render(fixture, output, kept);
  float noise = 0;
  for (int step = 0; ok && step < STEPS; step++) {
    const uint32_t op = blur_model_next(&seed) % OPS;
    struct wlr_scene_blur* node = nodes[blur_model_next(&seed) % NODES];
    const int x = (int)(blur_model_next(&seed) % (uint32_t)(width - 1));
    const int y = (int)(blur_model_next(&seed) % (uint32_t)(height - 1));
    if (op == 0) {
      const float colour[4] = {(blur_model_next(&seed) % 5) / 4.0f, (blur_model_next(&seed) % 5) / 4.0f, 0.5f, 1};
      wlr_scene_rect_set_color(spot, colour);
    } else if (op == 1) {
      wlr_scene_node_set_position(&spot->node, x, y);
    } else if (op == 2) {
      wlr_scene_node_set_position(&node->node, x, y);
    } else if (op == 3) {
      wlr_scene_blur_set_size(node, 1 + x % (8 * unit), 1 + y % (8 * unit));
    } else if (op == 4) {
      wlr_scene_blur_set_strength(node, strengths[x % 2]);
    } else {
      noise = x % 2 == 0 ? 0 : 0.02f;
      wlr_scene_set_blur_data(scene, 3, y % 2 == 0 ? 5 : 1, noise, 1, 1, 1);
    }
    // Frames after a change pass the rebuilt and the still backdrop rules of the strength slots.
    const int frames = 1 + (int)(blur_model_next(&seed) % 4);
    for (int f = 0; ok && f < frames; f++) {
      ok = blur_model_render(fixture, output, kept);
    }
    if (!ok || blur_model_next(&seed) % 3 != 0) {
      continue;
    }
    // The reference starts from no effect buffers: a stale strength slot would draw the same stale pixels in both.
    fx_renderer_clear_output_effect_buffers(screen);
    wlr_scene_optimized_blur_mark_dirty(cache);
    ok = blur_model_render(fixture, output, whole);
    for (int i = 0; ok && i < width * height * 4; i++) {
      // A pixel's noise is a hash of its place in the quad, whose last bits depend on the quad's size.
      if (abs(kept[i] - whole[i]) > 1 + (int)ceilf(noise * 255.0f)) {
        fprintf(
            stderr, "  seed %u step %d op %u: pixel (%d, %d) channel %d kept %u, whole %u\n", start, step, op,
            i / 4 % width, i / 4 / width, i % 4, kept[i], whole[i]
        );
        ok = false;
      }
    }
  }
  free(kept);
  free(whole);
  wlr_scene_node_destroy(&scene->tree.node);
  if (wide) {
    wlr_output_destroy(screen);
  }
  return ok;
}

// Leave just one unheld slot, then request two new levels for the same fade.
static bool blur_strength_fade_pressure(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 2, 2, 0, 0.5f, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1};
  wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, 8, 8);
  wlr_scene_blur_set_should_only_blur_bottom_layer(glass, true);
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = true;
  for (int i = 0; ok && i < 5; i++) {
    wlr_scene_blur_set_strength(glass, 0.5f + 0.05f * i);
    ok = blur_model_render(fixture, output, pixels) && blur_model_render(fixture, output, pixels);
  }
  wlr_scene_blur_set_full_strength(glass, 0.8f);
  // A level is stored from its second frame on, and the half level is first asked for once the full one is stored.
  for (int step = 0; ok && step < 3; step++) {
    wlr_scene_blur_set_strength(glass, 0.62f + 0.04f * step);
    ok = blur_model_render(fixture, output, pixels);
  }
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  struct fx_framebuffer* full = NULL;
  struct fx_framebuffer* half = NULL;
  if (fbos != NULL) {
    for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
      struct fx_strength_blur* slot = &fbos->strength_blurs[i];
      if (slot->strength == 0.8f) {
        full = slot->buffer;
      } else if (slot->strength == 0.4f) {
        half = slot->buffer;
      }
    }
  }
  ok &= check(full != NULL && half != NULL && full != half, "a fade keeps both levels under cache pressure");
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A wallpaper that samples the cached backdrop keeps that buffer when the backdrop changes, and the rest of the
// backdrop is copied to a new one. When that copy or its buffer fails, the next frame renders the whole backdrop again.
static bool blur_source_failure(struct fixture* fixture, void (*fail)(struct wlr_renderer*, bool)) {
  static const float paint[4] = {0.9f, 0.2f, 0.1f, 1}, added[4] = {0.1f, 0.3f, 0.8f, 1};
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);
  struct wlr_buffer* wallpaper = painted_buffer(fixture, paint);
  bool ok = check(wallpaper != NULL, "wallpaper paints");
  if (ok) {
    pixman_region32_t opaque;
    pixman_region32_init_rect(&opaque, 0, 0, TEST_WIDTH, TEST_HEIGHT);
    struct wlr_scene_buffer* image = wlr_scene_buffer_create(source, wallpaper);
    wlr_scene_buffer_set_opaque_region(image, &opaque);
    pixman_region32_fini(&opaque);
  }
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  uint8_t kept[TEST_WIDTH * TEST_HEIGHT * 4], whole[TEST_WIDTH * TEST_HEIGHT * 4];
  ok = ok && blur_model_render(fixture, output, kept);
  fx_renderer_share_backdrops(renderer);
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok = ok
      && check(
           fbos != NULL
               && fbos->optimized_source_copy != NULL
               && fbos->optimized_source_copy->buffer == fbos->optimized_no_blur_buffer,
           "the wallpaper samples the backdrop"
      );
  if (ok) {
    wlr_scene_rect_create(source, 2, 2, added);
    fail(fixture->renderer, true);
    fixture->output->needs_frame = false;
    ok = blur_model_render(fixture, output, kept);
    fail(fixture->renderer, false);
    ok = ok
        && check(fixture->output->needs_frame, "a failed backdrop asks for another frame")
        && blur_model_render(fixture, output, kept);
    fx_renderer_clear_output_effect_buffers(fixture->output);
    wlr_scene_optimized_blur_mark_dirty(cache);
    ok = ok && blur_model_render(fixture, output, whole);
  }
  for (int i = 0; ok && i < TEST_WIDTH * TEST_HEIGHT * 4; i++) {
    if (abs(kept[i] - whole[i]) > 1) {
      fprintf(
          stderr, "  pixel (%d, %d) channel %d: %u after the failure, %u whole\n", i / 4 % TEST_WIDTH,
          i / 4 / TEST_WIDTH, i % 4, kept[i], whole[i]
      );
      ok = false;
    }
  }
  wlr_scene_node_destroy(&scene->tree.node);
  if (wallpaper != NULL) {
    wlr_buffer_drop(wallpaper);
  }
  return ok;
}

static bool test_blur_source_copy_failure(struct fixture* fixture) {
  return blur_source_failure(fixture, fx_renderer_fail_target_copies_for_test)
      && blur_source_failure(fixture, fx_renderer_fail_new_buffers_for_test);
}

// The buffers an idle output gave up come back between two frames, when no GL context is current.
static bool test_frame_buffers_restore(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 2, 2, 0, 1, 1, 1);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, base);
  wlr_scene_blur_create(&scene->tree, 8, 8);
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = blur_model_render(fixture, output, pixels);
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok = ok && check(fbos != NULL && fbos->output.effects_buffer != NULL, "a live blur has its buffer");
  if (ok) {
    fx_renderer_trim_frame_buffers(
        renderer, get_current_time_msec() + 2 * FX_FRAME_BUFFER_IDLE_MS, FX_FRAME_BUFFER_IDLE_MS
    );
    ok = check(fbos->output.effects_buffer == NULL, "an idle output gives it up");
    wlr_egl_unset_current(renderer->egl);
    int steps = 0;
    while (fx_renderer_restore_frame_buffer(renderer) && steps < 100) {
      steps++;
    }
    ok = ok
        && check(steps < 100, "the restore ends")
        && check(fbos->output.effects_buffer != NULL, "the restore makes it again")
        && check(eglGetCurrentContext() == EGL_NO_CONTEXT, "the restore leaves no context current");
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A probe-only node reads its backdrop without the scene's grade; glass at the same strength draws graded, whichever of
// the two asks for the stored blur first.
static bool test_blur_probe_grade(struct fixture* fixture) {
  bool ok = true;
  for (int c = 0; ok && c < 4; c++) {
    const bool probe_first = c & 1;
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_set_blur_data(scene, 2, 2, 0, 0.5f, 1, 1);
    struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
    const float base[4] = {0.2f, 0.6f, 0.3f, 1};
    wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
    struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    wlr_scene_optimized_blur_add_source(cache, &source->node);
    struct wlr_scene_blur* nodes[2];
    for (int i = 0; i < 2; i++) {
      nodes[i] = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
      wlr_scene_blur_set_should_only_blur_bottom_layer(nodes[i], true);
      wlr_scene_blur_set_strength(nodes[i], c & 2 ? 0.75f : 1.0f);
    }
    struct wlr_scene_blur* probe = nodes[probe_first ? 0 : 1];
    wlr_scene_blur_set_backdrop_sampling(probe, true);
    wlr_scene_blur_set_probe_only(probe, true);
    wlr_scene_node_set_enabled(&probe->node, false);
    uint8_t alone[TEST_WIDTH * TEST_HEIGHT * 4], beside[TEST_WIDTH * TEST_HEIGHT * 4];
    ok = blur_model_render(fixture, output, alone);
    fx_renderer_clear_output_effect_buffers(fixture->output);
    wlr_scene_optimized_blur_mark_dirty(cache);
    wlr_scene_node_set_enabled(&probe->node, true);
    ok = ok && blur_model_render(fixture, output, beside);
    int worst = 0;
    for (size_t i = 0; ok && i < sizeof(alone); i++) {
      const int difference = abs((int)alone[i] - (int)beside[i]);
      worst = difference > worst ? difference : worst;
    }
    if (worst > 1) {
      fprintf(
          stderr, "  strength %.2f, %s first: off by %d\n", c & 2 ? 0.75 : 1.0, probe_first ? "probe" : "glass", worst
      );
    }
    ok = ok && check(worst <= 1, "a probe changes no glass beside it");
    wlr_scene_node_destroy(&scene->tree.node);
    fx_renderer_clear_output_effect_buffers(fixture->output);
  }
  return ok;
}

static bool test_blur_strength_model(struct fixture* fixture) {
  bool ok = blur_strength_fade_pressure(fixture);
  for (uint32_t seed = 1; seed <= 16; seed++) {
    ok &= blur_strength_model_seed(fixture, seed * 2654435761u, 0);
    ok &= blur_strength_model_seed(fixture, seed * 2654435761u, 258);
    ok &= blur_strength_model_seed(fixture, seed * 2654435761u, 259);
  }
  return ok;
}

// A cache that re-renders under an opaque node draws what lies there, and those nodes stay covered all the time.
static bool test_blur_covered_node(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1}, cover[4] = {0, 0, 0, 1};
  struct wlr_scene_rect* covered = wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, cover);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, 8, 8);
  wlr_scene_blur_set_should_only_blur_bottom_layer(glass, true);
  const struct wlr_box screen = {.width = TEST_WIDTH, .height = TEST_HEIGHT};
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = true;
  for (int i = 0; ok && i < 3; i++) {
    const float colour[4] = {i == 0 ? 1 : 0, i == 1 ? 1 : 0, i == 2 ? 1 : 0, 1};
    wlr_scene_rect_set_color(covered, colour);
    wlr_scene_optimized_blur_mark_dirty(cache);
    ok = check(!wlr_scene_node_visible_in_box(&covered->node, &screen), "a covered node stays culled before the frame")
        && blur_model_render(fixture, output, pixels)
        && check(!wlr_scene_node_visible_in_box(&covered->node, &screen), "a covered node stays culled after the frame");
    const uint8_t* middle = &pixels[(4 * TEST_WIDTH + 4) * 4];
    ok = ok && check(middle[2 - i] > 200 && middle[(3 - i) % 3] < 50, "the glass shows the covered node's new colour");
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Live glass keeps what it samples drawn while some of it shows, however the opaque nodes over it come and go, and no
// longer than that.
static bool test_blur_covered_live(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1}, cover[4] = {0, 0, 0, 1};
  struct wlr_scene_rect* backdrop = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, 4, 4);
  wlr_scene_node_set_position(&glass->node, 2, 2);
  struct wlr_scene_rect* left = wlr_scene_rect_create(&scene->tree, 4, TEST_HEIGHT, cover);
  struct wlr_scene_rect* right = wlr_scene_rect_create(&scene->tree, TEST_WIDTH - 4, TEST_HEIGHT, cover);
  wlr_scene_node_set_position(&right->node, 4, 0);
  const struct wlr_box screen = {.width = TEST_WIDTH, .height = TEST_HEIGHT};
  const struct wlr_box under_left = {.x = 3, .y = 3, .width = 1, .height = 1};
  const struct wlr_box under_right = {.x = 4, .y = 3, .width = 1, .height = 1};
  bool ok = check(!wlr_scene_node_visible_in_box(&backdrop->node, &screen), "covered glass keeps nothing drawn");
  for (int i = 0; ok && i < 8; i++) {
    struct wlr_scene_rect* first = i & 1 ? left : right;
    struct wlr_scene_rect* second = i & 1 ? right : left;
    struct wlr_scene_rect* closes_first = i & 2 ? second : first;
    struct wlr_scene_rect* closes_last = i & 2 ? first : second;
    if (i & 4) {
      wlr_scene_update_batch_begin(scene);
    }
    wlr_scene_node_set_enabled(&first->node, false);
    if (i & 4) {
      wlr_scene_update_batch_end(scene);
    }
    ok = check(wlr_scene_node_visible_in_box(&backdrop->node, &under_left)
                   && wlr_scene_node_visible_in_box(&backdrop->node, &under_right),
               "glass that shows in part keeps its whole backdrop drawn");
    wlr_scene_node_set_enabled(&second->node, false);
    wlr_scene_node_set_enabled(&closes_first->node, true);
    ok = ok && check(wlr_scene_node_visible_in_box(&backdrop->node, &screen), "half covered glass keeps its backdrop");
    wlr_scene_node_set_enabled(&closes_last->node, true);
    ok = ok && check(!wlr_scene_node_visible_in_box(&backdrop->node, &screen), "glass covered in steps lets it go")
        && check(!wlr_scene_node_visible_in_box(&glass->node, &screen), "covered glass is not visible itself");
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A whole mark over a valid cache waits in pending where no blur node samples it. The frame after
// wlr_scene_optimized_blur_settle renders it whole, so a glass node that then moves there renders no cache part.
static bool test_blur_settle(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1}, on[4] = {1, 1, 1, 1}, off[4] = {0, 0, 0, 1};
  wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, 4, 4);
  wlr_scene_blur_set_should_only_blur_bottom_layer(glass, true);
  // A rect outside the source that changes each frame, so every frame renders.
  struct wlr_scene_rect* ticker = wlr_scene_rect_create(&scene->tree, 1, 1, on);
  wlr_scene_node_set_position(&ticker->node, TEST_WIDTH - 1, TEST_HEIGHT - 1);
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = blur_model_render(fixture, output, pixels) && blur_model_render(fixture, output, pixels);
  wlr_scene_optimized_blur_mark_dirty(cache);
  wlr_scene_rect_set_color(ticker, off);
  ok = ok && blur_model_render(fixture, output, pixels);
  ok = ok && check(wlr_scene_optimized_blur_settle(cache), "settle asks for the frame that finishes the cache");
  ok = ok && blur_model_render(fixture, output, pixels);
  ok = ok && check(!wlr_scene_optimized_blur_settle(cache), "a finished cache has nothing to settle");
  const uint64_t before = fx_output_optimized_blur_pixels_for_test(fixture->output);
  wlr_scene_node_set_position(&glass->node, 10, 10);
  ok = ok && blur_model_render(fixture, output, pixels);
  const uint64_t after = fx_output_optimized_blur_pixels_for_test(fixture->output);
  if (ok && after != before) {
    fprintf(stderr, "  the move re-rendered %llu cache px\n", (unsigned long long)(after - before));
  }
  ok &= check(after == before, "a glass node over a settled cache renders no cache part");
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_blur_settle_covered(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1}, window[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_blur_set_should_only_blur_bottom_layer(glass, true);
  wlr_scene_rect_create(&scene->tree, 6, 6, window);
  bool ok = check(swapchain != NULL, "covered settle swapchain") && warm_up(output, swapchain);
  int asked = 0;
  for (int i = 0; ok && i < 4; i++) {
    struct wlr_output_state state;
    struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
    ok = check(buffer != NULL, "covered settle frame");
    if (buffer != NULL) {
      wlr_buffer_unlock(buffer);
    }
    wlr_output_state_finish(&state);
    asked += ok && wlr_scene_optimized_blur_settle(cache);
  }
  ok = ok && check(asked == 1, "a covered cache settles in one frame");
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// What a display shows of `state`: the state's buffer, then its layers from the bottom one, each blended by its alpha.
static bool plane_model_shown(
    struct fixture* fixture, const struct wlr_output_state* state, int width, int height, uint8_t* shown
) {
  memset(shown, 0, (size_t)width * height * 4);
  const size_t layers = state->committed & WLR_OUTPUT_STATE_LAYERS ? state->layers_len : 0;
  for (size_t i = 0; i <= layers; i++) {
    struct wlr_buffer* buffer = i == 0 ? state->buffer : state->layers[i - 1].buffer;
    struct wlr_box dst = i == 0 ? state->buffer_dst_box : state->layers[i - 1].dst_box;
    struct wlr_fbox src = i == 0 ? state->buffer_src_box : state->layers[i - 1].src_box;
    if (buffer == NULL) {
      continue;
    }
    if (wlr_box_empty(&dst)) {
      dst.width = buffer->width;
      dst.height = buffer->height;
    }
    if (wlr_fbox_empty(&src)) {
      src = (struct wlr_fbox){.width = buffer->width, .height = buffer->height};
    }
    if (!check(src.width == dst.width && src.height == dst.height, "no plane scales its buffer")) {
      return false;
    }
    uint8_t* pixels = malloc((size_t)buffer->width * buffer->height * 4);
    const bool read = pixels != NULL
        && check(read_buffer(fixture, buffer, DRM_FORMAT_ARGB8888, buffer->width * 4, pixels), "plane readback");
    struct wlr_dmabuf_attributes dmabuf;
    const bool has_alpha = !wlr_buffer_get_dmabuf(buffer, &dmabuf)
        || (dmabuf.format != DRM_FORMAT_XRGB8888 && dmabuf.format != DRM_FORMAT_XBGR8888);
    for (int y = 0; read && y < dst.height; y++) {
      for (int x = 0; x < dst.width; x++) {
        uint8_t* from = &pixels[((y + (int)src.y) * buffer->width + x + (int)src.x) * 4];
        uint8_t* to = &shown[((y + dst.y) * width + x + dst.x) * 4];
        if (!has_alpha) {
          from[3] = 255;
        }
        for (int c = 0; c < 4; c++) {
          const int value = from[c] + (to[c] * (255 - from[3]) + 127) / 255;
          to[c] = value > 255 ? 255 : value;
        }
      }
    }
    free(pixels);
    if (!read) {
      return false;
    }
  }
  // The desktop covers the whole screen: a pixel that is not opaque in the end is one the picture lost.
  for (int i = 0; i < width * height; i++) {
    if (shown[i * 4 + 3] < 252) {
      fprintf(stderr, "  (%d,%d) has alpha %d\n", i % width, i / width, shown[i * 4 + 3]);
      return check(false, "the planes cover the screen opaquely");
    }
  }
  return true;
}

// An X format keeps no alpha: clears the alpha bytes of the screen buffer that this frame drew without its alpha view,
// whatever the driver under test left in them.
static bool plane_model_lose_alpha(
    struct fixture* fixture, struct wlr_scene_output* scene_output, const struct wlr_output_state* state
) {
  if (scene_output->plane_layout == WLR_SCENE_PLANE_UNDER
      || wlr_scene_output_direct_scanout_status(scene_output) == WLR_SCENE_DIRECT_SCANOUT_ACTIVE) {
    return true;
  }
  struct wlr_buffer* screen = state->buffer;
  struct wlr_buffer* view = format_view_lock(screen, true);
  if (view == NULL || view == screen) {
    wlr_buffer_unlock(view);
    return check(view != NULL, "alpha view of the screen buffer");
  }
  struct wlr_egl_context previous;
  bool ok = check(wlr_egl_make_current(fx_get_renderer(fixture->renderer)->egl, &previous), "alpha clears");
  if (ok) {
    const GLuint fbo = fx_renderer_get_buffer_fbo(fixture->renderer, view);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    ok = check(fbo != 0 && glGetError() == GL_NO_ERROR, "alpha clears");
    wlr_egl_restore_context(&previous);
  }
  wlr_buffer_unlock(view);
  return ok;
}

// Model: a window that keeps changing on a plane of its own, under and over the picture of the rest, while the desktop
// around it changes at random. Every frame shows what a scene without planes composites.
static bool planes_model_seed(struct fixture* fixture, uint32_t seed, int layouts[3]) {
  enum { SIZE = 64, WIDTH = 40, HEIGHT = 36, STEPS = 60, SPOT = 6 };
  const uint32_t start = seed;
  struct scene_copy {
    struct wlr_output* output;
    struct wlr_scene* scene;
    struct wlr_scene_output* scene_output;
    struct wlr_scene_rect *backdrop, *ring, *panel;
    struct wlr_scene_shadow* shadow;
    struct wlr_scene_buffer* window;
    struct wlr_scene_blur *under, *glass;
  } copies[2] = {0};
  // Two pictures of a window, opaque and translucent, each also with a changed spot.
  struct wlr_buffer* buffers[8] = {0};
  bool ok = true;
  for (int i = 0; i < 8 && ok; i++) {
    const float alpha = i < 4 ? 1.0f : 0.6f;
    buffers[i] = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, WIDTH, HEIGHT);
    struct wlr_render_pass* paint =
        buffers[i] != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, buffers[i], NULL) : NULL;
    if (!check(paint != NULL, "window buffer paints")) {
      ok = false;
      break;
    }
    for (int tile = 0; tile < 5; tile++) {
      const float level = 0.2f * tile + (i & 2 ? 0.1f : 0.0f);
      const struct wlr_box box = {.x = tile * 8, .width = 8, .height = HEIGHT};
      wlr_render_pass_add_rect(
          paint,
          &(struct wlr_render_rect_options){
              .box = box,
              .color = {level * alpha, (1.0f - level) * alpha, (i & 2 ? 0.8f : 0.3f) * alpha, alpha},
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          }
      );
    }
    if (i & 1) {
      wlr_render_pass_add_rect(
          paint,
          &(struct wlr_render_rect_options){
              .box = {.x = 12, .y = 10, .width = SPOT, .height = SPOT},
              .color = {alpha, 0, 0, alpha},
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          }
      );
    }
    ok = check(wlr_render_pass_submit(paint), "window buffer submits");
  }
  static const float base[4] = {0.2f, 0.6f, 0.3f, 1}, dark[4] = {0, 0, 0, 0.5f}, tint[4] = {0.1f, 0.2f, 0.4f, 0.5f};
  static const float light[4] = {0.2f, 0.2f, 0.2f, 0.2f};
  for (int i = 0; i < 2 && ok; i++) {
    struct scene_copy* copy = &copies[i];
    copy->output = wlr_headless_add_output(fixture->backend, SIZE, SIZE);
    if (!check(
            copy->output != NULL && wlr_output_init_render(copy->output, fixture->allocator, fixture->renderer),
            "output for the planes"
        )) {
      ok = false;
      break;
    }
    struct wlr_output_state enable;
    wlr_output_state_init(&enable);
    wlr_output_state_set_enabled(&enable, true);
    wlr_output_state_set_custom_mode(&enable, SIZE, SIZE, 60000);
    ok = check(wlr_output_commit_state(copy->output, &enable), "output turns on");
    wlr_output_state_finish(&enable);
    copy->scene = wlr_scene_create();
    copy->scene_output = wlr_scene_output_create(copy->scene, copy->output);
    wlr_scene_output_set_planes_for_test(copy->scene_output, i == 0);
    wlr_scene_output_set_overlay_planes_enabled(copy->scene_output, i == 0);
    wlr_scene_set_blur_data(copy->scene, 2, 2, 0, 1, 1, 1);
    struct wlr_scene_tree* root = &copy->scene->tree;
    wlr_scene_rect_create(root, SIZE, SIZE, base);
    copy->backdrop = wlr_scene_rect_create(root, 20, 20, tint);
    copy->under = wlr_scene_blur_create(root, 24, 24);
    copy->shadow = wlr_scene_shadow_create(root, WIDTH + 16, HEIGHT + 16, 6, 4, dark);
    copy->window = wlr_scene_buffer_create(root, buffers[0]);
    copy->ring = wlr_scene_rect_create(root, WIDTH, HEIGHT, light);
    wlr_scene_rect_set_ring(copy->ring, 1);
    copy->glass = wlr_scene_blur_create(root, 14, 14);
    copy->panel = wlr_scene_rect_create(root, 14, 14, tint);
  }
  int shown = 0, x = 12, y = 14, radius = 6;
  bool opaque_region = true, panel = true;
  uint8_t pixels[2][SIZE * SIZE * 4];
  for (int step = 0; step < STEPS && ok; step++) {
    const uint32_t op = blur_model_next(&seed) % 10;
    const uint32_t a = blur_model_next(&seed), b = blur_model_next(&seed);
    // The window keeps changing, mostly all of it.
    const bool spot_only = blur_model_next(&seed) % 3 == 0;
    shown = spot_only ? shown ^ 1 : (shown & 4) | ((shown ^ 2) & 3);
    if (op == 0) {
      shown ^= 4;
      opaque_region = shown < 4;
    } else if (op == 1) {
      x = a % (SIZE - WIDTH);
      y = b % (SIZE - HEIGHT);
    } else if (op == 2) {
      radius = radius == 0 ? 6 : 0;
    } else if (op == 3) {
      panel = !panel;
    }
    for (int i = 0; i < 2; i++) {
      struct scene_copy* copy = &copies[i];
      pixman_region32_t spot;
      pixman_region32_init_rect(&spot, 12, 10, SPOT, SPOT);
      wlr_scene_buffer_set_buffer_with_damage(copy->window, buffers[shown], spot_only && op != 0 ? &spot : NULL);
      pixman_region32_fini(&spot);
      pixman_region32_t opaque;
      pixman_region32_init_rect(&opaque, 0, 0, opaque_region ? WIDTH : 0, opaque_region ? HEIGHT : 0);
      wlr_scene_buffer_set_opaque_region(copy->window, &opaque);
      pixman_region32_fini(&opaque);
      wlr_scene_buffer_set_corner_radii(copy->window, corner_radii_all(radius));
      wlr_scene_node_set_position(&copy->window->node, x, y);
      wlr_scene_node_set_position(&copy->shadow->node, x - 8, y - 8);
      wlr_scene_node_set_position(&copy->ring->node, x, y);
      wlr_scene_rect_set_corner_radii(copy->ring, corner_radii_all(radius));
      const struct wlr_box hole = {1, 1, WIDTH - 2, HEIGHT - 2};
      wlr_scene_rect_set_clipped_region(
          copy->ring, (struct clipped_region){.area = hole, .corners = corner_radii_all(radius > 0 ? radius - 1 : 0)}
      );
      // A live blur reads stale pixels under an opaque window above it, so a composite there depends on past frames.
      wlr_scene_node_set_enabled(&copy->under->node, !opaque_region);
      wlr_scene_node_set_enabled(&copy->glass->node, panel);
      wlr_scene_node_set_enabled(&copy->panel->node, panel);
      if (op == 4) {
        wlr_scene_node_set_position(&copy->glass->node, a % (SIZE - 14), b % (SIZE - 14));
      } else if (op == 5) {
        wlr_scene_node_set_position(&copy->panel->node, a % (SIZE - 14), b % (SIZE - 14));
      } else if (op == 6) {
        wlr_scene_rect_set_color(copy->backdrop, (float[4]){(a % 5) * 0.25f, (b % 5) * 0.25f, 0.5f, 1});
        wlr_scene_node_set_position(&copy->backdrop->node, a % (SIZE - 20), b % (SIZE - 20));
      } else if (op == 7 && i == 0) {
        wlr_scene_output_settle_planes(copy->scene_output);
      } else if (op == 8) {
        wlr_scene_node_set_position(&copy->under->node, a % (SIZE - 24), b % (SIZE - 24));
      }
      struct wlr_output_state state;
      bool refused = false;
      if (op == 9) {
        // A frame whose drawing failed: its buffer holds anything.
        wlr_output_state_init(&state);
        ok = ok && check(wlr_scene_output_build_state(copy->scene_output, &state, NULL), "failing frame builds");
        struct wlr_buffer* picture = wlr_scene_output_picture(copy->scene_output);
        ok = ok
            && paint_buffer(
                 fixture, picture != NULL ? picture : state.buffer, (struct wlr_render_color){.b = 1, .a = 1}
            );
        wlr_output_state_finish(&state);
        refused = wlr_scene_output_planes_active(copy->scene_output);
        wlr_scene_output_discard_frame(copy->scene_output, true);
      }
      wlr_output_state_init(&state);
      ok = ok
          && check(wlr_scene_output_build_state(copy->scene_output, &state, NULL), "scene builds")
          && plane_model_shown(fixture, &state, SIZE, SIZE, pixels[i])
          && plane_model_lose_alpha(fixture, copy->scene_output, &state)
          && check(wlr_output_commit_state(copy->output, &state), "output commits")
          && check(!wlr_scene_output_needs_frame(copy->scene_output), "a shown frame leaves nothing to draw")
          && check(
               !refused || !wlr_scene_output_planes_active(copy->scene_output), "a refused frame is composited next"
          );
      if (refused) {
        copy->scene_output->overlay_backoff = 0;
      }
      wlr_output_state_finish(&state);
    }
    layouts[copies[0].scene_output->plane_layout]++;
    int worst = 0, at = 0;
    for (int p = 0; p < SIZE * SIZE * 4 && ok; p++) {
      const int difference = p % 4 == 3 ? 0 : abs(pixels[0][p] - pixels[1][p]);
      if (difference > worst) {
        worst = difference;
        at = p / 4;
      }
    }
    if (ok && worst > 3) {
      fprintf(
          stderr, "  seed %u step %d op %u layout %d (%s): (%d,%d) differs by %d\n", start, step, op,
          copies[0].scene_output->plane_layout, copies[0].scene_output->overlay_refusal, at % SIZE, at / SIZE, worst
      );
      ok = check(false, "planes show what a composite shows");
    }
  }
  for (int i = 0; i < 2; i++) {
    if (copies[i].scene != NULL) {
      wlr_scene_node_destroy(&copies[i].scene->tree.node);
    }
    if (copies[i].output != NULL) {
      wlr_output_destroy(copies[i].output);
    }
  }
  for (int i = 0; i < 8; i++) {
    if (buffers[i] != NULL) {
      wlr_buffer_drop(buffers[i]);
    }
  }
  return ok;
}

// A playing window with something above it has a plane, also right after a capture had a frame drawn again. Once it is
// all the output shows, it scans out by itself and leaves no plane state that would wake the output later. `off` turns
// the output off instead, and the window's buffers go back at once. `cache_due`: a blur cache under the window, which no
// glass shows, is due from the moment the window is alone.
static bool planes_end(struct fixture* fixture, bool off, bool cache_due) {
  enum { SIZE = 64 };
  // Beside the controls the window's own buffer is on the plane above the picture, under them it is on the primary one.
  const int height = off ? SIZE - 8 : SIZE;
  struct wlr_output* output = wlr_headless_add_output(fixture->backend, SIZE, SIZE);
  if (!check(
          output != NULL && wlr_output_init_render(output, fixture->allocator, fixture->renderer),
          "output for the video"
      )) {
    return false;
  }
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, SIZE, SIZE, 60000);
  bool ok = check(wlr_output_commit_state(output, &enable), "output turns on");
  wlr_output_state_finish(&enable);
  static const float base[4] = {0.2f, 0.6f, 0.3f, 1}, light[4] = {0.8f, 0.8f, 0.8f, 1};
  struct wlr_buffer* frames[2] = {0};
  for (int i = 0; i < 2 && ok; i++) {
    frames[i] = create_output_buffer(fixture, DRM_FORMAT_XRGB8888, SIZE, height);
    struct wlr_render_pass* paint =
        frames[i] != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, frames[i], NULL) : NULL;
    ok = check(paint != NULL, "video frame paints");
    if (ok) {
      wlr_render_pass_add_rect(
          paint,
          &(struct wlr_render_rect_options){
              .box = {.width = SIZE, .height = height}, .color = {0.5f * i, 0.5f, 1.0f - 0.5f * i, 1}
          }
      );
      ok = check(wlr_render_pass_submit(paint), "video frame submits");
    }
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, output);
  wlr_scene_output_set_planes_for_test(scene_output, true);
  wlr_scene_output_set_overlay_planes_enabled(scene_output, true);
  wlr_scene_rect_create(&scene->tree, SIZE, SIZE, base);
  struct wlr_scene_optimized_blur* cache =
      cache_due ? wlr_scene_optimized_blur_create(&scene->tree, SIZE, SIZE) : NULL;
  struct wlr_scene_buffer* video = wlr_scene_buffer_create(&scene->tree, frames[0]);
  struct wlr_scene_rect* controls = wlr_scene_rect_create(&scene->tree, 12, 6, light);
  wlr_scene_node_set_position(&controls->node, 26, off ? height + 1 : 40);
  for (int i = 0; i < 8 && ok; i++) {
    if (i == 6) {
      ok = check(wlr_scene_output_planes_active(scene_output), "a playing window has a plane");
      if (off) {
        break;
      }
      wlr_scene_node_set_enabled(&controls->node, false);
      if (cache != NULL) {
        wlr_scene_optimized_blur_mark_dirty(cache);
      }
    }
    wlr_scene_buffer_set_buffer(video, frames[i % 2]);
    struct wlr_output_state state;
    if (i == 5) {
      wlr_output_state_init(&state);
      ok = ok && check(wlr_scene_output_build_state(scene_output, &state, NULL), "frame to draw again builds");
      wlr_output_state_finish(&state);
      wlr_scene_output_discard_frame(scene_output, false);
    }
    wlr_output_state_init(&state);
    ok = ok
        && check(wlr_scene_output_build_state(scene_output, &state, NULL), "video frame builds")
        && check(wlr_output_commit_state(output, &state), "video frame commits");
    wlr_output_state_finish(&state);
  }
  if (off) {
    wlr_scene_buffer_set_buffer(video, NULL);
    struct wlr_output_state disable;
    wlr_output_state_init(&disable);
    wlr_output_state_set_enabled(&disable, false);
    ok = ok
        && check(wlr_output_commit_state(output, &disable), "output turns off")
        && check(frames[0]->n_locks == 0 && frames[1]->n_locks == 0, "an output that is off keeps no window buffer");
    wlr_output_state_finish(&disable);
  } else {
    ok = ok
        && check(
             wlr_scene_output_direct_scanout_status(scene_output) == WLR_SCENE_DIRECT_SCANOUT_ACTIVE,
             "the only window scans out"
        )
        && check(!wlr_scene_output_planes_active(scene_output), "a scanned out frame leaves no plane state");
  }
  wlr_scene_node_destroy(&scene->tree.node);
  for (int i = 0; i < 2; i++) {
    if (frames[i] != NULL) {
      wlr_buffer_drop(frames[i]);
    }
  }
  wlr_output_destroy(output);
  return ok;
}

static bool plane_filter_accepts(const struct wlr_scene_buffer* buffer, void* data) { return buffer == data; }

// Only the window the filter accepts gets a plane. The other one is larger and keeps changing too, so it takes the
// plane as soon as no filter is set. `covers`: that window covers the output with alpha, over an opaque one.
static bool planes_filter(struct fixture* fixture, bool covers) {
  enum { SIZE = 64, SMALL = 28 };
  struct wlr_output* output = wlr_headless_add_output(fixture->backend, SIZE, SIZE);
  if (!check(
          output != NULL && wlr_output_init_render(output, fixture->allocator, fixture->renderer),
          "output for the filter"
      )) {
    return false;
  }
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, SIZE, SIZE, 60000);
  bool ok = check(wlr_output_commit_state(output, &enable), "output turns on");
  wlr_output_state_finish(&enable);
  // [0] and [1]: the small window, [2] and [3]: the large one, [4]: what lies under it.
  struct wlr_buffer* frames[5] = {0};
  for (int i = 0; i < 5 && ok; i++) {
    const int width = i < 2 ? SMALL : SIZE;
    const int height = i < 2 ? SMALL : covers || i == 4 ? SIZE : SIZE - SMALL - 2;
    const bool alpha = covers && (i == 2 || i == 3);
    frames[i] = create_output_buffer(fixture, alpha ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888, width, height);
    ok = check(
        frames[i] != NULL
            && paint_buffer(
                fixture, frames[i], (struct wlr_render_color){.r = 0.5f * (i % 2), .g = 0.4f, .a = alpha ? 0.5f : 1.0f}
            ),
        "window frame paints"
    );
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, output);
  wlr_scene_output_set_planes_for_test(scene_output, true);
  static const float base[4] = {0.2f, 0.6f, 0.3f, 1}, light[4] = {0.8f, 0.8f, 0.8f, 1};
  wlr_scene_rect_create(&scene->tree, SIZE, SIZE, base);
  if (covers) {
    wlr_scene_buffer_create(&scene->tree, frames[4]);
  }
  struct wlr_scene_buffer* large = wlr_scene_buffer_create(&scene->tree, frames[2]);
  struct wlr_scene_buffer* small = covers ? NULL : wlr_scene_buffer_create(&scene->tree, frames[0]);
  if (small != NULL) {
    wlr_scene_node_set_position(&small->node, 0, SIZE - SMALL);
  }
  // Something else on screen, or the one window would scan out by itself.
  struct wlr_scene_rect* bar = wlr_scene_rect_create(&scene->tree, 4, 4, light);
  wlr_scene_node_set_position(&bar->node, SIZE - 4, SIZE - 4);
  // The filter accepts nothing, then the small window (the large one where there is no other), then there is none.
  struct wlr_scene_buffer* const accepted[] = {NULL, small != NULL ? small : large, NULL};
  const struct wlr_scene_buffer* const shown[] = {NULL, small != NULL ? small : large, large};
  static const char* const what[] = {
      "a window the filter refuses has no plane",
      "the window the filter accepts has the plane",
      "without a filter the larger window has it",
  };
  for (int step = 0; step < 3 && ok; step++) {
    wlr_scene_output_set_plane_filter(scene_output, step < 2 ? plane_filter_accepts : NULL, accepted[step]);
    for (int i = 0; i < 6 && ok; i++) {
      wlr_scene_buffer_set_buffer(large, frames[2 + i % 2]);
      if (small != NULL) {
        wlr_scene_buffer_set_buffer(small, frames[i % 2]);
      }
      struct wlr_output_state state;
      wlr_output_state_init(&state);
      ok = check(wlr_scene_output_build_state(scene_output, &state, NULL), "filtered frame builds")
          && check(wlr_output_commit_state(output, &state), "filtered frame commits");
      wlr_output_state_finish(&state);
    }
    const void* on_plane = wlr_scene_output_planes_active(scene_output) ? scene_output->plane_nodes[0] : NULL;
    if (ok && !check(on_plane == (shown[step] != NULL ? &shown[step]->node : NULL), what[step])) {
      const char* refusal = wlr_scene_output_overlay_refusal(scene_output);
      fprintf(stderr, "  step %d covers %d: %s\n", step, covers, refusal != NULL ? refusal : "no refusal");
      ok = false;
    }
  }
  wlr_scene_node_destroy(&scene->tree.node);
  for (int i = 0; i < 5; i++) {
    if (frames[i] != NULL) {
      wlr_buffer_drop(frames[i]);
    }
  }
  wlr_output_destroy(output);
  return ok;
}

static bool test_planes_filter(struct fixture* fixture) {
  return planes_filter(fixture, false) & planes_filter(fixture, true);
}

static bool test_planes_model(struct fixture* fixture) {
  bool ok = planes_end(fixture, false, false) & planes_end(fixture, false, true) & planes_end(fixture, true, false);
  int layouts[3] = {0};
  for (uint32_t seed = 1; seed <= 24; seed++) {
    ok &= planes_model_seed(fixture, seed * 2654435761u, layouts);
  }
  fprintf(stderr, "  frames: %d composited, %d window under, %d window over\n", layouts[0], layouts[1], layouts[2]);
  ok &=
      check(layouts[WLR_SCENE_PLANE_UNDER] >= 100 && layouts[WLR_SCENE_PLANE_OVER] >= 100, "both layouts were in use");
  return ok;
}

// Hiding a source surface re-renders the cache only around the content its client declared.
static bool test_blur_source_content(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1};
  wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_buffer* icons = painted_buffer(fixture, (const float[4]){0});
  struct wlr_scene_buffer* layer = icons != NULL ? wlr_scene_buffer_create(source, icons) : NULL;
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_blur_set_should_only_blur_bottom_layer(glass, true);
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = check(layer != NULL, "the source layer exists");
  pixman_region32_t content;
  pixman_region32_init(&content);
  uint64_t cost[2] = {0};
  for (int pass = 0; ok && pass < 2; pass++) {
    wlr_scene_buffer_set_content_region(layer, &content);
    ok = blur_model_render(fixture, output, pixels) && blur_model_render(fixture, output, pixels);
    const uint64_t before = fx_output_optimized_blur_pixels_for_test(fixture->output);
    wlr_scene_node_set_enabled(&layer->node, false);
    ok = ok && blur_model_render(fixture, output, pixels);
    cost[pass] = fx_output_optimized_blur_pixels_for_test(fixture->output) - before;
    wlr_scene_node_set_enabled(&layer->node, true);
    pixman_region32_union_rect(&content, &content, 0, 0, 4, 4);
  }
  pixman_region32_fini(&content);
  ok = ok && check(cost[0] == 0, "hiding a surface without content renders no cache part");
  ok = ok && check(cost[1] > 0 && cost[1] < TEST_WIDTH * TEST_HEIGHT, "hiding a surface renders its content's part");
  if (icons != NULL) {
    wlr_buffer_drop(icons);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// The largest channel difference between the frame drawn from its damage alone and the same scene drawn whole, or -1.
static int partial_frame_error(
    struct fixture* fixture, struct wlr_scene_output* output, struct wlr_swapchain* swapchain
) {
  uint8_t partial[TEST_WIDTH * TEST_HEIGHT * 4], whole[TEST_WIDTH * TEST_HEIGHT * 4];
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
  bool ok = buffer != NULL && read_buffer(fixture, buffer, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, partial);
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  if (!ok || !blur_model_render(fixture, output, whole)) {
    return -1;
  }
  int error = 0;
  for (size_t i = 0; i < sizeof(whole); i++) {
    const int difference = abs((int)partial[i] - (int)whole[i]);
    error = difference > error ? difference : error;
  }
  return error;
}

static int stored_blur_count(const struct fx_offscreen_buffers* fbos) {
  int count = 0;
  for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
    count += fbos->strength_blurs[i].buffer != NULL;
  }
  return count;
}

static void trim_idle_frame_buffers(struct fixture* fixture) {
  fx_renderer_trim_frame_buffers(
      fx_get_renderer(fixture->renderer), get_current_time_msec() + 2 * FX_FRAME_BUFFER_IDLE_MS, FX_FRAME_BUFFER_IDLE_MS
  );
}

// An idle output gives up its stored blurs; the frame that next draws one renders it again, a partial frame included.
static bool test_blur_strength_trim(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1}, red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_rect* spot = wlr_scene_rect_create(source, 4, 4, red);
  wlr_scene_node_set_position(&spot->node, 6, 6);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_blur_set_should_only_blur_bottom_layer(glass, true);
  struct wlr_scene_rect* above = wlr_scene_rect_create(&scene->tree, 2, 2, blue);
  uint8_t before[TEST_WIDTH * TEST_HEIGHT * 4], after[TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = check(swapchain != NULL, "stored blur swapchain")
      && warm_up(output, swapchain)
      && blur_model_render(fixture, output, before);
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok = ok && check(fbos != NULL && stored_blur_count(fbos) > 0, "a held strength has a stored blur");
  if (ok) {
    trim_idle_frame_buffers(fixture);
    ok = check(stored_blur_count(fbos) == 0, "an idle output gives up its stored blurs")
        && check(fbos->optimized_no_blur_buffer != NULL, "the sharp backdrop stays");
  }
  fx_frame_stats_take();
  ok = ok && blur_model_render(fixture, output, after);
  ok = ok
      && check(fx_frame_stats_take().blur_px > 0, "the next frame blurs again")
      && check(stored_blur_count(fbos) > 0, "and stores it again")
      && check(memcmp(before, after, sizeof(before)) == 0, "with the same pixels");

  ok = ok && warm_up(output, swapchain);
  if (ok) {
    trim_idle_frame_buffers(fixture);
    wlr_scene_node_set_position(&above->node, 1, 0);
    const int error = partial_frame_error(fixture, output, swapchain);
    ok = check(error >= 0 && error <= 1, "a partial frame after the trim equals the scene drawn whole");
  }
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Damage above a live blur redraws only itself; damage below one grows by the blur's reach. Either way the partial frame
// equals the scene drawn whole.
static bool test_blur_backdrop_damage(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  // One pass of radius 1 reaches 6 px.
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1}, red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_rect* below = wlr_scene_rect_create(&scene->tree, 1, 1, red);
  wlr_scene_node_set_position(&below->node, 2, 2);
  struct wlr_scene_tree* panel = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(panel, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_scene_rect* above = wlr_scene_rect_create(panel, 2, 2, blue);
  wlr_scene_node_set_position(&above->node, 7, 7);
  bool ok = check(swapchain != NULL, "backdrop damage swapchain") && warm_up(output, swapchain);

  wlr_scene_node_set_position(&above->node, 8, 7);
  // The frame also draws, and puts back, the reach around what it changes.
  ok = ok && frame_damage_is(output, swapchain, 1, 1, 16, 15, "a move above a live blur changes only itself");
  ok = ok && warm_up(output, swapchain);
  wlr_scene_node_set_position(&below->node, 3, 2);
  ok = ok && frame_damage_is(output, swapchain, 0, 0, 16, 15, "a move below a live blur grows by its reach");
  ok = ok && warm_up(output, swapchain);
  wlr_scene_update_batch_begin(scene);
  wlr_scene_node_set_position(&above->node, 7, 7);
  wlr_scene_update_batch_end(scene);
  ok = ok && frame_damage_is(output, swapchain, 1, 1, 16, 15, "a move above it in a batch changes only itself");

  uint32_t seed = 20261223;
  struct wlr_scene_rect* rects[2] = {below, above};
  for (int step = 0; ok && step < 200; step++) {
    struct wlr_scene_rect* rect = rects[blur_model_next(&seed) % 2];
    const uint32_t op = blur_model_next(&seed) % 6;
    const int x = (int)(blur_model_next(&seed) % TEST_WIDTH), y = (int)(blur_model_next(&seed) % TEST_HEIGHT);
    if (op <= 1) {
      wlr_scene_node_set_position(&rect->node, x, y);
    } else if (op == 2) {
      const float colour[4] = {x / 16.0f, y / 16.0f, 0.5f, 1};
      wlr_scene_rect_set_color(rect, colour);
    } else if (op == 3) {
      wlr_scene_node_set_enabled(&rect->node, !rect->node.enabled);
    } else if (op == 4) {
      // Over the blur and under it by turns.
      wlr_scene_node_reparent(&above->node, above->node.parent == panel ? &scene->tree : panel);
      wlr_scene_node_place_below(&above->node, above->node.parent == panel ? &blur->node : &panel->node);
    } else if (above->node.parent == panel) {
      wlr_scene_node_place_above(&above->node, &blur->node);
    }
    const int error = partial_frame_error(fixture, output, swapchain);
    if (error < 0 || error > 1) {
      fprintf(stderr, "  step %d op %u: error %d\n", step, op, error);
      ok = check(false, "a frame drawn from its damage equals the scene drawn whole");
    }
  }
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Two glass nodes at one strength over a still backdrop share one stored blur. A small backdrop change far from one
// node, then a move of that node, blurs only what the change touched.
static bool test_blur_strength_partial(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
  struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
  const float base[4] = {0.2f, 0.6f, 0.3f, 1}, red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, base);
  struct wlr_scene_rect* spot = wlr_scene_rect_create(source, 1, 1, base);
  struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_optimized_blur_add_source(cache, &source->node);
  struct wlr_scene_blur* near = wlr_scene_blur_create(&scene->tree, 3, 3);
  struct wlr_scene_blur* far = wlr_scene_blur_create(&scene->tree, 3, 3);
  wlr_scene_node_set_position(&far->node, 12, 12);
  struct wlr_scene_blur* nodes[2] = {near, far};
  for (int i = 0; i < 2; i++) {
    wlr_scene_blur_set_should_only_blur_bottom_layer(nodes[i], true);
  }
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = true;
  // Settle, then a move at the held strength over the still backdrop blurs a margin around the node, here all of it.
  for (int f = 0; ok && f < 4; f++) {
    ok = blur_model_render(fixture, output, pixels);
  }
  wlr_scene_node_set_position(&far->node, 13, 12);
  fx_frame_stats_take();
  ok = ok && blur_model_render(fixture, output, pixels);
  ok &= check(fx_frame_stats_take().blur_px > 0, "a move at a held strength blurs what the slot lacks");
  wlr_scene_node_set_position(&far->node, 12, 12);
  ok = ok && blur_model_render(fixture, output, pixels);
  ok &= check(fx_frame_stats_take().blur_px == 0, "then a move over the still backdrop blurs nothing");
  for (int f = 0; ok && f < 3; f++) {
    ok = blur_model_render(fixture, output, pixels);
  }
  wlr_scene_rect_set_color(spot, red);
  for (int f = 0; ok && f < 3; f++) {
    ok = blur_model_render(fixture, output, pixels);
  }
  wlr_scene_node_set_position(&far->node, 12, 13);
  fx_frame_stats_take();
  ok = ok && blur_model_render(fixture, output, pixels);
  const uint64_t moved = fx_frame_stats_take().blur_px;
  if (ok && moved >= TEST_WIDTH * TEST_HEIGHT) {
    fprintf(stderr, "  the move after a corner rebuild blurred %llu px\n", (unsigned long long)moved);
  }
  ok &= check(moved < TEST_WIDTH * TEST_HEIGHT, "a move after a small rebuild blurs only the rebuilt reach");

  // A strength that one frame uses is a step of a fade and gets no buffer; strengths that stay get one each.
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok = ok && check(fbos != NULL, "strength slots available");
  fx_renderer_clear_output_effect_buffers(fixture->output);
  wlr_scene_set_blur_data(scene, 2, 2, 0, 1, 1, 1);
  for (int step = 0; ok && step < 6; step++) {
    wlr_scene_blur_set_strength(near, step < 4 ? 0.5f + 0.1f * step : 0.8f);
    wlr_scene_blur_set_strength(far, step < 4 ? 0.55f + 0.1f * step : 0.6f);
    wlr_scene_optimized_blur_mark_dirty(cache);
    ok = blur_model_render(fixture, output, pixels);
    int allocated = 0;
    for (size_t i = 0; i < sizeof(fbos->strength_blurs) / sizeof(fbos->strength_blurs[0]); i++) {
      allocated += fbos->strength_blurs[i].buffer != NULL;
    }
    ok &= check(step == 4 || allocated == (step < 4 ? 0 : 2), "only settled strengths get a stored blur");
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A rounded, tinted, translucent buffer over a backdrop: the plain interior and effects corners give every pixel the
// whole effects draw gives.
static bool corner_split_case(struct fixture* fixture, bool whole, uint8_t out[TEST_WIDTH * TEST_HEIGHT][4]) {
  static const float colour[4] = {0.8f, 0.4f, 0.2f, 1.0f}, tint[4] = {0.0f, 0.0f, 0.0f, 0.27f}, blue[4] = {0, 0, 1, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_buffer* buffer = painted_buffer(fixture, colour);
  bool ok = check(buffer != NULL, "buffer paints");
  if (ok) {
    struct wlr_scene_buffer* rounded = wlr_scene_buffer_create(&scene->tree, buffer);
    // Larger than the output, so the radius is large and the plain part still exists; the top-left corner shows.
    wlr_scene_buffer_set_dest_size(rounded, 30, 30);
    wlr_scene_buffer_set_corner_radii(rounded, corner_radii_all(8));
    wlr_scene_buffer_set_tint(rounded, tint);
    wlr_scene_buffer_set_opacity(rounded, 0.8f);
    fx_renderer_whole_corner_textures_for_test(fixture->renderer, whole);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
    fx_renderer_whole_corner_textures_for_test(fixture->renderer, false);
    ok &= check(rendered != NULL, "scene renders");
    for (int i = 0; ok && rendered != NULL && i < TEST_WIDTH * TEST_HEIGHT; i++) {
      ok &= fixture_read_pixel(fixture, rendered, i % TEST_WIDTH, i / TEST_WIDTH, out[i]);
    }
    if (rendered != NULL) {
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_buffer_drop(buffer);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_corner_split(struct fixture* fixture) {
  static uint8_t whole[TEST_WIDTH * TEST_HEIGHT][4], split[TEST_WIDTH * TEST_HEIGHT][4];
  bool ok = corner_split_case(fixture, true, whole) && corner_split_case(fixture, false, split);
  ok &= check(!ok || whole[0][0] != whole[TEST_WIDTH * TEST_HEIGHT / 2][0], "the corner shows the backdrop");
  for (int i = 0; ok && i < TEST_WIDTH * TEST_HEIGHT; i++) {
    if (memcmp(whole[i], split[i], 4) != 0) {
      fprintf(
          stderr, "  pixel %d,%d: whole %u %u %u %u, split %u %u %u %u\n", i % TEST_WIDTH, i / TEST_WIDTH, whole[i][0],
          whole[i][1], whole[i][2], whole[i][3], split[i][0], split[i][1], split[i][2], split[i][3]
      );
      ok = false;
    }
  }
  return ok;
}

#define GLASS_SIZE 48

// Liquid glass with lens, rim and tint over a gradient; `shaped` gives the glass its own box inside the quad.
static bool glass_split_case(
    struct fixture* fixture, bool whole, bool shaped, float liquid, float corner,
    uint8_t out[GLASS_SIZE * GLASS_SIZE][4]
) {
  static uint8_t backdrop[GLASS_SIZE * GLASS_SIZE * 4], sharp[GLASS_SIZE * GLASS_SIZE * 4];
  for (int y = 0; y < GLASS_SIZE; y++) {
    for (int x = 0; x < GLASS_SIZE; x++) {
      uint8_t* b = &backdrop[(y * GLASS_SIZE + x) * 4];
      uint8_t* l = &sharp[(y * GLASS_SIZE + x) * 4];
      b[0] = (uint8_t)(x * 5), b[1] = (uint8_t)(y * 5), b[2] = (uint8_t)((x * y) & 0xff), b[3] = 255;
      l[0] = (uint8_t)(255 - y * 5), l[1] = (uint8_t)((x * 7) & 0xff), l[2] = (uint8_t)(x * 3), l[3] = 255;
    }
  }
  const uint32_t stride = GLASS_SIZE * 4;
  struct wlr_texture* source =
      wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, stride, GLASS_SIZE, GLASS_SIZE, backdrop);
  struct wlr_texture* lens =
      wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, stride, GLASS_SIZE, GLASS_SIZE, sharp);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, GLASS_SIZE, GLASS_SIZE);
  struct wlr_render_pass* pass = source != NULL && lens != NULL && target != NULL
      ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL)
      : NULL;
  bool ok = check(pass != NULL, "glass textures, target and pass");
  if (ok) {
    const struct wlr_box box = {.width = GLASS_SIZE, .height = GLASS_SIZE};
    struct fx_render_texture_options options = {
        .base =
            {
                .texture = source,
                .src_box = {.width = GLASS_SIZE, .height = GLASS_SIZE},
                .dst_box = box,
                .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
            },
        .clip_box = &box,
        .corners = {.top_left = corner, .top_right = corner, .bottom_left = corner, .bottom_right = corner},
        .liquid = liquid,
        .rim = 0.3f,
        .lens = 0.6f,
        .tint_mix = {0.1f, 0.2f, 0.3f, 0.25f},
        .lens_texture = lens,
        .liquid_box = shaped ? (struct wlr_box){.x = 4, .y = 3, .width = 40, .height = 42} : (struct wlr_box){0},
        .liquid_radius = 5,
        .liquid_scale = 0.25f,
    };
    fx_renderer_whole_corner_textures_for_test(fixture->renderer, whole);
    fx_render_pass_add_texture(fx_get_render_pass(pass), &options);
    fx_renderer_whole_corner_textures_for_test(fixture->renderer, false);
    ok &= check(wlr_render_pass_submit(pass), "submit");
    ok &= check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, stride, out), "read the glass");
  }
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  if (lens != NULL) {
    wlr_texture_destroy(lens);
  }
  if (source != NULL) {
    wlr_texture_destroy(source);
  }
  return ok;
}

static bool test_glass_split(struct fixture* fixture) {
  static uint8_t whole[GLASS_SIZE * GLASS_SIZE][4], split[GLASS_SIZE * GLASS_SIZE][4], flat[GLASS_SIZE * GLASS_SIZE][4];
  bool ok = true;
  for (int shaped = 0; ok && shaped <= 1; shaped++) {
    ok &= glass_split_case(fixture, true, shaped, 0.55f, 6, whole)
        && glass_split_case(fixture, false, shaped, 0.55f, 6, split)
        && glass_split_case(fixture, true, shaped, 0.0f, 6, flat);
    ok &= check(!ok || memcmp(whole, flat, sizeof(whole)) != 0, "the liquid band bends the backdrop");
    for (int i = 0; ok && i < GLASS_SIZE * GLASS_SIZE; i++) {
      if (memcmp(whole[i], split[i], 4) != 0) {
        fprintf(
            stderr, "  shaped %d pixel %d,%d: whole %u %u %u %u, split %u %u %u %u\n", shaped, i % GLASS_SIZE,
            i / GLASS_SIZE, whole[i][0], whole[i][1], whole[i][2], whole[i][3], split[i][0], split[i][1], split[i][2],
            split[i][3]
        );
        ok = false;
      }
    }
  }
  return ok;
}

// A translucent window over glass on a plain backdrop, in one draw or two. `transform` turns the window's texture.
static bool glass_content_case(
    struct fixture* fixture, bool joined, uint32_t format, enum wl_output_transform transform, float corner,
    float alpha, uint8_t out[GLASS_SIZE * GLASS_SIZE][4]
) {
  enum { WINDOW = 64 };
  static uint8_t blurred[GLASS_SIZE * GLASS_SIZE * 4], painted[WINDOW * WINDOW * 4];
  for (int i = 0; i < GLASS_SIZE * GLASS_SIZE; i++) {
    const int x = i % GLASS_SIZE, y = i / GLASS_SIZE;
    const uint8_t texel[4] = {(uint8_t)(x * 5), (uint8_t)(y * 5), (uint8_t)(255 - x * 2 - y * 2), 255};
    memcpy(&blurred[i * 4], texel, 4);
  }
  for (int i = 0; i < WINDOW * WINDOW; i++) {
    const int x = i % WINDOW, y = i / WINDOW, a = 60 + (x * 3) % 196;
    const uint8_t texel[4] = {
        (uint8_t)(a * x / WINDOW), (uint8_t)(a * y / WINDOW), (uint8_t)(a * ((x ^ y) & 1)), (uint8_t)a
    };
    memcpy(&painted[i * 4], texel, 4);
  }
  struct wlr_texture* blur =
      wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_XBGR8888, GLASS_SIZE * 4, GLASS_SIZE, GLASS_SIZE, blurred);
  struct wlr_texture* window = wlr_texture_from_pixels(fixture->renderer, format, WINDOW * 4, WINDOW, WINDOW, painted);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, GLASS_SIZE, GLASS_SIZE);
  struct wlr_render_pass* pass = blur != NULL && window != NULL && target != NULL
      ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL)
      : NULL;
  bool ok = check(pass != NULL, "textures, target and pass");
  if (ok) {
    const struct wlr_box whole = {.width = GLASS_SIZE, .height = GLASS_SIZE};
    const struct wlr_box box = {.x = 5, .y = 3, .width = 36, .height = 40};
    int across = box.width, down = box.height;
    wlr_output_transform_coords(transform, &across, &down);
    wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){.box = whole, .color = {0.2f, 0.5f, 0.1f, 1.0f}});
    pixman_region32_t clip;
    pixman_region32_init_rect(&clip, box.x, box.y, box.width, box.height);
    const float opaque = 1.0f;
    const struct fx_corner_fradii corners = {corner, corner, corner, corner};
    struct fx_render_texture_options content = {
        .base =
            {
                .texture = window,
                .src_box = {.x = 9, .y = 6, .width = across, .height = down},
                .dst_box = box,
                .transform = transform,
                .clip = &clip,
                .alpha = joined ? &opaque : &alpha,
                .filter_mode = WLR_SCALE_FILTER_BILINEAR,
            },
        .clip_box = &box,
        .corners = corners,
    };
    const struct fx_render_texture_options glass = {
        .base =
            {
                .texture = blur,
                .src_box = {.width = GLASS_SIZE, .height = GLASS_SIZE},
                .dst_box = whole,
                .clip = &clip,
                .alpha = &alpha,
                .filter_mode = WLR_SCALE_FILTER_BILINEAR,
            },
        .clip_box = &box,
        .corners = corners,
        .liquid = 0.55f,
        .rim = 1.0f,
        .liquid_scale = 0.25f,
        .bend_inside = true,
        .content = joined ? &content : NULL,
    };
    fx_render_pass_add_texture(fx_get_render_pass(pass), &glass);
    if (!joined) {
      fx_render_pass_add_texture(fx_get_render_pass(pass), &content);
    }
    pixman_region32_fini(&clip);
    ok &= check(wlr_render_pass_submit(pass), "submit");
    ok &= check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, GLASS_SIZE * 4, out), "read the window");
  }
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  if (window != NULL) {
    wlr_texture_destroy(window);
  }
  if (blur != NULL) {
    wlr_texture_destroy(blur);
  }
  return ok;
}

// One draw of glass and window gives the pixels of two, and its alpha fades them as one picture.
static bool test_glass_with_content(struct fixture* fixture) {
  static uint8_t two[GLASS_SIZE * GLASS_SIZE][4], one[GLASS_SIZE * GLASS_SIZE][4], faded[GLASS_SIZE * GLASS_SIZE][4];
  static uint8_t clear[GLASS_SIZE * GLASS_SIZE][4];
  bool ok = glass_content_case(fixture, true, DRM_FORMAT_ABGR8888, WL_OUTPUT_TRANSFORM_NORMAL, 0.0f, 0.0f, clear);
  for (int transform = WL_OUTPUT_TRANSFORM_NORMAL; ok && transform <= WL_OUTPUT_TRANSFORM_FLIPPED_270; transform++) {
    for (int kind = 0; ok && kind < 4; kind++) {
      const float corner = kind % 2 == 1 ? 9.0f : 0.0f;
      const uint32_t format = kind < 2 ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
      ok &= glass_content_case(fixture, false, format, transform, corner, 1.0f, two)
          && glass_content_case(fixture, true, format, transform, corner, 1.0f, one)
          && glass_content_case(fixture, true, format, transform, corner, 0.4f, faded);
      for (int i = 0; ok && i < GLASS_SIZE * GLASS_SIZE; i++) {
        for (int c = 0; ok && c < 3; c++) {
          const float mixed = (float)clear[i][c] + 0.4f * ((float)one[i][c] - (float)clear[i][c]);
          if (abs(one[i][c] - two[i][c]) > 2 || fabsf((float)faded[i][c] - mixed) > 2.0f) {
            fprintf(
                stderr, "  transform %d kind %d pixel %d,%d channel %d: two draws %u, one %u, at 40%% %u for %.1f\n",
                transform, kind, i % GLASS_SIZE, i / GLASS_SIZE, c, two[i][c], one[i][c], faded[i][c], mixed
            );
            ok = false;
          }
        }
      }
    }
  }
  return ok;
}

// What wl_surface makes of a client's buffer; wlroots declares it in a private header.
struct wlr_client_buffer* wlr_client_buffer_create(struct wlr_buffer* buffer, struct wlr_renderer* renderer);

// Where wlr_scene_buffer_joins_glass says yes, a window and its glass at 40 % lie 40 % of the way from hidden to shown.
static bool test_glass_joins_window(struct fixture* fixture) {
  static const char* const kinds[] = {"plain", "named sRGB", "sRGB curve", "own primaries", "brighter", "crop", "tint"};
  static const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1}, colour[4] = {0.3f, 0.1f, 0.25f, 0.5f};
  static const float tint[4] = {0.1f, 0.0f, 0.0f, 0.2f}, steps[3] = {0.0f, 1.0f, 0.4f};
  bool ok = true;
  for (size_t kind = 0; ok && kind < sizeof(kinds) / sizeof(kinds[0]); kind++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_set_blur_data(scene, 2, 2, 0, 1, 1, 1);
    struct wlr_scene_tree* source = wlr_scene_tree_create(&scene->tree);
    wlr_scene_rect_create(source, TEST_WIDTH, TEST_HEIGHT, red);
    for (int x = 0; x < TEST_WIDTH; x += 4) {
      wlr_scene_node_set_position(&wlr_scene_rect_create(source, 2, TEST_HEIGHT, blue)->node, x, 0);
    }
    struct wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    wlr_scene_optimized_blur_add_source(cache, &source->node);
    struct wlr_scene_blur* glass = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    wlr_scene_blur_set_should_only_blur_bottom_layer(glass, true);
    struct wlr_buffer* buffer = painted_buffer(fixture, colour);
    ok &= check(buffer != NULL, "the window paints");
    struct wlr_scene_buffer* window = wlr_scene_buffer_create(&scene->tree, buffer);
    if (kind == 1) {
      wlr_scene_buffer_set_primaries(window, WLR_COLOR_NAMED_PRIMARIES_SRGB);
    } else if (kind == 2) {
      wlr_scene_buffer_set_transfer_function(window, WLR_COLOR_TRANSFER_FUNCTION_SRGB);
    } else if (kind == 3) {
      struct wlr_color_primaries wide;
      wlr_color_primaries_from_named(&wide, WLR_COLOR_NAMED_PRIMARIES_BT2020);
      wlr_scene_buffer_set_custom_primaries(window, &wide);
    } else if (kind == 4) {
      wlr_scene_buffer_set_luminance_multiplier(window, 1.4f);
    } else if (kind == 5) {
      wlr_scene_buffer_set_source_box(window, &(struct wlr_fbox){.x = 2, .y = 2, .width = 12, .height = 12});
      wlr_scene_buffer_set_dest_size(window, TEST_WIDTH, TEST_HEIGHT);
    } else if (kind == 6) {
      wlr_scene_buffer_set_tint(window, tint);
    }
    const bool joins = wlr_scene_buffer_joins_glass(window, output);
    ok &= check(joins == (kind < 2), "only a window of plain sRGB texels joins its glass");
    uint8_t shown[3][TEST_WIDTH * TEST_HEIGHT * 4];
    for (int step = 0; ok && step < 3; step++) {
      wlr_scene_node_set_enabled(&glass->node, steps[step] > 0.0f);
      wlr_scene_node_set_enabled(&window->node, steps[step] > 0.0f);
      wlr_scene_blur_set_alpha(glass, steps[step]);
      wlr_scene_buffer_set_opacity(window, steps[step]);
      ok = blur_model_render(fixture, output, shown[step]);
    }
    for (int i = 0; ok && joins && i < TEST_WIDTH * TEST_HEIGHT * 4; i++) {
      const float mixed = (float)shown[0][i] + 0.4f * ((float)shown[1][i] - (float)shown[0][i]);
      if (fabsf((float)shown[2][i] - mixed) > 2.0f) {
        fprintf(
            stderr, "  %s, pixel %d,%d channel %d: %u at 40%% for %.1f\n", kinds[kind], i / 4 % TEST_WIDTH,
            i / 4 / TEST_WIDTH, i % 4, shown[2][i], mixed
        );
        ok = false;
      }
    }
    wlr_buffer_drop(buffer);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  // A video buffer of a client can only be sampled as an external texture, which the draw of both cannot take.
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_buffer* buffer = painted_buffer(fixture, colour);
  struct wlr_client_buffer* client = buffer != NULL ? wlr_client_buffer_create(buffer, fixture->renderer) : NULL;
  ok = ok && check(client != NULL, "the client's window paints");
  if (ok) {
    struct wlr_scene_buffer* window = wlr_scene_buffer_create(&scene->tree, &client->base);
    ok &= check(wlr_scene_buffer_joins_glass(window, output), "a client's window joins its glass");
    struct fx_texture* texture = fx_get_texture(client->texture);
    texture->target = GL_TEXTURE_EXTERNAL_OES;
    ok &= check(!wlr_scene_buffer_joins_glass(window, output), "a client's external texture stays apart");
    texture->target = GL_TEXTURE_2D;
  }
  wlr_scene_node_destroy(&scene->tree.node);
  if (client != NULL) {
    wlr_buffer_unlock(&client->base);
  }
  if (buffer != NULL) {
    wlr_buffer_drop(buffer);
  }
  return ok;
}

// A fading popup's exact blur keeps its rounded corners at whole-pixel and sub-pixel sizes, on both blur paths.
static bool test_popup_blur_exact_corners(struct fixture* fixture) {
  static const float black[4] = {0, 0, 0, 1};
  static const struct wlr_fbox cards[] = {
      {.width = 14, .height = 14},
      {.x = 0.45, .y = 0.15, .width = 13.50, .height = 13.75},
  };
  static const int corners[4][2] = {{1, 1}, {14, 1}, {1, 14}, {14, 14}};
  bool ok = true;
  for (int split = 0; ok && split <= 1; split++) {
    for (int glass = 0; ok && glass <= 1; glass++) {
      for (size_t i = 0; ok && i < sizeof(cards) / sizeof(cards[0]); i++) {
        struct wlr_scene* scene = wlr_scene_create();
        struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
        wlr_scene_set_blur_data(scene, 1, 1, 0, 1.5f, 1, 1);
        wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
        struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, 14, 14);
        wlr_scene_node_set_position(&blur->node, 1, 1);
        wlr_scene_blur_set_alpha(blur, 0.6f);
        wlr_scene_blur_set_rim(blur, glass ? 0.3f : 0.0f);
        wlr_scene_blur_set_liquid_shape_exact(blur, &cards[i], 6.0f, 0.0f);
        fx_renderer_split_blur_composite_for_test(fixture->renderer, split != 0);
        struct wlr_output_state state;
        struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
        fx_renderer_split_blur_composite_for_test(fixture->renderer, false);
        ok &= check(rendered != NULL, "exact popup blur renders");
        if (rendered != NULL) {
          uint8_t pixels[TEST_WIDTH * TEST_HEIGHT][4];
          ok &= check(read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels), "pixel readback");
          if (ok) {
            ok &= check(pixels[8 * TEST_WIDTH + 8][0] > 20, "the blur paints the centre");
            for (size_t c = 0; c < 4; c++) {
              const int index = corners[c][1] * TEST_WIDTH + corners[c][0];
              ok &= check(pixels[index][0] <= 1, "the backdrop remains unmodified outside the rounded outline");
            }
          }
          wlr_buffer_unlock(rendered);
        }
        if (!ok) {
          fprintf(stderr, "  exact popup: split %d, glass %d, geometry %zu\n", split, glass, i);
        }
        wlr_output_state_finish(&state);
        wlr_scene_node_destroy(&scene->tree.node);
      }
    }
  }
  return ok;
}

// A settling shape on whole pixels and the same shape a float-noise hair off them draw one outline: neither the quad's
// own (rounder) corners nor a pixel more of bounds may take over.
static bool test_glass_exact_whole_pixels(struct fixture* fixture) {
  static const float black[4] = {0, 0, 0, 1};
  static const struct wlr_fbox cards[] = {
      {.width = 14, .height = 14},
      {.x = -0.0004, .y = 0.0003, .width = 14.0007, .height = 13.9995},
  };
  bool ok = true;
  for (int split = 0; ok && split <= 1; split++) {
    for (int glass = 0; ok && glass <= 1; glass++) {
      uint8_t pixels[2][TEST_WIDTH * TEST_HEIGHT][4];
      for (size_t i = 0; ok && i < 2; i++) {
        struct wlr_scene* scene = wlr_scene_create();
        struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
        wlr_scene_set_blur_data(scene, 1, 1, 0, 1.5f, 1, 1);
        wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
        const struct wlr_box bounds = wlr_scene_exact_shape_bounds(&cards[i], 0.0);
        struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, bounds.width, bounds.height);
        wlr_scene_node_set_position(&blur->node, 1 + bounds.x, 1 + bounds.y);
        wlr_scene_blur_set_corner_radii(blur, corner_radii_all(8));
        wlr_scene_blur_set_alpha(blur, 0.6f);
        wlr_scene_blur_set_rim(blur, glass ? 0.3f : 0.0f);
        const struct wlr_fbox local = {
            cards[i].x - bounds.x, cards[i].y - bounds.y, cards[i].width, cards[i].height};
        wlr_scene_blur_set_liquid_shape_exact(blur, &local, 6.0f, 0.0f);
        fx_renderer_split_blur_composite_for_test(fixture->renderer, split != 0);
        struct wlr_output_state state;
        struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
        fx_renderer_split_blur_composite_for_test(fixture->renderer, false);
        ok &= check(rendered != NULL, "exact glass renders");
        if (rendered != NULL) {
          ok &= check(read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels[i]), "pixel readback");
          wlr_buffer_unlock(rendered);
        }
        wlr_output_state_finish(&state);
        wlr_scene_node_destroy(&scene->tree.node);
      }
      int worst = 0;
      for (size_t p = 0; ok && p < (size_t)(TEST_WIDTH * TEST_HEIGHT); p++) {
        for (int ch = 0; ch < 3; ch++) {
          const int diff = abs((int)pixels[0][p][ch] - (int)pixels[1][p][ch]);
          worst = diff > worst ? diff : worst;
        }
      }
      ok &= check(worst <= 2, "a shape on whole pixels draws the outline of the same shape a hair off them");
      if (!ok) {
        fprintf(stderr, "  exact whole pixels: split %d, glass %d, worst channel difference %d\n", split, glass, worst);
      }
    }
  }
  return ok;
}

// At scale 1.5 a 7 x 5 node at (1, 1) has edges on half pixels (1.5, 10.5 and 12, 9): a liquid shape that fills it
// is its quad, so it draws its own outline whether the node also carries quad corners or not.
static bool test_glass_exact_fills_half_pixel_node(struct fixture* fixture) {
  static const float black[4] = {0, 0, 0, 1};
  uint8_t pixels[2][TEST_WIDTH * TEST_HEIGHT][4];
  bool ok = true;
  for (int corners = 0; ok && corners <= 1; corners++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_set_blur_data(scene, 1, 1, 0, 1.5f, 1, 1);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, 7, 5);
    wlr_scene_node_set_position(&blur->node, 1, 1);
    wlr_scene_blur_set_corner_radii(blur, corner_radii_all(corners ? 4 : 0));
    wlr_scene_blur_set_alpha(blur, 0.6f);
    wlr_scene_blur_set_rim(blur, 0.3f);
    const struct wlr_fbox shape = {.width = 7, .height = 5};
    wlr_scene_blur_set_liquid_shape_exact(blur, &shape, 2.0f, 0.0f);
    struct wlr_buffer* rendered = render_transformed(fixture, output, 1.5f, WL_OUTPUT_TRANSFORM_NORMAL);
    ok &= check(rendered != NULL, "half-pixel glass renders");
    if (rendered != NULL) {
      ok &= check(read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels[corners]), "pixel readback");
      wlr_buffer_unlock(rendered);
    }
    wlr_scene_node_destroy(&scene->tree.node);
  }
  int worst = 0;
  for (size_t p = 0; ok && p < (size_t)(TEST_WIDTH * TEST_HEIGHT); p++) {
    for (int ch = 0; ch < 3; ch++) {
      const int diff = abs((int)pixels[0][p][ch] - (int)pixels[1][p][ch]);
      worst = diff > worst ? diff : worst;
    }
  }
  ok &= check(worst <= 2, "a shape that fills a half-pixel node draws its own outline, not the quad's corners");
  if (!ok) {
    fprintf(stderr, "  half-pixel node: worst channel difference %d\n", worst);
  }
  return ok;
}

// The pointer glint on a glass rim scales with the light's strength, so a cursor that hides can fade it out: at half
// strength the rim near the pointer lies strictly between no glint and the full one.
static bool test_glass_pointer_light_strength(struct fixture* fixture) {
  static const float black[4] = {0, 0, 0, 1};
  static const float strengths[3] = {0.0f, 0.5f, 1.0f};
  long sums[3] = {0};
  bool ok = true;
  for (int i = 0; ok && i < 3; i++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_set_blur_data(scene, 1, 1, 0, 1.5f, 1, 1);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, 12, 12);
    wlr_scene_node_set_position(&blur->node, 2, 2);
    wlr_scene_blur_set_alpha(blur, 0.6f);
    wlr_scene_blur_set_rim(blur, 0.3f);
    const struct wlr_fbox shape = {.width = 12, .height = 12};
    wlr_scene_blur_set_liquid_shape_exact(blur, &shape, 3.0f, 0.0f);
    wlr_scene_output_set_glass_light(output, 8.0, 2.0, 8.0f, strengths[i]);
    struct wlr_buffer* rendered = render_transformed(fixture, output, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL);
    ok &= check(rendered != NULL, "lit glass renders");
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT][4];
    if (rendered != NULL) {
      ok &= check(read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels), "pixel readback");
      wlr_buffer_unlock(rendered);
      for (int y = 0; y < 5; y++) {
        for (int x = 4; x < 12; x++) {
          const uint8_t* p = pixels[y * TEST_WIDTH + x];
          sums[i] += p[0] + p[1] + p[2];
        }
      }
    }
    wlr_scene_node_destroy(&scene->tree.node);
  }
  ok &= check(sums[0] < sums[1] && sums[1] < sums[2], "half strength dims the pointer glint between off and full");
  if (!ok) {
    fprintf(stderr, "  rim near the pointer: off %ld, half %ld, full %ld\n", sums[0], sums[1], sums[2]);
  }
  return ok;
}

// A 40 x 20 glass shape rotated 45 degrees clockwise about the centre of a 48 x 48 quad: its outline, not the quad or
// the unrotated box, is the coverage.
static bool test_glass_rotated(struct fixture* fixture) {
  static uint8_t pixels[GLASS_SIZE * GLASS_SIZE][4], out[GLASS_SIZE * GLASS_SIZE][4];
  for (int i = 0; i < GLASS_SIZE * GLASS_SIZE; i++) {
    pixels[i][0] = 200, pixels[i][1] = 120, pixels[i][2] = 40, pixels[i][3] = 255;
  }
  const uint32_t stride = GLASS_SIZE * 4;
  struct wlr_texture* source =
      wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, stride, GLASS_SIZE, GLASS_SIZE, pixels);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, GLASS_SIZE, GLASS_SIZE);
  struct wlr_render_pass* pass =
      source != NULL && target != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL) : NULL;
  bool ok = check(pass != NULL, "rotated glass texture, target and pass");
  if (ok) {
    const struct wlr_box box = {.width = GLASS_SIZE, .height = GLASS_SIZE};
    struct fx_render_texture_options options = {
        .base =
            {
                .texture = source,
                .src_box = {.width = GLASS_SIZE, .height = GLASS_SIZE},
                .dst_box = box,
                .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
            },
        .clip_box = &box,
        .rim = 0.3f,
        .liquid_box = box,
        .liquid_frac = {4.0f, 14.0f, -8.0f, -28.0f},
        .liquid_radius = 4,
        .liquid_rotation = 0.785398163f,
        .liquid_scale = 1.0f,
    };
    fx_render_pass_add_texture(fx_get_render_pass(pass), &options);
    ok &= check(wlr_render_pass_submit(pass), "submit");
    ok &= check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, stride, out), "read the rotated glass");
  }
  if (ok) {
    const uint8_t centre = out[24 * GLASS_SIZE + 24][3];
    // On the long axis, 16 px down-right of the centre: inside only when the shape turns clockwise.
    const uint8_t along = out[35 * GLASS_SIZE + 35][3];
    // On the long axis of the unrotated box, 18 px right of the centre: outside the rotated shape.
    const uint8_t unrotated = out[24 * GLASS_SIZE + 42][3];
    const uint8_t corner = out[1 * GLASS_SIZE + 1][3];
    // Inside the plain interior of the bounds (a glass split draws it with no mask), outside the shape.
    const uint8_t interior = out[34 * GLASS_SIZE + 14][3];
    ok &= check(centre == 255 && along == 255, "the rotated shape covers its long axis");
    ok &= check(
        unrotated == 0 && corner == 0 && interior == 0, "the bounds and the unrotated box outside the shape stay clear"
    );
    if (!ok) {
      fprintf(
          stderr, "  alpha centre %u along %u unrotated %u corner %u interior %u\n", centre, along, unrotated, corner,
          interior
      );
    }
  }
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  if (source != NULL) {
    wlr_texture_destroy(source);
  }
  return ok;
}

// Glass whose two bottom corners flare (a full-length top bar's inner corners): along the bottom edge the body fills
// the box's height; across it, the body ends a flare above the box bottom and each flare hugs a side below it.
static bool flare_case(
    struct fixture* fixture, struct fx_corner_fradii corners, bool across, uint8_t out[GLASS_SIZE * GLASS_SIZE][4]
) {
  static uint8_t pixels[GLASS_SIZE * GLASS_SIZE][4];
  for (int i = 0; i < GLASS_SIZE * GLASS_SIZE; i++) {
    pixels[i][0] = 200, pixels[i][1] = 120, pixels[i][2] = 40, pixels[i][3] = 255;
  }
  const uint32_t stride = GLASS_SIZE * 4;
  struct wlr_texture* source =
      wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, stride, GLASS_SIZE, GLASS_SIZE, pixels);
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, GLASS_SIZE, GLASS_SIZE);
  struct wlr_render_pass* pass =
      source != NULL && target != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL) : NULL;
  bool ok = check(pass != NULL, "flared glass texture, target and pass");
  if (ok) {
    const struct wlr_box box = {.width = GLASS_SIZE, .height = GLASS_SIZE};
    struct fx_render_texture_options options = {
        .base =
            {
                .texture = source,
                .src_box = {.width = GLASS_SIZE, .height = GLASS_SIZE},
                .dst_box = box,
                .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
            },
        .clip_box = &box,
        .corners = corners,
        .rim = 0.3f,
        .flare_across = across,
        .liquid_scale = 1.0f,
    };
    fx_render_pass_add_texture(fx_get_render_pass(pass), &options);
    ok &= check(wlr_render_pass_submit(pass), "submit");
    ok &= check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, stride, out), "read the flared glass");
  }
  if (target != NULL) {
    wlr_buffer_drop(target);
  }
  if (source != NULL) {
    wlr_texture_destroy(source);
  }
  return ok;
}

static bool test_glass_flare_across(struct fixture* fixture) {
  static uint8_t along[GLASS_SIZE * GLASS_SIZE][4], across[GLASS_SIZE * GLASS_SIZE][4], lone[GLASS_SIZE * GLASS_SIZE][4];
  const struct fx_corner_fradii bottom_pair = {.bottom_right = -12.0f, .bottom_left = -12.0f};
  // One end of a screen-edge bar whose other end has radius 0: it flares along the top edge, as a pair does.
  const struct fx_corner_fradii top_right = {.top_right = -12.0f};
  bool ok = flare_case(fixture, bottom_pair, false, along) && flare_case(fixture, bottom_pair, true, across)
      && flare_case(fixture, top_right, false, lone);
  if (!ok) {
    return false;
  }
  // The bottom middle, 2 px above the box bottom: body along, below the body across.
  const int bottom = (GLASS_SIZE - 3) * GLASS_SIZE + GLASS_SIZE / 2;
  // Beside the left side, 2 px below the across body (box bottom - 12): inside the flare across.
  const int fillet = (GLASS_SIZE - 10) * GLASS_SIZE + 0;
  // Deep in the left flare's corner, 1 px from the box bottom and 11 px in: outside the concave flare across.
  const int hollow = (GLASS_SIZE - 1) * GLASS_SIZE + 11;
  ok &= check(along[bottom][3] == 255, "flares along the edge leave the body full height");
  ok &= check(across[bottom][3] == 0, "flares across the edge end the body a flare above the box bottom");
  ok &= check(across[fillet][3] == 255 && across[hollow][3] == 0, "a flare across hugs its side below the body");
  // The top middle: inside a body that spans the box's height.
  ok &= check(lone[GLASS_SIZE + GLASS_SIZE / 2][3] == 255, "a lone top corner flares along the top edge");
  if (!ok) {
    fprintf(stderr, "  alpha along bottom %u; across bottom %u fillet %u hollow %u; lone top %u\n", along[bottom][3],
            across[bottom][3], across[fillet][3], across[hollow][3], lone[GLASS_SIZE + GLASS_SIZE / 2][3]);
  }
  return ok;
}

// A rotated shape's backdrop probe reads the backdrop under the shape: a white centre under a thin card turned 45
// degrees reads white, though black fills most of the card's upright bounds.
static bool test_glass_rotated_probe(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* centre = wlr_scene_rect_create(&scene->tree, 4, 4, white);
  wlr_scene_node_set_position(&centre->node, TEST_WIDTH / 2 - 2, TEST_HEIGHT / 2 - 2);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_set_blur_data(scene, 3, 5, 0, 1, 1, 1);
  // Clear glass: no blur pass, so the probe reads the sharp backdrop.
  wlr_scene_blur_set_strength(blur, 0.02f);
  wlr_scene_blur_set_rim(blur, 0.3f);
  const struct wlr_fbox card = {.x = TEST_WIDTH / 2 - 7, .y = TEST_HEIGHT / 2 - 2, .width = 14, .height = 4};
  wlr_scene_blur_set_liquid_shape_exact(blur, &card, 1.0f, 0.785398163f);
  wlr_scene_blur_set_backdrop_sampling(blur, true);

  // The first frame redraws the whole output, so the probe samples it.
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  bool ok = check(rendered != NULL, "scene renders");
  if (rendered != NULL) {
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  struct fx_backdrop_luminance luminance = {-1.0f, -1.0f, -1.0f};
  bool sampled = false;
  struct timespec start, now;
  clock_gettime(CLOCK_MONOTONIC, &start);
  do {
    sampled = wlr_scene_blur_poll_backdrop(blur, &luminance);
    clock_gettime(CLOCK_MONOTONIC, &now);
  } while (ok && !sampled && wlr_scene_blur_backdrop_poll_ms(blur) > 0 && now.tv_sec - start.tv_sec < 5);
  ok &= check(sampled, "the rotated glass takes a backdrop sample");
  if (ok && luminance.mean < 0.9f) {
    fprintf(stderr, "  rotated probe luminance mean %.3f darkest %.3f\n", luminance.mean, luminance.samples[0]);
    ok = false;
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A liquid shape off the output centre measures the backdrop under it on a turned or flipped output too: its box
// takes the output transform.
static bool test_glass_turned_output_probe(struct fixture* fixture) {
  static const enum wl_output_transform transforms[] = {
      WL_OUTPUT_TRANSFORM_NORMAL, WL_OUTPUT_TRANSFORM_90, WL_OUTPUT_TRANSFORM_FLIPPED_270
  };
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  const struct wlr_fbox card = {.x = 1, .y = 2, .width = 8, .height = 4};
  bool ok = true;
  for (size_t t = 0; ok && t < sizeof(transforms) / sizeof(transforms[0]); t++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
    struct wlr_scene_rect* under = wlr_scene_rect_create(&scene->tree, (int)card.width, (int)card.height, white);
    wlr_scene_node_set_position(&under->node, (int)card.x, (int)card.y);
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    wlr_scene_set_blur_data(scene, 3, 5, 0, 1, 1, 1);
    wlr_scene_blur_set_strength(blur, 0.02f);
    wlr_scene_blur_set_rim(blur, 0.3f);
    wlr_scene_blur_set_liquid_shape_exact(blur, &card, 1.0f, 0.0f);
    wlr_scene_blur_set_backdrop_sampling(blur, true);
    struct wlr_buffer* rendered = render_transformed(fixture, scene_output, 1.0f, transforms[t]);
    ok &= check(rendered != NULL, "scene renders");
    if (rendered != NULL) {
      wlr_buffer_unlock(rendered);
    }
    struct fx_backdrop_luminance luminance = {-1.0f, -1.0f, -1.0f};
    bool sampled = false;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    do {
      sampled = wlr_scene_blur_poll_backdrop(blur, &luminance);
      clock_gettime(CLOCK_MONOTONIC, &now);
    } while (ok && !sampled && wlr_scene_blur_backdrop_poll_ms(blur) > 0 && now.tv_sec - start.tv_sec < 5);
    ok &= check(sampled, "the glass takes a backdrop sample");
    if (ok && luminance.mean < 0.9f) {
      fprintf(stderr, "  transform %d: probe luminance mean %.3f\n", transforms[t], luminance.mean);
      ok = false;
    }
    wlr_scene_node_destroy(&scene->tree.node);
  }
  return ok;
}

// Shaped glass at every corner radius up to the one that fills its quad, where the quad's plain part shrinks to
// nothing: each draws once, as it does whole.
static bool test_glass_split_full_corners(struct fixture* fixture) {
  static uint8_t whole[GLASS_SIZE * GLASS_SIZE][4], split[GLASS_SIZE * GLASS_SIZE][4];
  bool ok = true;
  for (float corner = 6.0f; ok && corner <= GLASS_SIZE / 2; corner += 0.125f) {
    ok = glass_split_case(fixture, true, true, 0.55f, corner, whole)
        && glass_split_case(fixture, false, true, 0.55f, corner, split);
    if (ok && memcmp(whole, split, sizeof(whole)) != 0) {
      fprintf(stderr, "  corner %.3f: split glass differs from whole\n", corner);
      ok = false;
    }
  }
  return ok;
}

static const struct fx_glass kRoleGlass = {
    .on = true,
    .white = {0.12f, 0.50f, 1.9f, 1.75f},
    .black = {0.42f, 0.96f, 1.8f, 1.2f},
    .appear = 1.0f,
    .bezel = 13.0f,
    .bend = 100.0f,
    .rim = 1.0f,
    .shadow = 0.10f,
};

// Role glass over one flat colour, one px inside the canvas on every side.
static bool role_glass_case(
    struct fixture* fixture, const float backdrop[4], const struct fx_glass* glass, bool split, float scale,
    enum wl_output_transform transform, uint8_t out[TEST_WIDTH * TEST_HEIGHT][4]
) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_set_blur_data(scene, 1, 1, 0, 1.04f, 0.95f, 1.25f);
  const int size = (int)lroundf(TEST_WIDTH / scale);
  const float px = 1.0f / scale;
  wlr_scene_rect_create(&scene->tree, size, size, backdrop);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, size, size);
  const struct wlr_fbox shape = {.x = px, .y = px, .width = size - 2 * px, .height = size - 2 * px};
  wlr_scene_blur_set_liquid_shape_exact(blur, &shape, 3.0f * px, 0.0f);
  wlr_scene_blur_set_glass(blur, glass);
  fx_renderer_split_blur_composite_for_test(fixture->renderer, split);
  struct wlr_buffer* rendered = render_transformed(fixture, output, scale, transform);
  fx_renderer_split_blur_composite_for_test(fixture->renderer, false);
  bool ok = check(rendered != NULL, "role glass renders");
  if (rendered != NULL) {
    ok &= check(read_buffer(fixture, rendered, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, out), "pixel readback");
    wlr_buffer_unlock(rendered);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static float test_luma(const uint8_t pixel[4]) {
  return (0.2126f * pixel[0] + 0.7152f * pixel[1] + 0.0722f * pixel[2]) / 255.0f;
}

// The flat face shows the role's brightness curve for any backdrop, ink and blur path, whatever the blur recipe grades.
static bool test_glass_role_tone(struct fixture* fixture) {
  static const float backdrops[][4] = {
      {0, 0, 0, 1}, {0.25f, 0.25f, 0.25f, 1}, {0.5f, 0.5f, 0.5f, 1}, {1, 1, 1, 1}, {0.7f, 0.3f, 0.3f, 1}, {0.2f, 0.4f, 0.7f, 1},
  };
  bool ok = true;
  for (size_t b = 0; b < sizeof(backdrops) / sizeof(backdrops[0]); b++) {
    for (int ink = 0; ink <= 2; ink++) {
      for (int split = 0; split <= 1; split++) {
        uint8_t pixels[TEST_WIDTH * TEST_HEIGHT][4];
        struct fx_glass glass = kRoleGlass;
        glass.ink = (float)ink / 2.0f;
        if (!role_glass_case(fixture, backdrops[b], &glass, split != 0, 0.25f, WL_OUTPUT_TRANSFORM_NORMAL, pixels)) {
          return false;
        }
        const float v = 0.2126f * backdrops[b][0] + 0.7152f * backdrops[b][1] + 0.0722f * backdrops[b][2];
        const float white = 0.12f + 0.38f * (1.0f - powf(1.0f - v, 1.9f));
        const float black = 0.96f - 0.54f * (1.0f - powf(v, 1.8f));
        const float expected = white + (black - white) * glass.ink;
        const float shown = test_luma(pixels[TEST_WIDTH * TEST_HEIGHT / 2 + TEST_WIDTH / 2]);
        if (fabsf(shown - expected) > 0.008f) {
          fprintf(stderr, "  backdrop %zu ink %.1f split %d: shows %.3f, the curve gives %.3f\n", b, glass.ink, split,
                  shown, expected);
          ok = false;
        }
      }
    }
  }
  return check(ok, "the face shows its brightness curve");
}

// The light lies on the screen's top and bottom edges and the dark line outside its left and right ones, also on an
// output turned a quarter.
static bool test_glass_role_edge(struct fixture* fixture) {
  static const float grey[4] = {0.5f, 0.5f, 0.5f, 1};
  bool ok = true;
  for (int turned = 0; turned <= 1; turned++) {
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT][4];
    if (!role_glass_case(fixture, grey, &kRoleGlass, false, 1.0f,
                         turned ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL, pixels)) {
      return false;
    }
    const int middle = TEST_WIDTH / 2, last = TEST_WIDTH - 1;
    // Index of the pixel `in` px from the edge the screen shows at its top (or bottom), or at its left (or right).
    const int step = turned ? 1 : TEST_WIDTH, along = turned ? TEST_WIDTH : 1;
    const float top = test_luma(pixels[1 * step + middle * along]);
    const float bottom = test_luma(pixels[(last - 1) * step + middle * along]);
    const float left = test_luma(pixels[middle * step + 1 * along]);
    const float over = test_luma(pixels[0 * step + middle * along]);
    const float beside = test_luma(pixels[middle * step + 0 * along]);
    const float beyond = test_luma(pixels[middle * step + last * along]);
    fprintf(stderr, "  turned %d: top %.3f bottom %.3f left %.3f, outside: top %.3f left %.3f right %.3f\n", turned, top,
            bottom, left, over, beside, beyond);
    ok &= check(top > left + 0.1f && bottom > left + 0.1f, "the light lies on the top and bottom edges");
    ok &= check(fabsf(over - 0.5f) < 0.01f, "nothing darkens the backdrop above the glass");
    ok &= check(beside < 0.45f && beyond < 0.45f, "the dark line lies outside the side edges");
  }
  return ok;
}

// Glass that does not exist yet shows the backdrop as it is.
static bool test_glass_role_appear(struct fixture* fixture) {
  static const float colour[4] = {0.8f, 0.4f, 0.2f, 1};
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT][4];
  struct fx_glass glass = kRoleGlass;
  glass.appear = 0.0f;
  if (!role_glass_case(fixture, colour, &glass, false, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL, pixels)) {
    return false;
  }
  bool ok = true;
  for (size_t i = 0; i < TEST_WIDTH * TEST_HEIGHT; i++) {
    for (int ch = 0; ch < 3; ch++) {
      ok &= fabsf((float)pixels[i][ch] / 255.0f - colour[ch]) < 0.01f;
    }
  }
  return check(ok, "glass at appear 0 is invisible");
}

static bool frame_pixels(
    struct fixture* fixture, struct wlr_scene_output* output, struct wlr_swapchain* swapchain,
    uint8_t out[TEST_WIDTH * TEST_HEIGHT][4]
) {
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
  const bool ok = check(buffer != NULL, "frame renders")
      && check(read_buffer(fixture, buffer, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, out), "pixel readback");
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  return ok;
}

// `passes` 0 is glass at the start of its fade, before its blur. `beside` is the blur of a second glass on the rest of
// the canvas, 0 for none: at another strength it draws from the same scratch levels, at the same one both draw from one
// shared blur.
static bool glass_role_partial_case(
    struct fixture* fixture, struct wlr_box box, float bezel, float bend, int passes, float beside
) {
  static const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  // Role glass ignores the scene's noise and grade.
  wlr_scene_set_blur_data(scene, passes > 0 ? passes : 2, 1, 0.02f, 0.8f, 1, 1.4f);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* spot = wlr_scene_rect_create(&scene->tree, 2, 2, white);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, box.width, box.height);
  wlr_scene_node_set_position(&blur->node, box.x, box.y);
  const struct wlr_fbox shape = {.width = box.width, .height = box.height};
  wlr_scene_blur_set_liquid_shape_exact(blur, &shape, 3.0f, 0.0f);
  struct fx_glass glass = kRoleGlass;
  glass.blur = passes == 0 ? 0.0f : passes == 1 ? 1.3f : 2.5f;
  glass.bezel = bezel;
  glass.bend = bend;
  wlr_scene_blur_set_glass(blur, &glass);
  if (beside > 0.0f) {
    const bool rows = box.width == TEST_WIDTH;
    const struct wlr_box rest = {
        .x = rows || box.x > 0 ? 0 : box.width,
        .y = !rows || box.y > 0 ? 0 : box.height,
        .width = rows ? TEST_WIDTH : TEST_WIDTH - box.width,
        .height = rows ? TEST_HEIGHT - box.height : TEST_HEIGHT,
    };
    struct wlr_scene_blur* other = wlr_scene_blur_create(&scene->tree, rest.width, rest.height);
    wlr_scene_node_set_position(&other->node, rest.x, rest.y);
    const struct wlr_fbox other_shape = {.width = rest.width, .height = rest.height};
    wlr_scene_blur_set_liquid_shape_exact(other, &other_shape, 3.0f, 0.0f);
    glass.blur = beside;
    wlr_scene_blur_set_glass(other, &glass);
  }
  bool ok = check(swapchain != NULL, "swapchain") && warm_up(output, swapchain);
  int worst = 0, worst_at = 0, worst_spot = 0;
  for (int at = 0; ok && at < TEST_WIDTH * TEST_HEIGHT / 4; at++) {
    wlr_scene_node_set_position(&spot->node, at % (TEST_WIDTH / 2) * 2, at / (TEST_WIDTH / 2) * 2);
    uint8_t partial[TEST_WIDTH * TEST_HEIGHT][4], whole[TEST_WIDTH * TEST_HEIGHT][4];
    ok = frame_pixels(fixture, output, swapchain, partial);
    wlr_scene_output_damage_whole_for_test(output);
    ok = ok && frame_pixels(fixture, output, swapchain, whole);
    for (int i = 0; ok && i < TEST_WIDTH * TEST_HEIGHT; i++) {
      const int miss = abs((int)partial[i][1] - (int)whole[i][1]);
      if (miss > worst) {
        worst = miss;
        worst_at = i;
        worst_spot = at;
      }
    }
  }
  if (worst > 1) {
    fprintf(stderr,
            "  glass %d,%d %dx%d bezel %.0f bend %.0f passes %d beside %.1f: off by %d of 255 at %d,%d, spot at %d,%d\n",
            box.x, box.y, box.width, box.height, bezel, bend, passes, beside, worst, worst_at % TEST_WIDTH,
            worst_at / TEST_WIDTH, worst_spot % (TEST_WIDTH / 2) * 2, worst_spot / (TEST_WIDTH / 2) * 2);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok && worst <= 1;
}

// A small change under or beside role glass redraws every pixel whose bent edge or blur reads it, from a blur that is
// fresh where they read: the partial frame equals a whole one.
static const struct wlr_box kGlassPartialBoxes[] = {
    {0, 0, 16, 16}, {0, 0, 16, 10}, {0, 6, 16, 10}, {0, 0, 10, 16}, {6, 0, 10, 16}
};

static bool test_glass_role_partial(struct fixture* fixture) {
  bool ok = true;
  for (size_t b = 0; b < sizeof(kGlassPartialBoxes) / sizeof(kGlassPartialBoxes[0]); b++) {
    ok &= glass_role_partial_case(fixture, kGlassPartialBoxes[b], 13.0f, 20.0f, 1, 0.0f);
    ok &= glass_role_partial_case(fixture, kGlassPartialBoxes[b], 13.0f, 100.0f, 2, 0.0f);
    ok &= glass_role_partial_case(fixture, kGlassPartialBoxes[b], 13.0f, 0.0f, 0, 0.0f);
    if (b > 0) {
      ok &= glass_role_partial_case(fixture, kGlassPartialBoxes[b], 13.0f, 100.0f, 1, 0.8f);
      ok &= glass_role_partial_case(fixture, kGlassPartialBoxes[b], 13.0f, 100.0f, 1, 1.3f);
    }
  }
  return check(ok, "a partial frame of role glass equals a whole frame");
}

// A narrow bezel leaves most of the glass flat, where a change redraws only the blur's reach.
static bool test_glass_role_partial_flat(struct fixture* fixture) {
  bool ok = true;
  for (size_t b = 0; b < sizeof(kGlassPartialBoxes) / sizeof(kGlassPartialBoxes[0]); b++) {
    ok &= glass_role_partial_case(fixture, kGlassPartialBoxes[b], 1.0f, 100.0f, 1, 0.0f);
    if (b > 0) {
      ok &= glass_role_partial_case(fixture, kGlassPartialBoxes[b], 1.0f, 100.0f, 1, 1.3f);
    }
  }
  return check(ok, "a partial frame of glass with a wide flat face equals a whole frame");
}

#define OUTLINE_WIDTH 220
#define OUTLINE_HEIGHT 140

static bool outline_frame(
    struct fixture* fixture, struct wlr_scene_output* scene_output, uint8_t out[OUTLINE_WIDTH * OUTLINE_HEIGHT][4]
) {
  wlr_scene_output_damage_whole_for_test(scene_output);
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  const bool ok = check(wlr_scene_output_build_state(scene_output, &state, NULL), "glass frame builds")
      && check(read_buffer(fixture, state.buffer, DRM_FORMAT_ARGB8888, OUTLINE_WIDTH * 4, out), "pixel readback")
      && check(wlr_output_commit_state(scene_output->output, &state), "glass frame commits");
  wlr_output_state_finish(&state);
  return ok;
}

static bool outline_output_commit(struct wlr_output* output, float scale) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, true);
  wlr_output_state_set_custom_mode(&state, OUTLINE_WIDTH, OUTLINE_HEIGHT, 60000);
  wlr_output_state_set_scale(&state, scale);
  const bool ok = check(wlr_output_commit_state(output, &state), "output turns on");
  wlr_output_state_finish(&state);
  return ok;
}

static struct wlr_output* outline_output(struct fixture* fixture) {
  struct wlr_output* output = wlr_headless_add_output(fixture->backend, OUTLINE_WIDTH, OUTLINE_HEIGHT);
  return check(
             output != NULL && wlr_output_init_render(output, fixture->allocator, fixture->renderer),
             "output for the glass"
         )
      ? output
      : NULL;
}

static uint64_t outline_fills(struct wlr_output* output) {
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(output);
  return fbos != NULL ? fbos->glass_outline_fills : 0;
}

// Glass that takes its outline from a map shows what glass that computes it shows, for any shape, place, scale, fade
// and pointer light. A shape that rests has its map by its second frame and draws it once.
static bool test_glass_outline_map(struct fixture* fixture) {
  enum { CASES = 80, STRIPES = 11 };
  static uint8_t direct[OUTLINE_WIDTH * OUTLINE_HEIGHT][4], mapped[OUTLINE_WIDTH * OUTLINE_HEIGHT][4];
  static const float scales[] = {1.0f, 1.25f, 1.5f, 2.0f};
  struct wlr_output* output = outline_output(fixture);
  bool ok = output != NULL;
  uint32_t seed = 20261225;
  int differing = 0;
  for (int i = 0; ok && i < CASES; i++) {
    const float scale = scales[blur_model_next(&seed) % 4];
    ok = outline_output_commit(output, scale);
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, output);
    wlr_scene_set_blur_data(scene, 1 + (int)(blur_model_next(&seed) % 3), 2, 0, 1, 1, 1);
    const int columns = (int)ceilf(OUTLINE_WIDTH / scale), rows = (int)ceilf(OUTLINE_HEIGHT / scale);
    for (int s = 0; s < STRIPES; s++) {
      const float level = (float)(blur_model_next(&seed) % 256) / 255.0f, other = (float)s / STRIPES;
      struct wlr_scene_rect* stripe =
          wlr_scene_rect_create(&scene->tree, columns, rows, (float[4]){level, other, 1.0f - level, 1});
      wlr_scene_node_set_position(&stripe->node, s * columns / STRIPES, s % 3 * 5);
    }
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, columns, rows);
    // Sixteenths of a logical px, so scaled shapes start and end anywhere in a px.
    const double x = 2.0 + blur_model_next(&seed) % 160 / 16.0, y = 2.0 + blur_model_next(&seed) % 160 / 16.0;
    const struct wlr_fbox shape = {
        .x = x,
        .y = y,
        .width = 12.0 + blur_model_next(&seed) % (uint32_t)((columns - 14 - x) * 16.0) / 16.0,
        .height = 12.0 + blur_model_next(&seed) % (uint32_t)((rows - 14 - y) * 16.0) / 16.0,
    };
    const double short_side = fmin(shape.width, shape.height);
    const float radius = (float)(short_side * 0.5 * (blur_model_next(&seed) % 5) / 4.0);
    wlr_scene_blur_set_liquid_shape_exact(blur, &shape, radius, 0.0f);
    struct fx_glass glass = kRoleGlass;
    glass.ink = (float)(blur_model_next(&seed) % 3) / 2.0f;
    glass.appear = blur_model_next(&seed) % 3 == 0 ? 0.6f : 1.0f;
    glass.bezel = (float)(6 + blur_model_next(&seed) % 15);
    wlr_scene_blur_set_glass(blur, &glass);
    if (blur_model_next(&seed) % 2 == 0) {
      wlr_scene_output_set_glass_light(scene_output, x + short_side, y, 40.0f, 1.0f);
    }
    const uint64_t before = outline_fills(output);
    for (int frame = 0; ok && frame < 4; frame++) {
      ok = outline_frame(fixture, scene_output, mapped);
      const uint64_t drawn = outline_fills(output) - before;
      ok = ok && check(drawn == (frame == 0 ? 0 : 1), "a resting outline draws one map, by its second frame");
    }
    fx_renderer_whole_corner_textures_for_test(fixture->renderer, true);
    ok = ok && outline_frame(fixture, scene_output, direct);
    fx_renderer_whole_corner_textures_for_test(fixture->renderer, false);
    int worst = 0, at = 0;
    for (int p = 0; ok && p < OUTLINE_WIDTH * OUTLINE_HEIGHT; p++) {
      int miss = 0;
      for (int c = 0; c < 3; c++) {
        miss = (int)fmax(miss, abs((int)mapped[p][c] - (int)direct[p][c]));
      }
      differing += miss > 0;
      if (miss > worst) {
        worst = miss;
        at = p;
      }
    }
    if (worst > 1) {
      fprintf(
          stderr, "  case %d: scale %.2f, %.4f,%.4f %.4fx%.4f radius %.2f bezel %.0f: off by %d of 255 at %d,%d\n", i,
          scale, shape.x, shape.y, shape.width, shape.height, radius, glass.bezel, worst, at % OUTLINE_WIDTH,
          at / OUTLINE_WIDTH
      );
      ok = check(false, "an outline from its map equals a computed one");
    }
    wlr_scene_node_destroy(&scene->tree.node);
  }
  fprintf(stderr, "  %d px of %d cases round to the next level\n", differing, CASES);
  if (output != NULL) {
    wlr_output_destroy(output);
  }
  return ok;
}

static size_t outline_maps(struct wlr_output* output) {
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(output);
  size_t held = 0;
  for (size_t i = 0; fbos != NULL && i < sizeof(fbos->glass_outlines) / sizeof(fbos->glass_outlines[0]); i++) {
    held += fbos->glass_outlines[i].buffer != NULL;
  }
  return held;
}

// Draws `frames` frames of glass that grows from `box` by one px of width a frame, and one px of radius when `rounds`.
static bool outline_growth(
    struct fixture* fixture, struct wlr_scene_output* scene_output, struct wlr_scene_blur* blur, struct wlr_fbox box,
    bool rounds, int frames
) {
  static uint8_t pixels[OUTLINE_WIDTH * OUTLINE_HEIGHT][4];
  bool ok = true;
  for (int frame = 0; ok && frame < frames; frame++) {
    wlr_scene_blur_set_liquid_shape_exact(blur, &box, rounds ? 8.0f + (float)frame : 8.0f, 0.0f);
    ok = outline_frame(fixture, scene_output, pixels);
    box.width += 1.0;
  }
  return ok;
}

// No map is drawn for a shape that changes every frame, one map serves every length, and none outlives the glass that
// read it by more than the idle time, nor a new scale.
static bool test_glass_outline_map_life(struct fixture* fixture) {
  struct wlr_output* output = outline_output(fixture);
  bool ok = output != NULL && outline_output_commit(output, 1.0f);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = ok ? wlr_scene_output_create(scene, output) : NULL;
  if (ok) {
    wlr_scene_set_blur_data(scene, 2, 2, 0, 1, 1, 1);
    wlr_scene_rect_create(&scene->tree, OUTLINE_WIDTH, OUTLINE_HEIGHT, (float[4]){0.2f, 0.6f, 0.3f, 1});
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, OUTLINE_WIDTH, OUTLINE_HEIGHT);
    wlr_scene_blur_set_glass(blur, &kRoleGlass);
    const struct wlr_fbox box = {.x = 10, .y = 10, .width = 120, .height = 110};
    ok = outline_growth(fixture, scene_output, blur, box, true, 20)
        && check(outline_fills(output) == 0 && outline_maps(output) == 0, "a shape that changes every frame has no map")
        && outline_growth(fixture, scene_output, blur, box, false, 20)
        && check(outline_fills(output) == 1 && outline_maps(output) == 1, "shapes that differ in length share a map");
    struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
    fx_renderer_trim_frame_buffers(renderer, get_current_time_msec(), FX_FRAME_BUFFER_IDLE_MS);
    ok = ok && check(outline_maps(output) == 1, "a map just read stays");
    fx_renderer_trim_frame_buffers(
        renderer, get_current_time_msec() + 2 * FX_FRAME_BUFFER_IDLE_MS, FX_FRAME_BUFFER_IDLE_MS
    );
    ok = ok
        && check(outline_maps(output) == 0, "a map no frame reads goes away")
        && outline_growth(fixture, scene_output, blur, box, false, 3)
        && check(outline_fills(output) == 2 && outline_maps(output) == 1, "glass that draws again has a map again")
        && outline_output_commit(output, 1.5f)
        && check(outline_maps(output) == 0, "a new scale drops the maps");
  }
  wlr_scene_node_destroy(&scene->tree.node);
  if (output != NULL) {
    wlr_output_destroy(output);
  }
  return ok;
}

// A clock beside a still window ticks until every screen buffer was composited into. Then the window, on a plane,
// changes from row `split` down, or all of it (split < 0), six times. Every frame shows what a
// scene without planes composites; `kept` is whether the last three frames kept the picture, and `layout` the last
// frame's.
static bool plane_picture_case(struct fixture* fixture, bool glass_bar, bool panel, int split, bool* kept, int* layout) {
  enum { SIZE = 64, HEIGHT = 48, BAR = 10, STILL = 5, FRAMES = STILL + 6 };
  static const float base[4] = {0.2f, 0.6f, 0.3f, 1}, tint[4] = {0.1f, 0.2f, 0.4f, 0.5f};
  struct wlr_buffer* buffers[2] = {0};
  bool ok = true;
  for (int i = 0; i < 2 && ok; i++) {
    buffers[i] = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, SIZE, HEIGHT);
    struct wlr_render_pass* paint =
        buffers[i] != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, buffers[i], NULL) : NULL;
    if (!check(paint != NULL, "window buffer paints")) {
      ok = false;
      break;
    }
    for (int tile = 0; tile < 8; tile++) {
      const float level = tile % 2 == 0 ? 0.9f : 0.1f;
      wlr_render_pass_add_rect(
          paint,
          &(struct wlr_render_rect_options){
              .box = {.x = tile * 8, .width = 8, .height = HEIGHT},
              .color = {level, 1.0f - level, 0.3f, 1},
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          }
      );
    }
    if (i == 1) {
      wlr_render_pass_add_rect(
          paint,
          &(struct wlr_render_rect_options){
              .box = {.y = split > 0 ? split : 0, .width = SIZE, .height = HEIGHT - (split > 0 ? split : 0)},
              .color = {0.1f, 0.1f, 0.9f, 1},
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          }
      );
    }
    ok = check(wlr_render_pass_submit(paint), "window buffer submits");
  }
  struct scene_copy {
    struct wlr_output* output;
    struct wlr_scene* scene;
    struct wlr_scene_output* scene_output;
    struct wlr_scene_buffer* window;
    struct wlr_scene_rect* clock;
  } copies[2] = {0};
  for (int i = 0; i < 2 && ok; i++) {
    struct scene_copy* copy = &copies[i];
    copy->output = wlr_headless_add_output(fixture->backend, SIZE, SIZE);
    if (!check(
            copy->output != NULL && wlr_output_init_render(copy->output, fixture->allocator, fixture->renderer),
            "output for the planes"
        )) {
      ok = false;
      break;
    }
    struct wlr_output_state enable;
    wlr_output_state_init(&enable);
    wlr_output_state_set_enabled(&enable, true);
    wlr_output_state_set_custom_mode(&enable, SIZE, SIZE, 60000);
    ok = check(wlr_output_commit_state(copy->output, &enable), "output turns on");
    wlr_output_state_finish(&enable);
    copy->scene = wlr_scene_create();
    copy->scene_output = wlr_scene_output_create(copy->scene, copy->output);
    wlr_scene_output_set_planes_for_test(copy->scene_output, i == 0);
    wlr_scene_output_set_overlay_planes_enabled(copy->scene_output, i == 0);
    // The scene's blur reaches across the whole output; the bar's glass has a small one of its own.
    wlr_scene_set_blur_data(copy->scene, 3, 5, 0, 1, 1, 1);
    struct wlr_scene_tree* root = &copy->scene->tree;
    wlr_scene_rect_create(root, SIZE, SIZE, base);
    copy->window = wlr_scene_buffer_create(root, buffers[0]);
    wlr_scene_node_set_position(&copy->window->node, 0, BAR);
    pixman_region32_t opaque;
    pixman_region32_init_rect(&opaque, 0, 0, SIZE, HEIGHT);
    wlr_scene_buffer_set_opaque_region(copy->window, &opaque);
    pixman_region32_fini(&opaque);
    if (glass_bar) {
      struct wlr_scene_blur* bar = wlr_scene_blur_create(root, SIZE, BAR);
      wlr_scene_blur_set_liquid_shape_exact(bar, &(struct wlr_fbox){.width = SIZE, .height = BAR}, 3.0f, 0.0f);
      struct fx_glass glass = kRoleGlass;
      glass.blur = 1.3f;
      wlr_scene_blur_set_glass(bar, &glass);
    }
    copy->clock = wlr_scene_rect_create(root, 4, 4, tint);
    if (panel) {
      wlr_scene_node_set_position(&wlr_scene_rect_create(root, SIZE, 4, tint)->node, 0, BAR);
    }
  }
  *kept = true;
  *layout = WLR_SCENE_PLANE_NONE;
  static uint8_t pixels[2][SIZE * SIZE * 4];
  for (int frame = 0; frame < FRAMES && ok; frame++) {
    for (int i = 0; i < 2 && ok; i++) {
      struct scene_copy* copy = &copies[i];
      pixman_region32_t changed;
      pixman_region32_init_rect(&changed, 0, split > 0 ? split : 0, SIZE, HEIGHT - (split > 0 ? split : 0));
      if (frame < STILL) {
        wlr_scene_rect_set_color(copy->clock, (float[4]){0.2f * frame, 0.5f, 0.5f, 1});
      } else {
        wlr_scene_buffer_set_buffer_with_damage(copy->window, buffers[frame % 2], split < 0 ? NULL : &changed);
      }
      pixman_region32_fini(&changed);
      struct wlr_output_state state;
      wlr_output_state_init(&state);
      ok = check(wlr_scene_output_build_state(copy->scene_output, &state, NULL), "scene builds")
          && plane_model_shown(fixture, &state, SIZE, SIZE, pixels[i])
          && plane_model_lose_alpha(fixture, copy->scene_output, &state)
          && check(wlr_output_commit_state(copy->output, &state), "output commits");
      wlr_output_state_finish(&state);
    }
    if (ok && frame >= FRAMES - 3) {
      *kept = *kept && copies[0].scene_output->plane_picture_reused;
      *layout = copies[0].scene_output->plane_layout;
    }
    for (int p = 0; p < SIZE * SIZE * 4 && ok; p++) {
      if (p % 4 != 3 && abs(pixels[0][p] - pixels[1][p]) > 3) {
        fprintf(
            stderr, "  frame %d layout %d: (%d,%d) shows %d for %d\n", frame, copies[0].scene_output->plane_layout,
            p / 4 % SIZE, p / 4 / SIZE, pixels[0][p], pixels[1][p]
        );
        ok = check(false, "planes show what a composite shows");
      }
    }
  }
  for (int i = 0; i < 2; i++) {
    if (copies[i].scene != NULL) {
      wlr_scene_node_destroy(&copies[i].scene->tree.node);
    }
    if (copies[i].output != NULL) {
      wlr_output_destroy(copies[i].output);
    }
    if (buffers[i] != NULL) {
      wlr_buffer_drop(buffers[i]);
    }
  }
  return ok;
}

// The picture beside a window on a plane is drawn again only for what it shows of the window: glass reads as far as
// its own blur reaches, and a window with something on it lies under the picture.
static bool test_plane_picture_kept(struct fixture* fixture) {
  bool kept = false;
  int layout = 0;
  bool ok = plane_picture_case(fixture, true, false, 24, &kept, &layout)
      && check(layout != WLR_SCENE_PLANE_NONE && kept, "a change far below glass keeps the picture");
  ok = ok
      && plane_picture_case(fixture, true, false, 1, &kept, &layout)
      && check(layout != WLR_SCENE_PLANE_NONE && !kept, "a change next to glass draws the picture again");
  ok = ok
      && plane_picture_case(fixture, false, true, -1, &kept, &layout)
      && check(layout == WLR_SCENE_PLANE_UNDER && kept, "a window with a panel on it lies under a picture that is kept");
  ok = ok
      && plane_picture_case(fixture, false, false, 42, &kept, &layout)
      && check(layout != WLR_SCENE_PLANE_NONE && kept, "a window that changes an eighth of itself takes a plane");
  return ok;
}

// The blur keeps its logical size on a scaled output.
static bool test_blur_output_scale(struct fixture* fixture) {
  static const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  float shown[2] = {0, 0};
  for (int doubled = 0; doubled <= 1; doubled++) {
    const float scale = doubled ? 2.0f : 1.0f;
    const int size = TEST_WIDTH / (doubled + 1);
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
    wlr_scene_rect_create(&scene->tree, size, size, black);
    struct wlr_scene_rect* half = wlr_scene_rect_create(&scene->tree, size / 2, size, white);
    wlr_scene_node_set_position(&half->node, size / 2, 0);
    wlr_scene_blur_create(&scene->tree, size, size);
    struct wlr_buffer* rendered = render_transformed(fixture, output, scale, WL_OUTPUT_TRANSFORM_NORMAL);
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT][4];
    bool ok = check(rendered != NULL, "blur renders")
        && check(read_buffer(fixture, rendered, DRM_FORMAT_ABGR8888, TEST_WIDTH * 4, pixels), "pixel readback");
    if (rendered != NULL) {
      wlr_buffer_unlock(rendered);
    }
    wlr_scene_node_destroy(&scene->tree.node);
    if (!ok) {
      return false;
    }
    // The first logical px past the step.
    const int past = TEST_WIDTH * TEST_HEIGHT / 2 + TEST_WIDTH / 2;
    shown[doubled] = doubled ? (test_luma(pixels[past]) + test_luma(pixels[past + 1])) / 2.0f : test_luma(pixels[past]);
  }
  fprintf(stderr, "  one logical px past a step: %.3f at scale 1, %.3f at scale 2\n", shown[0], shown[1]);
  return check(fabsf(shown[0] - shown[1]) < 0.06f, "a blur is as wide at scale 2 as at scale 1");
}

// Exercise dynamic sampling of every entry, interpolation and clamps.
static bool test_audio_spectrum(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  const float white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_SCREEN,
      "vec4 screen(vec2 uv) {"
      "  float index = floor(uv.x * 16.0) + floor(uv.y * 16.0) * 16.0 - 1.0;"
      "  return vec4(andromeda_audio_spectrum(index / 63.0),"
      "              andromeda_audio_spectrum((index + 0.5) / 63.0), andromeda_audio_available(), 1.0); }",
      "audio-spectrum"
  );
  bool ok = check(shader != NULL, "dynamic spectrum helper compiles");
  wlr_scene_output_set_screen_effect(output, shader, NULL);
  float audio[FX_AUDIO_VALUES] = {[FX_AUDIO_BANDS] = 1};
  for (unsigned i = 0; i < FX_AUDIO_BANDS; ++i) {
    audio[i] = (float)(i % 7) / 6.0f;
  }
  wlr_scene_output_set_effect_audio(output, audio);
  struct wlr_buffer* buffer = render_transformed(fixture, output, 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(buffer != NULL, "spectrum draws");
  if (buffer != NULL) {
    for (int i = 0; i < FX_AUDIO_BANDS + 2; ++i) {
      int low = i == 0 ? 0 : i - 1;
      if (low >= FX_AUDIO_BANDS)
        low = FX_AUDIO_BANDS - 1;
      int high = i < FX_AUDIO_BANDS ? i : FX_AUDIO_BANDS - 1;
      float interpolated = i == 0 ? audio[0] : (audio[low] + audio[high]) * 0.5f;
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, buffer, i % TEST_WIDTH, i / TEST_WIDTH, pixel)
          && check(
                abs(pixel[2] - (int)lroundf(audio[low] * 255.0f)) < 3
                    && abs(pixel[1] - (int)lroundf(interpolated * 255.0f)) < 3
                    && pixel[0] > 250,
                "all bands interpolate and clamp in order"
          );
    }
    wlr_buffer_unlock(buffer);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  return ok;
}

static bool test_audio_inputs(struct fixture* fixture) {
  struct wlr_output* second = wlr_headless_add_output(fixture->backend, TEST_WIDTH, TEST_HEIGHT);
  if (!check(second != NULL, "second audio output")) {
    return false;
  }
  if (!check(wlr_output_init_render(second, fixture->allocator, fixture->renderer), "second audio renderer")) {
    wlr_output_destroy(second);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* outputs[2] = {
      wlr_scene_output_create(scene, fixture->output),
      wlr_scene_output_create(scene, second),
  };
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* live = wlr_scene_rect_create(&scene->tree, 8, 16, white);
  struct wlr_scene_rect* copy = wlr_scene_rect_create(&scene->tree, 8, 16, white);
  wlr_scene_node_set_position(&copy->node, 8, 0);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return vec4(andromeda_audio_spectrum(0.0), andromeda_audio_available(), 0.0, 1.0); }", "audio"
  );
  bool ok = check(shader != NULL, "audio helpers compile");
  wlr_scene_node_set_animation(&live->node, FX_SLOT_WINDOW, shader, NULL);
  const float levels[2][FX_AUDIO_VALUES] = {{0.25f, [FX_AUDIO_BANDS] = 1}, {0.75f, [FX_AUDIO_BANDS] = 1}};
  for (unsigned i = 0; i < 2; ++i) {
    wlr_scene_output_set_effect_audio(outputs[i], levels[i]);
  }
  // The same scene node draws with each output's latched input, including after the other output drew.
  for (unsigned i = 0; i < 3; ++i) {
    unsigned index = i % 2;
    struct wlr_buffer* buffer = render_transformed(fixture, outputs[index], 1, WL_OUTPUT_TRANSFORM_NORMAL);
    ok &= check(buffer != NULL, "audio output draws");
    if (buffer != NULL) {
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, buffer, 4, 4, pixel)
          && check(
                abs(pixel[2] - (index == 0 ? 64 : 191)) < 3 && pixel[1] > 250, "shared node uses this output's audio"
          );
      wlr_buffer_unlock(buffer);
    }
  }
  wlr_scene_node_copy_animations_for_snapshot(&copy->node, &live->node);
  const float changed[FX_AUDIO_VALUES] = {1, [FX_AUDIO_BANDS] = 1};
  wlr_scene_output_set_effect_audio(outputs[0], changed);
  struct wlr_buffer* buffer = render_transformed(fixture, outputs[0], 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(buffer != NULL, "audio snapshot draws");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, 4, 4, pixel)
        && check(pixel[2] > 250 && pixel[1] > 250, "live input changes");
    ok &= fixture_read_pixel(fixture, buffer, 12, 4, pixel)
        && check(pixel[2] > 250 && pixel[1] > 250, "closing copy uses the output audio");
    wlr_buffer_unlock(buffer);
  }
  wlr_scene_output_set_effect_audio(outputs[0], (float[FX_AUDIO_VALUES]){0});
  buffer = render_transformed(fixture, outputs[0], 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(buffer != NULL, "unavailable audio draws");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, 4, 4, pixel)
        && check(pixel[2] < 3 && pixel[1] < 3, "GPU input clears after availability loss");
    ok &= fixture_read_pixel(fixture, buffer, 12, 4, pixel)
        && check(pixel[2] < 3 && pixel[1] < 3, "closing copy clears after availability loss");
    wlr_buffer_unlock(buffer);
  }
  struct wlr_output_state power;
  wlr_output_state_init(&power);
  wlr_output_state_set_enabled(&power, true);
  ok &= check(wlr_output_commit_state(second, &power), "second output enables");
  // Only a visible reader on an enabled output asks for audio frames.
  ok &= check(wlr_scene_output_audio_active(outputs[1]), "a visible reader requests audio frames");
  wlr_scene_node_set_enabled(&live->node, false);
  ok &= check(wlr_scene_output_audio_active(outputs[1]), "a visible closing copy requests audio frames");
  wlr_scene_node_set_enabled(&copy->node, false);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "hidden readers do not request audio frames");
  wlr_scene_node_set_enabled(&live->node, true);
  wlr_scene_node_set_position(&live->node, 10 * TEST_WIDTH, 0);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "a reader outside the output does not");
  struct fx_effect_shader* reader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { return vec4(andromeda_audio_spectrum(0.0), 0.0, 0.0, 1.0); }", "audio-cursor"
  );
  wlr_scene_output_set_cursor_effect(outputs[1], reader, NULL, 2);
  wlr_scene_output_set_effect_pointer(outputs[1], 12, 12, false);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "a hidden pointer does not");
  wlr_scene_output_set_effect_pointer(outputs[1], 12, 12, true);
  ok &= check(wlr_scene_output_audio_active(outputs[1]), "a shown pointer does");
  wlr_scene_output_set_cursor_effect(outputs[1], NULL, NULL, 0);
  wlr_scene_node_set_position(&live->node, 0, 0);
  wlr_output_state_set_enabled(&power, false);
  ok &= check(wlr_output_commit_state(second, &power), "second output disables");
  wlr_output_state_finish(&power);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "a disabled output does not");
  fx_effect_shader_unref(reader);
  fx_effect_shader_unref(shader);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_output_destroy(second);
  return ok;
}

// A screen program shades the whole output after the scene and a cursor program
// the square around the pointer after it. A hidden pointer drops the cursor
// effect, captures exclude both, motion damages only the two squares, and a
// re-set cursor effect waits for a pointer push. The square and the pointer uv
// follow scale and rotation.
static bool test_output_effects(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct fx_effect_shader* screen = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_SCREEN, "vec4 screen(vec2 uv) { return andromeda_sample(uv).bgra; }", "screen"
  );
  struct fx_effect_shader* cursor = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { if (distance(uv, andromeda_pointer) >= 0.5) return andromeda_sample(uv);"
      " return andromeda_sample(uv).r > 0.5 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(0.0, 0.0, 0.0, 1.0); }",
      "cursor"
  );
  // Paints only the texels within 0.15 uv of the pointer.
  struct fx_effect_shader* marker = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { return distance(uv, andromeda_pointer) < 0.15 ? vec4(0.0, 1.0, 0.0, 1.0) : "
      "andromeda_sample(uv); }",
      "cursor-marker"
  );
  bool ok = check(screen != NULL && cursor != NULL && marker != NULL, "screen and cursor programs compile");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_output_set_screen_effect(scene_output, screen, &parameters);
  wlr_scene_output_set_cursor_effect(scene_output, cursor, &parameters, 2);
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, true);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t far[4], at_pointer[4];
    ok &= fixture_read_pixel(fixture, rendered, 2, 2, far)
        && check(far[2] > 250 && far[0] < 5, "the screen effect swapped the whole output to red");
    ok &= fixture_read_pixel(fixture, rendered, 12, 12, at_pointer)
        && check(at_pointer[1] > 250, "the cursor effect reads the screen effect's result");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // A hidden pointer removes the cursor square.
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, false);
  rendered = fixture_render_scene(fixture, scene_output, &state);
  if (rendered != NULL) {
    uint8_t at_pointer[4];
    ok &= fixture_read_pixel(fixture, rendered, 12, 12, at_pointer)
        && check(at_pointer[1] < 5 && at_pointer[2] > 250, "a hidden pointer has no cursor effect");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // With in_capture off, a capture reads the output without the output effects.
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = true};
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, true);
  wlr_output_state_init(&state);
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders with a pending capture"
  );
  if (ok) {
    uint8_t display[4], captured[4];
    ok &= fixture_read_display_pixel(fixture, state.buffer, 2, 2, display)
        && check(display[2] > 250 && display[0] < 5, "the display keeps the screen effect");
    ok &= fixture_read_display_pixel(fixture, state.buffer, 12, 12, display)
        && check(display[1] > 250, "the display keeps the cursor effect");
    ok &= fixture_read_pixel(fixture, state.buffer, 2, 2, captured)
        && check(captured[0] > 250 && captured[2] < 5, "the capture has no screen effect");
    ok &= fixture_read_pixel(fixture, state.buffer, 12, 12, captured)
        && check(captured[0] > 250 && captured[1] < 5, "the capture has no cursor effect");
  }
  wlr_output_state_finish(&state);
  // Without a screen effect, motion damages only the old and new cursor squares.
  wlr_scene_output_set_screen_effect(scene_output, NULL, NULL);
  options.effect_capture_pending = false;
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options), "renders the cursor effect alone");
  wlr_scene_output_acknowledge_damage_for_test(scene_output, &state);
  wlr_output_state_finish(&state);
  wlr_scene_output_set_effect_pointer(scene_output, 4, 4, true);
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options), "renders after motion");
  ok &= check(
      pixman_region32_contains_point(&state.damage, 2, 2, NULL)
          && pixman_region32_contains_point(&state.damage, 6, 6, NULL),
      "motion damages the new square"
  );
  ok &= check(
      pixman_region32_contains_point(&state.damage, 10, 10, NULL)
          && pixman_region32_contains_point(&state.damage, 14, 14, NULL),
      "motion damages the old square"
  );
  ok &= check(
      !pixman_region32_contains_point(&state.damage, 8, 8, NULL)
          && !pixman_region32_contains_point(&state.damage, 0, 15, NULL),
      "motion damages nothing else"
  );
  wlr_scene_output_acknowledge_damage_for_test(scene_output, &state);
  wlr_output_state_finish(&state);
  // Pointer updates while the cursor effect is cleared are dropped: a re-set effect draws nothing until the
  // pointer is pushed again. A one-pixel change inside the old square then damages only itself.
  struct wlr_scene_rect* dot = wlr_scene_rect_create(&scene->tree, 1, 1, blue);
  wlr_scene_node_set_position(&dot->node, 3, 3);
  wlr_scene_output_set_cursor_effect(scene_output, NULL, NULL, 0);
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, false);
  wlr_scene_output_set_cursor_effect(scene_output, cursor, &parameters, 2);
  wlr_output_state_init(&state);
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders the re-set cursor effect"
  );
  if (state.buffer != NULL) {
    uint8_t old_square[4];
    ok &= fixture_read_display_pixel(fixture, state.buffer, 4, 4, old_square)
        && check(old_square[0] > 250, "a re-set cursor effect draws nothing at the stale pointer");
  }
  wlr_scene_output_acknowledge_damage_for_test(scene_output, &state);
  wlr_output_state_finish(&state);
  const float near_blue[4] = {0, 0, 0.5, 1};
  wlr_scene_rect_set_color(dot, near_blue);
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options), "renders the changed pixel");
  ok &= check(
      pixman_region32_contains_point(&state.damage, 3, 3, NULL)
          && !pixman_region32_contains_point(&state.damage, 2, 2, NULL)
          && !pixman_region32_contains_point(&state.damage, 6, 6, NULL),
      "an inactive cursor effect grows no damage around the stale pointer"
  );
  wlr_output_state_finish(&state);
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, true);
  wlr_output_state_init(&state);
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders after the pointer push"
  );
  if (state.buffer != NULL) {
    uint8_t at_pointer[4];
    ok &= fixture_read_display_pixel(fixture, state.buffer, 12, 12, at_pointer)
        && check(at_pointer[0] < 5 && at_pointer[1] < 5, "the pushed pointer draws the cursor effect");
  }
  wlr_output_state_finish(&state);
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&dot->node);
  // At scale 2, normal and rotated, the square sits around the pointer's logical position and the pointer uv
  // marks it inside the square: the transposed point stays unpainted.
  wlr_scene_output_set_cursor_effect(scene_output, marker, &parameters, 2);
  wlr_scene_output_set_effect_pointer(scene_output, 6.9, 2.1, true);
  for (int rotated = 0; rotated < 2; rotated++) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    rendered = render_transformed(fixture, scene_output, 2, transform);
    ok &= check(rendered != NULL, rotated ? "rotated scale-2 frame" : "scale-2 frame");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, transform, 6.9f, 2.1f, pixel)
          && is_colour(pixel, 0, 255, 0, "the pointer's texel is painted");
      ok &= read_logical(fixture, rendered, transform, 6.1f, 2.9f, pixel)
          && is_colour(pixel, 0, 0, 255, "the transposed texel is not");
      ok &= read_logical(fixture, rendered, transform, 2.1f, 6.9f, pixel)
          && is_colour(pixel, 0, 0, 255, "outside the square is untouched");
      wlr_buffer_unlock(rendered);
    }
  }
  // Motion samples use the same logical coordinate system under scale/rotation.
  struct fx_effect_shader* trail = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { for (int i = 0; i < 8; ++i) {"
      " if (i < andromeda_pointer_count && length((uv - andromeda_pointer_history[i].xy) * andromeda_size) < 0.6)"
      " return vec4(0.0, 1.0 - andromeda_pointer_history[i].z, 0.0, 1.0); } return andromeda_sample(uv); }",
      "trail-probe"
  );
  ok &= check(trail != NULL, "motion history shader compiles");
  wlr_scene_output_set_cursor_effect(scene_output, trail, NULL, 1);
  wlr_scene_output_set_effect_time(scene_output, 1000);
  wlr_scene_output_set_effect_pointer(scene_output, 1.25, 2.25, true);
  wlr_scene_output_set_effect_time(scene_output, 1100);
  wlr_scene_output_set_effect_pointer(scene_output, 6.25, 2.25, true);
  ok &= check(wlr_scene_output_cursor_motion_active(scene_output), "motion requests fade frames");
  for (int rotated = 0; rotated < 2; ++rotated) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    rendered = render_transformed(fixture, scene_output, 2, transform);
    ok &= check(rendered != NULL, "motion frame renders");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, transform, 1.25f, 2.25f, pixel)
          && check(
                pixel[1] > 220 && pixel[1] < 240 && pixel[0] < 5, "old position outside current radius receives its age"
          );
      ok &= read_logical(fixture, rendered, transform, 6.25f, 2.25f, pixel)
          && is_colour(pixel, 0, 255, 0, "newest sample remains bright");
      wlr_buffer_unlock(rendered);
    }
  }
  wlr_scene_output_set_effect_time(scene_output, 1400);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "expired history stops requesting frames");
  rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
  if (rendered != NULL) {
    uint8_t pixel[4];
    ok &= read_logical(fixture, rendered, WL_OUTPUT_TRANSFORM_NORMAL, 1.25f, 2.25f, pixel)
        && is_colour(pixel, 0, 0, 255, "expired tail restores backdrop");
    wlr_buffer_unlock(rendered);
  } else {
    ok &= check(false, "cleanup frame renders");
  }
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, true);
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, false);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "hide clears history");
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, true);
  wlr_scene_output_set_effect_pointer(scene_output, -1, 3, true);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "leaving output clears history");
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, true);
  wlr_scene_output_set_cursor_effect(scene_output, marker, NULL, 1);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "program change clears history");
  fx_effect_shader_unref(trail);
  struct fx_effect_shader* long_tail = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { for (int i=0;i<64;++i) { if (i<andromeda_pointer_count &&"
      " length((uv-andromeda_pointer_path[i].xy)*andromeda_size)<0.6) return vec4(0.0,1.0,0.0,1.0); }"
      " return andromeda_sample(uv); }",
      "long-tail"
  );
  ok &= check(long_tail != NULL, "long path compiles");
  wlr_scene_output_set_cursor_effect(scene_output, long_tail, NULL, 1);
  for (unsigned i = 0; i < 40; ++i) {
    wlr_scene_output_set_effect_time(scene_output, 2000 + i * 32);
    wlr_scene_output_set_effect_pointer(scene_output, i == 0 ? 1.25 : 5.25 + (i % 2), 2.25, true);
  }
  ok &= check(wlr_scene_output_cursor_motion_active(scene_output), "long tail survives beyond 300 ms");
  rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(rendered != NULL, "long path renders");
  if (rendered != NULL) {
    uint8_t pixel[4];
    ok &= read_logical(fixture, rendered, WL_OUTPUT_TRANSFORM_NORMAL, 1.25f, 2.25f, pixel)
        && is_colour(pixel, 0, 255, 0, "old path survives forty motion samples");
    wlr_buffer_unlock(rendered);
  }
  wlr_scene_output_set_effect_time(scene_output, 5248);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "long path expires after two seconds");
  wlr_scene_output_set_cursor_effect(scene_output, NULL, NULL, 0);
  fx_effect_shader_unref(long_tail);
  // NULL parameters are zeroed, also when the same program is set again.
  wlr_scene_output_set_screen_effect(scene_output, screen, NULL);
  wlr_scene_output_set_screen_effect(scene_output, screen, NULL);
  wlr_scene_output_set_cursor_effect(scene_output, marker, NULL, 2);
  wlr_scene_output_set_screen_effect(scene_output, NULL, NULL);
  wlr_scene_output_set_cursor_effect(scene_output, NULL, NULL, 0);
  fx_effect_shader_unref(screen);
  fx_effect_shader_unref(cursor);
  fx_effect_shader_unref(marker);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static void persp_project(const float h[9], float u, float v, float* out_x, float* out_y) {
  const float w = h[6] * u + h[7] * v + h[8];
  *out_x = (h[0] * u + h[1] * v + h[2]) / w;
  *out_y = (h[3] * u + h[4] * v + h[5]) / w;
}

static bool persp_unproject(const float h[9], float x, float y, float* out_u, float* out_v) {
  const double c00 = (double)h[4] * h[8] - (double)h[5] * h[7];
  const double c01 = (double)h[5] * h[6] - (double)h[3] * h[8];
  const double c02 = (double)h[3] * h[7] - (double)h[4] * h[6];
  const double det = (double)h[0] * c00 + (double)h[1] * c01 + (double)h[2] * c02;
  if (fabs(det) <= 1e-12) {
    return false;
  }
  const double inv[9] = {
      c00 / det,
      ((double)h[2] * h[7] - (double)h[1] * h[8]) / det,
      ((double)h[1] * h[5] - (double)h[2] * h[4]) / det,
      c01 / det,
      ((double)h[0] * h[8] - (double)h[2] * h[6]) / det,
      ((double)h[2] * h[3] - (double)h[0] * h[5]) / det,
      c02 / det,
      ((double)h[1] * h[6] - (double)h[0] * h[7]) / det,
      ((double)h[0] * h[4] - (double)h[1] * h[3]) / det,
  };
  const double w = inv[6] * x + inv[7] * y + inv[8];
  if (w <= 1e-6) {
    return false;
  }
  *out_u = (float)((inv[0] * x + inv[1] * y + inv[2]) / w);
  *out_v = (float)((inv[3] * x + inv[4] * y + inv[5]) / w);
  return true;
}

static bool render_persp_case(
    struct fixture* fixture, struct wlr_texture* src, const float h[9], float card_size, float corner_r,
    float hairline_w, struct wlr_render_color hairline_col, float border_w, struct wlr_render_color border_col,
    float halo_w, struct wlr_render_color halo_col, struct wlr_render_color clear_col,
    enum wl_output_transform transform, const pixman_region32_t* clip, bool hollow, uint8_t out[128 * 128 * 4]
) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, 128, 128);
  if (!check(target != NULL, "perspective target buffer")) {
    return false;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "perspective render pass")) {
    wlr_buffer_drop(target);
    return false;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.x = 0, .y = 0, .width = 128, .height = 128},
          .color = clear_col,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  struct wlr_render_texture_options base = {
      .texture = src,
      .filter_mode = WLR_SCALE_FILTER_BILINEAR,
      .transform = transform,
      .clip = clip,
      .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
  };
  struct fx_render_perspective_texture_options opts = fx_render_perspective_texture_options_default(&base);
  memcpy(opts.homography, h, sizeof(opts.homography));
  opts.card_width = card_size;
  opts.card_height = card_size;
  opts.corners = (struct fx_corner_fradii){corner_r, corner_r, corner_r, corner_r};
  opts.hairline_width = hairline_w;
  opts.hairline_color = hairline_col;
  opts.border_width = border_w;
  opts.border_color = border_col;
  opts.halo_width = halo_w;
  opts.halo_color = halo_col;
  opts.hollow = hollow;
  fx_render_pass_add_perspective_texture(fx_get_render_pass(pass), &opts);

  bool ok = check(wlr_render_pass_submit(pass), "perspective pass submit");
  ok &= check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, 128 * 4, out), "perspective pixel readback");
  wlr_buffer_drop(target);
  return ok;
}

static int worst_channel_difference(const uint8_t* a, const uint8_t* b, size_t size) {
  int worst = 0;
  for (size_t i = 0; i < size; i++) {
    worst = abs((int)a[i] - (int)b[i]) > worst ? abs((int)a[i] - (int)b[i]) : worst;
  }
  return worst;
}

static bool test_perspective_quad(struct fixture* fixture) {
  static uint8_t src_pixels[64 * 64 * 4];
  for (int y = 0; y < 64; y++) {
    for (int x = 0; x < 64; x++) {
      uint8_t* p = &src_pixels[(y * 64 + x) * 4];
      p[0] = (uint8_t)lroundf(((float)x + 0.5f) / 64.0f * 255.0f);
      p[1] = (uint8_t)lroundf(((float)y + 0.5f) / 64.0f * 255.0f);
      p[2] = 40;
      p[3] = 255;
    }
  }
  struct wlr_texture* src = wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, 64 * 4, 64, 64, src_pixels);
  if (!check(src != NULL, "perspective gradient texture")) {
    return false;
  }

  const float theta = -0.68f;
  const float k = 0.29f * sinf(theta);
  const float cos_t = cosf(theta);
  const float half = 40.0f;
  const float cx = 64.0f;
  const float cy = 64.0f;
  const float H[9] = {
      2.0f * k * cx + 2.0f * half * cos_t, 0.0f, (1.0f - k) * cx - half * cos_t,
      2.0f * k * cy, 2.0f * half, (1.0f - k) * cy - half,
      2.0f * k, 0.0f, 1.0f - k,
  };

  static uint8_t clear_out[128 * 128 * 4];
  static uint8_t ring_out[128 * 128 * 4];
  static uint8_t clip_out[128 * 128 * 4];
  static uint8_t rot_out[128 * 128 * 4];

  const struct wlr_render_color kNoColor = {0};
  const struct wlr_render_color kTransparent = {0, 0, 0, 0};
  const struct wlr_render_color kBlack = {0, 0, 0, 1};
  const struct wlr_render_color kMagenta = {1, 0, 1, 1};
  const struct wlr_render_color kRed = {1, 0, 0, 1};
  const struct wlr_render_color kCyan = {0, 1, 1, 1};
  const struct wlr_render_color kGreen = {0, 1, 0, 1};

  bool ok = render_persp_case(
      fixture, src, H, 80.0f, 14.0f, 0.0f, kNoColor, 0.0f, kNoColor, 0.0f, kNoColor, kTransparent,
      WL_OUTPUT_TRANSFORM_NORMAL, NULL, false, clear_out
  );

  // True 1/w perspective interpolation across both quad triangles: check multiple points against H^{-1}.
  static const float kProbes[][2] = {{0.22f, 0.25f}, {0.50f, 0.20f}, {0.50f, 0.50f}, {0.50f, 0.80f}, {0.80f, 0.72f}};
  for (size_t i = 0; ok && i < sizeof(kProbes) / sizeof(kProbes[0]); i++) {
    float sx, sy, eu, ev;
    persp_project(H, kProbes[i][0], kProbes[i][1], &sx, &sy);
    const int px = (int)floorf(sx);
    const int py = (int)floorf(sy);
    ok &= check(persp_unproject(H, (float)px + 0.5f, (float)py + 0.5f, &eu, &ev), "unproject sample pixel");
    const uint8_t* p = &clear_out[(py * 128 + px) * 4];
    const int err_r = abs((int)p[0] - (int)lroundf(eu * 255.0f));
    const int err_g = abs((int)p[1] - (int)lroundf(ev * 255.0f));
    ok &= check(err_r <= 4 && err_g <= 4 && p[3] == 255, "1/w perspective UV matches exact inverse homography");
  }
  // At screen center (64, 64), affine interpolation would read u ≈ 0.41 (R ≈ 104), while 1/w reads u ≈ 0.506 (R ≈ 129).
  ok &= check(clear_out[(64 * 128 + 64) * 4 + 0] >= 123, "screen center avoids affine shearing");

  // Card-local rounded corners clear pixels inside the unrounded quad corner.
  float corner_x, corner_y;
  persp_project(H, 0.02f, 0.02f, &corner_x, &corner_y);
  ok &= check(clear_out[((int)floorf(corner_y) * 128 + (int)floorf(corner_x)) * 4 + 3] == 0,
              "card-local rounded corner cuts out corner");

  // Derivative AA along the tilted left edge around row y = 64 produces fractional coverage.
  bool saw_aa = false;
  for (int x = 34; x < 44; x++) {
    const uint8_t a = clear_out[(64 * 128 + x) * 4 + 3];
    if (a > 0 && a < 255) {
      saw_aa = true;
      break;
    }
  }
  ok &= check(saw_aa, "tilted edge shows smooth derivative antialiasing");

  // Outward concentric border (cyan) + inward hairline (red) over opaque black.
  ok &= render_persp_case(
      fixture, src, H, 80.0f, 14.0f, 3.0f, kRed, 4.0f, kCyan, 3.0f, kGreen, kBlack, WL_OUTPUT_TRANSFORM_NORMAL, NULL,
      false, ring_out
  );
  float bx, by, hx, hy, ox, oy, gx, gy;
  persp_project(H, -5.5f / 80.0f, 0.5f, &gx, &gy);
  persp_project(H, -2.0f / 80.0f, 0.5f, &bx, &by);
  persp_project(H, 1.5f / 80.0f, 0.5f, &hx, &hy);
  persp_project(H, -10.0f / 80.0f, 0.5f, &ox, &oy);
  const uint8_t* pb = &ring_out[((int)floorf(by) * 128 + (int)floorf(bx)) * 4];
  const uint8_t* ph = &ring_out[((int)floorf(hy) * 128 + (int)floorf(hx)) * 4];
  const uint8_t* po = &ring_out[((int)floorf(oy) * 128 + (int)floorf(ox)) * 4];
  ok &= check(pb[0] < 30 && pb[1] > 210 && pb[2] > 210, "outward border draws outside card edge");
  ok &= check(ph[0] > 210 && ph[1] < 30 && ph[2] < 30, "inward hairline draws inside card edge");
  ok &= check(po[0] == 0 && po[1] == 0 && po[2] == 0, "backdrop outside padded border stays untouched");
  const uint8_t* pg = &ring_out[((int)floorf(gy) * 128 + (int)floorf(gx)) * 4];
  ok &= check(pg[0] < 30 && pg[1] > 210 && pg[2] < 30, "halo draws in a band outside the border");

  // Scissored partial damage confines draws to clip rects while keeping 1/w exact across clips.
  pixman_region32_t clip;
  pixman_region32_init_rect(&clip, 24, 24, 44, 34);
  pixman_region32_union_rect(&clip, &clip, 64, 68, 44, 36);
  ok &= render_persp_case(
      fixture, src, H, 80.0f, 14.0f, 0.0f, kNoColor, 0.0f, kNoColor, 0.0f, kNoColor, kMagenta,
      WL_OUTPUT_TRANSFORM_NORMAL, &clip, false, clip_out
  );
  pixman_region32_fini(&clip);
  float unclipped_x, unclipped_y, in_a_x, in_a_y, in_b_x, in_b_y;
  persp_project(H, 0.25f, 0.80f, &unclipped_x, &unclipped_y);
  persp_project(H, 0.35f, 0.30f, &in_a_x, &in_a_y);
  persp_project(H, 0.78f, 0.82f, &in_b_x, &in_b_y);
  const uint8_t* pu = &clip_out[((int)floorf(unclipped_y) * 128 + (int)floorf(unclipped_x)) * 4];
  ok &= check(pu[0] == 255 && pu[1] == 0 && pu[2] == 255 && pu[3] == 255,
              "pixels outside scissored damage clip remain untouched");
  const int ax = (int)floorf(in_a_x), ay = (int)floorf(in_a_y);
  const int bx_c = (int)floorf(in_b_x), by_c = (int)floorf(in_b_y);
  ok &= check(
      abs((int)clip_out[(ay * 128 + ax) * 4 + 0] - (int)clear_out[(ay * 128 + ax) * 4 + 0]) <= 1
          && abs((int)clip_out[(by_c * 128 + bx_c) * 4 + 0] - (int)clear_out[(by_c * 128 + bx_c) * 4 + 0]) <= 1,
      "clipped fragments match full-quad 1/w projection"
  );

  // An opaque texture draws its body apart from its rim, and it looks like the one quad of a texture with alpha.
  static uint8_t split_out[128 * 128 * 4];
  struct wlr_texture* opaque =
      wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_XBGR8888, 64 * 4, 64, 64, src_pixels);
  if (check(opaque != NULL, "opaque perspective texture")) {
    ok &= render_persp_case(
        fixture, opaque, H, 80.0f, 14.0f, 0.0f, kNoColor, 0.0f, kNoColor, 0.0f, kNoColor, kTransparent,
        WL_OUTPUT_TRANSFORM_NORMAL, NULL, false, split_out
    );
    ok &= check(worst_channel_difference(split_out, clear_out, sizeof(clear_out)) <= 2,
                "an opaque card's body meets its rim without a seam");
    ok &= render_persp_case(
        fixture, opaque, H, 80.0f, 14.0f, 3.0f, kRed, 4.0f, kCyan, 3.0f, kGreen, kBlack, WL_OUTPUT_TRANSFORM_NORMAL,
        NULL, false, split_out
    );
    ok &= check(worst_channel_difference(split_out, ring_out, sizeof(ring_out)) <= 2,
                "an opaque card keeps its hairline, border and halo");
    wlr_texture_destroy(opaque);
  } else {
    ok = false;
  }

  // The box reported as solid hides what lies under it.
  struct wlr_box solid;
  ok &= check(fx_perspective_solid_box(H, 80.0f, 80.0f, 14.0f, &solid), "a tilted card has a solid box");
  bool covered = solid.width >= 24 && solid.height >= 32;
  for (int y = solid.y; covered && y < solid.y + solid.height; y++) {
    for (int x = solid.x; x < solid.x + solid.width; x++) {
      covered = covered && clear_out[(y * 128 + x) * 4 + 3] == 255;
    }
  }
  ok &= check(covered, "every pixel of the solid box is opaque");

  // A hollow card draws the edge a clear texture would, and leaves its inside alone.
  static const uint8_t clear_pixel[4] = {0, 0, 0, 0};
  static uint8_t clear_ring_out[128 * 128 * 4];
  struct wlr_texture* clear = wlr_texture_from_pixels(fixture->renderer, DRM_FORMAT_ABGR8888, 4, 1, 1, clear_pixel);
  if (check(clear != NULL, "clear perspective texture")) {
    for (int hollow = 0; hollow < 2; hollow++) {
      ok &= render_persp_case(
          fixture, clear, H, 80.0f, 14.0f, 3.0f, kRed, 4.0f, kCyan, 3.0f, kGreen, kMagenta, WL_OUTPUT_TRANSFORM_NORMAL,
          NULL, hollow == 1, hollow == 1 ? split_out : clear_ring_out
      );
    }
    ok &= check(worst_channel_difference(split_out, clear_ring_out, sizeof(clear_ring_out)) <= 2,
                "a hollow card looks like one with a clear texture");
    wlr_texture_destroy(clear);
  } else {
    ok = false;
  }

  // 90-degree source transform swaps U/V gradients via tex_proj and clamped sample_bounds.
  ok &= render_persp_case(
      fixture, src, H, 80.0f, 14.0f, 0.0f, kNoColor, 0.0f, kNoColor, 0.0f, kNoColor, kTransparent,
      WL_OUTPUT_TRANSFORM_90, NULL, false, rot_out
  );
  float rx, ry, ru, rv;
  persp_project(H, 0.25f, 0.70f, &rx, &ry);
  const int rpx = (int)floorf(rx), rpy = (int)floorf(ry);
  ok &= check(persp_unproject(H, (float)rpx + 0.5f, (float)rpy + 0.5f, &ru, &rv), "unproject rotated sample");
  const uint8_t* pr = &rot_out[(rpy * 128 + rpx) * 4];
  ok &= check(abs((int)pr[0] - (int)lroundf((1.0f - rv) * 255.0f)) <= 5
                  && abs((int)pr[1] - (int)lroundf(ru * 255.0f)) <= 5,
              "90-degree transform maps U/V across tilted quad");

  wlr_texture_destroy(src);
  return ok;
}

// Draws one of the two shadows on a clear target.
static bool render_shadow(
    struct fixture* fixture, const struct fx_render_perspective_shadow_options* tilted,
    const struct fx_render_box_shadow_options* flat, bool cached, uint8_t out[256 * 256 * 4]
) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, 256, 256);
  if (!check(target != NULL, "shadow target buffer")) {
    return false;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "shadow render pass")) {
    wlr_buffer_drop(target);
    return false;
  }
  // Without the effect buffers the shadow has no mask and the shader integrates it.
  bool ok = !cached || check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "shadow buffers");
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.x = 0, .y = 0, .width = 256, .height = 256},
          .color = {0, 0, 0, 0},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  if (tilted != NULL) {
    fx_render_pass_add_perspective_box_shadow(fx_get_render_pass(pass), tilted);
  } else {
    fx_render_pass_add_box_shadow(fx_get_render_pass(pass), flat);
  }
  ok &= check(wlr_render_pass_submit(pass), "shadow pass submit");
  ok &= check(read_buffer(fixture, target, DRM_FORMAT_ABGR8888, 256 * 4, out), "shadow readback");
  wlr_buffer_drop(target);
  return ok;
}

static bool render_persp_shadow(
    struct fixture* fixture, const float h[9], float card_width, float card_height, float radius, float sigma,
    float offset_y, bool cached, float alpha, uint8_t out[256 * 256 * 4]
) {
  struct fx_render_perspective_shadow_options shadow = {
      .card_width = card_width,
      .card_height = card_height,
      .offset_y = offset_y,
      .corner_radius = radius,
      .blur_sigma = sigma,
      .color = {0.0f, 0.0f, 0.0f, alpha},
  };
  memcpy(shadow.homography, h, sizeof(shadow.homography));
  return render_shadow(fixture, &shadow, NULL, cached, out);
}

static int filled_shadow_slots(struct fixture* fixture) {
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  int filled = 0;
  for (size_t i = 0; fbos != NULL && i < sizeof(fbos->shadows) / sizeof(fbos->shadows[0]); i++) {
    filled += fbos->shadows[i].filled;
  }
  return filled;
}

// A shadow read from its mask matches the integral for every shape a window, bar, tile or tooltip has, and windows of
// different sizes read the same mask.
static bool test_box_shadow_bake(struct fixture* fixture) {
  static const struct {
    int width, height, radius; // of the caster
    float blur;
  } shapes[] = {
      {150, 120, 27, 12.0f}, {180, 160, 18, 12.0f}, // windows: contact shadow
      {150, 130, 27, 48.0f}, {120, 120, 0, 48.0f},  // key shadow, square corners
      {160, 48, 24, 48.0f},  {48, 160, 12, 48.0f},  // bar, side dock
      {40, 40, 20, 3.0f},    {60, 30, 6, 32.0f},    // knob, tooltip
  };
  static uint8_t direct[256 * 256 * 4];
  static uint8_t baked[256 * 256 * 4];
  bool ok = true;
  for (size_t i = 0; ok && i < sizeof(shapes) / sizeof(shapes[0]); i++) {
    const int inset = (int)shapes[i].blur;
    const int width = shapes[i].width + 2 * inset;
    const int height = shapes[i].height + 2 * inset;
    const struct wlr_box box = {(256 - width) / 2, (256 - height) / 2, width, height};
    const float radius = (float)shapes[i].radius;
    const struct fx_render_box_shadow_options shadow = {
        .box = box,
        .clipped_region =
            {
                .area = {box.x + inset, box.y + inset - inset / 3, shapes[i].width, shapes[i].height},
                .corners = {radius, radius, radius, radius},
            },
        .blur_sigma = shapes[i].blur,
        .corner_radius = shapes[i].radius,
        .color = {0.0f, 0.0f, 0.0f, 0.5f},
    };
    ok &= render_shadow(fixture, NULL, &shadow, false, direct);
    // A mask that is not much smaller than the shadow is drawn once its shape repeats.
    const int before = filled_shadow_slots(fixture);
    for (int pass = 0; pass < 2; pass++) {
      ok &= render_shadow(fixture, NULL, &shadow, true, baked);
    }
    ok &= check(filled_shadow_slots(fixture) == before + 1, "a new shape fills one shadow mask");
    int drawn = 0;
    int worst = 0;
    for (int p = 0; ok && p < 256 * 256; p++) {
      const int off = abs((int)direct[p * 4 + 3] - (int)baked[p * 4 + 3]);
      drawn += direct[p * 4 + 3] > 8;
      worst = off > worst ? off : worst;
    }
    if (worst > 1 || drawn < 200) {
      fprintf(stderr, "shape %zu: off by %d, %d px drawn\n", i, worst, drawn);
    }
    ok &= check(drawn >= 200, "the direct shadow is drawn around the box");
    ok &= check(worst <= 1, "the baked shadow matches the integral");
  }

  const int before = filled_shadow_slots(fixture);
  for (int size = 130; ok && size <= 190; size += 20) {
    const struct fx_render_box_shadow_options shadow = {
        .box = {4, 4, size + 24, size + 34},
        .blur_sigma = 12.0f,
        .corner_radius = 27,
        .color = {0.0f, 0.0f, 0.0f, 0.5f},
    };
    ok &= render_shadow(fixture, NULL, &shadow, true, baked);
  }
  ok &= check(filled_shadow_slots(fixture) == before, "windows of every size share a mask");
  return ok;
}

// The baked shadow of a card matches the integral the shader takes without its mask, on a card much wider than its
// slices and tilted in perspective.
static bool test_perspective_shadow_bake(struct fixture* fixture) {
  const float theta = -0.5f;
  const float k = 0.2f * sinf(theta);
  const float cos_t = cosf(theta);
  const float half_x = 80.0f;
  const float half_y = 50.0f;
  const float c = 128.0f;
  const float H[9] = {
      2.0f * k * c + 2.0f * half_x * cos_t, 0.0f, (1.0f - k) * c - half_x * cos_t,
      2.0f * k * c, 2.0f * half_y, (1.0f - k) * c - half_y,
      2.0f * k, 0.0f, 1.0f - k,
  };
  static uint8_t direct[256 * 256 * 4];
  static uint8_t filled[256 * 256 * 4];
  static uint8_t baked[256 * 256 * 4];

  bool ok = render_persp_shadow(fixture, H, 200.0f, 125.0f, 8.0f, 4.0f, 6.0f, false, 0.6f, direct);
  ok &= check(filled_shadow_slots(fixture) == 0, "the shadow without the cache bakes nothing");
  ok &= render_persp_shadow(fixture, H, 200.0f, 125.0f, 8.0f, 4.0f, 6.0f, true, 0.6f, filled);
  ok &= check(filled_shadow_slots(fixture) == 1, "the first use fills a shadow mask");
  ok &= render_persp_shadow(fixture, H, 200.0f, 125.0f, 8.0f, 4.0f, 6.0f, true, 0.6f, baked);

  int drawn = 0;
  int worst_filled = 0;
  int worst_baked = 0;
  for (int i = 0; ok && i < 256 * 256; i++) {
    const int a = direct[i * 4 + 3];
    drawn += a > 8;
    worst_filled = abs(a - (int)filled[i * 4 + 3]) > worst_filled ? abs(a - (int)filled[i * 4 + 3]) : worst_filled;
    worst_baked = abs(a - (int)baked[i * 4 + 3]) > worst_baked ? abs(a - (int)baked[i * 4 + 3]) : worst_baked;
  }
  ok &= check(drawn > 800, "the direct shadow is drawn around the card");
  ok &= check(worst_filled <= 2, "the shadow drawn as it is baked matches the integral");
  ok &= check(worst_baked <= 2, "the baked shadow matches the integral");

  // The deck's open and close grow the radius every frame: 41 radii from 6 to 8 at sigma 4 walk 9 masks a quarter texel
  // apart, and every later pass hits.
  for (int i = 0; ok && i <= 40; i++) {
    ok &= render_persp_shadow(fixture, H, 200.0f, 125.0f, 6.0f + 0.05f * (float)i, 4.0f, 6.0f, true, 0.6f, baked);
  }
  ok &= check(filled_shadow_slots(fixture) == 9, "a sweep of radii bakes one mask per step, once");

  // A shadow under half an 8-bit step is not drawn, so it bakes no mask for a radius nothing else uses.
  ok &= render_persp_shadow(fixture, H, 200.0f, 125.0f, 11.0f, 4.0f, 6.0f, true, 0.001f, baked);
  ok &= check(filled_shadow_slots(fixture) == 9, "a shadow too faint to show bakes nothing");
  return ok;
}

// A perspective card in a scene lands where the logical layout puts it on every output transform: its four
// quadrants keep their orientation and nothing it draws leaves the node bounds that damage follows.
static bool test_perspective_output_transforms(struct fixture* fixture) {
  static const enum wl_output_transform transforms[] = {
      WL_OUTPUT_TRANSFORM_NORMAL,     WL_OUTPUT_TRANSFORM_90,         WL_OUTPUT_TRANSFORM_180,
      WL_OUTPUT_TRANSFORM_270,        WL_OUTPUT_TRANSFORM_FLIPPED,    WL_OUTPUT_TRANSFORM_FLIPPED_90,
      WL_OUTPUT_TRANSFORM_FLIPPED_180, WL_OUTPUT_TRANSFORM_FLIPPED_270,
  };
  static const char* const names[] = {"normal", "90", "180", "270", "flipped", "flipped-90", "flipped-180", "flipped-270"};

  struct wlr_buffer* content = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, 8, 4);
  struct wlr_render_pass* pass =
      content != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, content, NULL) : NULL;
  if (!check(pass != NULL, "perspective quadrant source")) {
    if (content != NULL) {
      wlr_buffer_drop(content);
    }
    return false;
  }
  static const struct wlr_render_color quadrant_colours[4] = {
      {1, 0, 0, 1}, {0, 1, 0, 1}, {1, 1, 0, 1}, {1, 1, 1, 1}
  };
  for (int quadrant = 0; quadrant < 4; quadrant++) {
    wlr_render_pass_add_rect(
        pass,
        &(struct wlr_render_rect_options){
            .box = {.x = (quadrant % 2) * 4, .y = (quadrant / 2) * 2, .width = 4, .height = 2},
            .color = quadrant_colours[quadrant],
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
        }
    );
  }
  bool ok = check(wlr_render_pass_submit(pass), "perspective quadrant source submit");

  // An untilted 12x6 card at (2,5): quadrants are 6x3 logical pixels.
  struct wlr_scene_buffer_perspective perspective = {
      .homography = {12, 0, 2, 0, 6, 5, 0, 0, 1},
      .card_width = 12,
      .card_height = 6,
  };
  static const int probes[4][2] = {{4, 6}, {11, 6}, {4, 9}, {11, 9}};
  static const char* const quadrant_names[4] = {"top left", "top right", "bottom left", "bottom right"};
  const float blue[4] = {0, 0, 1, 1};
  for (size_t t = 0; ok && t < sizeof(transforms) / sizeof(transforms[0]); t++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
    struct wlr_scene_buffer* card = wlr_scene_buffer_create(&scene->tree, content);
    ok &= check(wlr_scene_buffer_set_perspective(card, &perspective), "perspective card accepted");
    struct wlr_buffer* rendered = render_transformed(fixture, scene_output, 1, transforms[t]);
    ok &= check(rendered != NULL, names[t]);
    if (rendered != NULL) {
      char message[96];
      for (int quadrant = 0; quadrant < 4; quadrant++) {
        struct wlr_box box = {.x = probes[quadrant][0], .y = probes[quadrant][1], .width = 1, .height = 1};
        wlr_box_transform(&box, &box, wlr_output_transform_invert(transforms[t]), TEST_WIDTH, TEST_HEIGHT);
        uint8_t pixel[4];
        snprintf(message, sizeof(message), "%s output: the card's %s quadrant keeps its place", names[t], quadrant_names[quadrant]);
        ok &= fixture_read_pixel(fixture, rendered, box.x, box.y, pixel)
            && is_colour(
                pixel, (int)(quadrant_colours[quadrant].r * 255), (int)(quadrant_colours[quadrant].g * 255),
                (int)(quadrant_colours[quadrant].b * 255), message
            );
      }
      int outside = 0;
      for (int y = 0; y < TEST_HEIGHT; y++) {
        for (int x = 0; x < TEST_WIDTH; x++) {
          struct wlr_box box = {.x = x, .y = y, .width = 1, .height = 1};
          wlr_box_transform(&box, &box, wlr_output_transform_invert(transforms[t]), TEST_WIDTH, TEST_HEIGHT);
          uint8_t pixel[4];
          ok &= fixture_read_pixel(fixture, rendered, box.x, box.y, pixel);
          const bool background = pixel[2] == 0 && pixel[1] == 0 && pixel[0] == 255;
          const bool in_bounds = x >= card->node.x && x < card->node.x + card->dst_width && y >= card->node.y
              && y < card->node.y + card->dst_height;
          if (!background && !in_bounds) {
            outside++;
          }
        }
      }
      snprintf(message, sizeof(message), "%s output: the card draws only inside its damage bounds", names[t]);
      ok &= check(outside == 0, message);
      wlr_buffer_unlock(rendered);
    }
    wlr_scene_node_destroy(&scene->tree.node);
  }
  wlr_buffer_drop(content);
  return ok;
}

#include "workspace_reveal.h"

int main(int argc, char* argv[]) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s CASE\n", argv[0]);
    return EXIT_FAILURE;
  }
  struct fixture fixture;
  if (!fixture_init(&fixture)) {
    return fixture_unavailable(&fixture);
  }
  bool ok;
  if (strcmp(argv[1], "workspace-reveal") == 0) {
    ok = test_workspace_reveal(&fixture);
    ok &= test_workspace_pair(&fixture);
  } else if (strcmp(argv[1], "kinds") == 0) {
    ok = test_kinds(&fixture);
  } else if (strcmp(argv[1], "reads") == 0) {
    ok = test_reads(&fixture);
  } else if (strcmp(argv[1], "uniforms") == 0) {
    ok = test_uniforms(&fixture);
  } else if (strcmp(argv[1], "long-running-trig") == 0) {
    ok = test_long_running_trig(&fixture);
  } else if (strcmp(argv[1], "expand") == 0) {
    ok = test_expand(&fixture);
    ok &= test_expand_feedback(&fixture);
  } else if (strcmp(argv[1], "renderer-destroy") == 0) {
    ok = test_renderer_destroy(&fixture);
  } else if (strcmp(argv[1], "persistent-scene") == 0) {
    ok = test_persistent_scene(&fixture);
  } else if (strcmp(argv[1], "occlusion") == 0) {
    ok = test_occlusion(&fixture);
  } else if (strcmp(argv[1], "background-clear") == 0) {
    ok = test_background_clear(&fixture);
  } else if (strcmp(argv[1], "damage-confinement") == 0) {
    ok = test_damage_confinement(&fixture);
  } else if (strcmp(argv[1], "whole-box-invalidation") == 0) {
    ok = test_whole_box_invalidation(&fixture);
  } else if (strcmp(argv[1], "transient-policy") == 0) {
    ok = test_transient_policy(&fixture);
  } else if (strcmp(argv[1], "margin-damage") == 0) {
    ok = test_margin_damage(&fixture);
  } else if (strcmp(argv[1], "effect-bounds") == 0) {
    ok = test_effect_bounds(&fixture);
  } else if (strcmp(argv[1], "move-margin-damage") == 0) {
    ok = test_move_margin_damage(&fixture);
  } else if (strcmp(argv[1], "offscreen-margin") == 0) {
    ok = test_offscreen_margin(&fixture);
  } else if (strcmp(argv[1], "border-geometry") == 0) {
    ok = test_border_geometry(&fixture);
  } else if (strcmp(argv[1], "border-geometry-tree") == 0) {
    ok = test_border_geometry_tree(&fixture);
  } else if (strcmp(argv[1], "border-light") == 0) {
    ok = test_border_light(&fixture);
  } else if (strcmp(argv[1], "border-light-hdr-low-alpha") == 0) {
    ok = test_border_light_hdr_low_alpha(&fixture);
  } else if (strcmp(argv[1], "border-light-lifecycle") == 0) {
    ok = test_border_light_lifecycle(&fixture);
  } else if (strcmp(argv[1], "border-light-motion") == 0) {
    ok = test_border_light_motion(&fixture);
  } else if (strcmp(argv[1], "visible-in-box") == 0) {
    ok = test_visible_in_box(&fixture);
  } else if (strcmp(argv[1], "in-place") == 0) {
    ok = test_in_place(&fixture);
  } else if (strcmp(argv[1], "damage-expansion") == 0) {
    ok = test_damage_expansion(&fixture);
  } else if (strcmp(argv[1], "damage-behind-built-frame") == 0) {
    ok = test_damage_behind_built_frame(&fixture);
  } else if (strcmp(argv[1], "capture-exclusion") == 0) {
    ok = test_capture_exclusion(&fixture);
  } else if (strcmp(argv[1], "capture-policy") == 0) {
    ok = test_capture_policy(&fixture);
  } else if (strcmp(argv[1], "capture-policy-encoding") == 0) {
    ok = test_capture_policy_encoding(&fixture);
  } else if (strcmp(argv[1], "capture-feedback") == 0) {
    ok = test_capture_feedback(&fixture);
  } else if (strcmp(argv[1], "in-place-feedback") == 0) {
    ok = test_in_place_feedback(&fixture);
  } else if (strcmp(argv[1], "capture-composition") == 0) {
    ok = test_capture_composition(&fixture);
  } else if (strcmp(argv[1], "in-place-shape") == 0) {
    ok = test_in_place_shape(&fixture);
  } else if (strcmp(argv[1], "backdrop-probe") == 0) {
    ok = test_backdrop_probe(&fixture);
  } else if (strcmp(argv[1], "backdrop-probe-no-native-fence") == 0) {
    ok = test_backdrop_probe_no_native_fence(&fixture);
  } else if (strcmp(argv[1], "backdrop-probe-frame") == 0) {
    ok = test_backdrop_probe_frame(&fixture);
  } else if (strcmp(argv[1], "backdrop-probe-batch") == 0) {
    ok = test_backdrop_probe_batch(&fixture);
  } else if (strcmp(argv[1], "faded-blur") == 0) {
    ok = test_faded_blur(&fixture);
  } else if (strcmp(argv[1], "shared-blur") == 0) {
    ok = test_shared_blur(&fixture);
  } else if (strcmp(argv[1], "buffer-tint") == 0) {
    ok = test_buffer_tint(&fixture);
  } else if (strcmp(argv[1], "buffer-exact-box") == 0) {
    ok = test_buffer_exact_box(&fixture);
  } else if (strcmp(argv[1], "blur-tint-fold") == 0) {
    ok = test_blur_tint_fold(&fixture);
  } else if (strcmp(argv[1], "blur-source-model") == 0) {
    ok = test_blur_source_model(&fixture);
  } else if (strcmp(argv[1], "glass-beside-window") == 0) {
    ok = test_glass_beside_window(&fixture);
  } else if (strcmp(argv[1], "scene-hit-serial") == 0) {
    ok = test_scene_hit_serial(&fixture);
    ok = test_output_layout_serial(&fixture) && ok;
  } else if (strcmp(argv[1], "blur-strength-model") == 0) {
    ok = test_blur_strength_model(&fixture);
  } else if (strcmp(argv[1], "blur-covered-node") == 0) {
    ok = test_blur_covered_node(&fixture);
  } else if (strcmp(argv[1], "blur-covered-live") == 0) {
    ok = test_blur_covered_live(&fixture);
  } else if (strcmp(argv[1], "blur-settle") == 0) {
    ok = test_blur_settle(&fixture);
  } else if (strcmp(argv[1], "planes-model") == 0) {
    ok = test_planes_model(&fixture);
  } else if (strcmp(argv[1], "planes-filter") == 0) {
    ok = test_planes_filter(&fixture);
  } else if (strcmp(argv[1], "blur-source-content") == 0) {
    ok = test_blur_source_content(&fixture);
  } else if (strcmp(argv[1], "blur-source-copy-failure") == 0) {
    ok = test_blur_source_copy_failure(&fixture);
  } else if (strcmp(argv[1], "frame-buffers-restore") == 0) {
    ok = test_frame_buffers_restore(&fixture);
  } else if (strcmp(argv[1], "blur-strength-trim") == 0) {
    ok = test_blur_strength_trim(&fixture);
  } else if (strcmp(argv[1], "blur-probe-grade") == 0) {
    ok = test_blur_probe_grade(&fixture);
  } else if (strcmp(argv[1], "blur-strength-partial") == 0) {
    ok = test_blur_strength_partial(&fixture);
  } else if (strcmp(argv[1], "blur-backdrop-damage") == 0) {
    ok = test_blur_backdrop_damage(&fixture);
  } else if (strcmp(argv[1], "blur-fade-source") == 0) {
    ok = test_blur_fade_source(&fixture);
  } else if (strcmp(argv[1], "corner-split") == 0) {
    ok = test_corner_split(&fixture);
  } else if (strcmp(argv[1], "glass-split") == 0) {
    ok = test_glass_split(&fixture);
  } else if (strcmp(argv[1], "popup-blur-exact-corners") == 0) {
    ok = test_popup_blur_exact_corners(&fixture);
  } else if (strcmp(argv[1], "glass-exact-whole-pixels") == 0) {
    ok = test_glass_exact_whole_pixels(&fixture);
  } else if (strcmp(argv[1], "glass-exact-fills-half-pixel-node") == 0) {
    ok = test_glass_exact_fills_half_pixel_node(&fixture);
  } else if (strcmp(argv[1], "glass-pointer-light-strength") == 0) {
    ok = test_glass_pointer_light_strength(&fixture);
  } else if (strcmp(argv[1], "glass-rotated") == 0) {
    ok = test_glass_rotated(&fixture);
  } else if (strcmp(argv[1], "glass-flare-across") == 0) {
    ok = test_glass_flare_across(&fixture);
  } else if (strcmp(argv[1], "glass-rotated-probe") == 0) {
    ok = test_glass_rotated_probe(&fixture);
  } else if (strcmp(argv[1], "glass-turned-output-probe") == 0) {
    ok = test_glass_turned_output_probe(&fixture);
  } else if (strcmp(argv[1], "perspective-quad") == 0) {
    ok = test_perspective_quad(&fixture);
    ok &= test_perspective_output_transforms(&fixture);
  } else if (strcmp(argv[1], "perspective-shadow") == 0) {
    ok = test_perspective_shadow_bake(&fixture);
  } else if (strcmp(argv[1], "box-shadow") == 0) {
    ok = test_box_shadow_bake(&fixture);
  } else if (strcmp(argv[1], "glass-with-content") == 0) {
    ok = test_glass_with_content(&fixture);
  } else if (strcmp(argv[1], "glass-joins-window") == 0) {
    ok = test_glass_joins_window(&fixture);
  } else if (strcmp(argv[1], "blur-settle-covered") == 0) {
    ok = test_blur_settle_covered(&fixture);
  } else if (strcmp(argv[1], "glass-split-full-corners") == 0) {
    ok = test_glass_split_full_corners(&fixture);
  } else if (strcmp(argv[1], "glass-role-tone") == 0) {
    ok = test_glass_role_tone(&fixture);
  } else if (strcmp(argv[1], "glass-role-edge") == 0) {
    ok = test_glass_role_edge(&fixture);
  } else if (strcmp(argv[1], "glass-role-appear") == 0) {
    ok = test_glass_role_appear(&fixture);
  } else if (strcmp(argv[1], "glass-role-partial") == 0) {
    ok = test_glass_role_partial(&fixture);
  } else if (strcmp(argv[1], "glass-role-partial-flat") == 0) {
    ok = test_glass_role_partial_flat(&fixture);
  } else if (strcmp(argv[1], "glass-outline-map") == 0) {
    ok = test_glass_outline_map(&fixture);
  } else if (strcmp(argv[1], "glass-outline-map-life") == 0) {
    ok = test_glass_outline_map_life(&fixture);
  } else if (strcmp(argv[1], "plane-picture-kept") == 0) {
    ok = test_plane_picture_kept(&fixture);
  } else if (strcmp(argv[1], "blur-output-scale") == 0) {
    ok = test_blur_output_scale(&fixture);
  } else if (strcmp(argv[1], "audio-spectrum") == 0) {
    ok = test_audio_spectrum(&fixture);
  } else if (strcmp(argv[1], "output-effects") == 0) {
    ok = test_output_effects(&fixture);
    ok &= test_audio_inputs(&fixture);
  } else {
    fprintf(stderr, "unknown case: %s\n", argv[1]);
    ok = false;
  }
  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
