#include "ui/files/photo_shader.h"

#include "render/programs/smooth_corner_glsl.h"
#include "render/scene/texture_shader_node.h"

#include <algorithm>
#include <array>
#include <format>
#include <string>

using photo_edit::Grade;

namespace {
  constexpr std::string_view kFragment = R"(
#extension GL_OES_standard_derivatives : require
precision highp float;
uniform sampler2D u_texture;
uniform float u_opacity;
uniform float u_width;
uniform float u_height;
uniform float u_radius;
uniform float u_aspect;
uniform float u_sweep;
uniform float u_inset;
uniform float u_brightness;
uniform float u_contrast;
uniform float u_highlights;
uniform float u_shadows;
uniform float u_warmth;
uniform float u_tint;
uniform float u_color;
uniform float u_look_brightness;
uniform float u_look_contrast;
uniform float u_look_highlights;
uniform float u_look_shadows;
uniform float u_look_warmth;
uniform float u_look_tint;
uniform float u_look_color;
uniform float u_look_fade;
uniform float u_strength;
uniform sampler2D u_beyond;
uniform float u_top;
// @parts_uniforms
varying vec2 v_texcoord;

// @smooth_corner

// No tanh in GLSL ES 1.0.
vec3 bent(vec3 x) {
  vec3 e = exp(2.0 * x);
  return (e - 1.0) / (e + 1.0);
}

vec3 pulled(vec3 v, float by) {
  vec3 rest = 1.0 - v;
  return v + (by > 0.0 ? 2.2 : 1.0) * by * v * rest * rest * rest;
}

vec3 graded(vec3 v, float brightness, float contrast, float highlights, float shadows, float warmth, float tint, float color, float fade) {
  float middle = exp2(-1.1 * brightness);
  vec3 power = middle * vec3(1.0 - 0.25 * warmth - 0.06 * tint, 1.0 - 0.03 * warmth + 0.16 * tint, 1.0 + 0.3 * warmth - 0.06 * tint);
  v = pow(max(v, vec3(1e-5)), power); // 0 to a power is undefined on some drivers
  v = pulled(v, shadows);
  v = 1.0 - pulled(1.0 - v, -highlights);
  if (contrast > 0.0) {
    v = 0.5 + 0.5 * bent(4.0 * contrast * (v - 0.5)) / bent(vec3(2.0 * contrast));
  } else {
    v = 0.5 + (v - 0.5) * (1.0 + 0.5 * contrast);
  }
  v = fade + v * (1.0 - fade);
  float grey = dot(v, vec3(0.299, 0.587, 0.114));
  return clamp(grey + (v - grey) * (1.0 + color), 0.0, 1.0);
}

// What a light brings back of the values past white: photo_edit::recovered.
float recovered(float brightness, float highlights) {
  return clamp(max(0.0, -highlights) + 0.7 * max(0.0, -brightness), 0.0, 1.0);
}

// photo_edit.cpp has the same, step for step.
vec3 reached(vec3 shown, vec4 beyond, float back) {
  vec3 lost = max(1.0 - smoothstep(0.06, 0.2, shown), smoothstep(0.94, 1.0, shown)) * beyond.a;
  vec3 v = mix(shown, (exp2(beyond.rgb * 8.005625) - 1.0) / 64.0, lost);
  float most = max(v.r, max(v.g, v.b));
  if (most > 0.55 && back > 0.0) {
    float room = (u_top - 1.0) * back / 0.45;
    float at = min((most - 0.55) / 0.45 / (1.0 + room), 1.0);
    float by = (0.55 + 0.45 * at * (1.0 + room) / (1.0 + room * at)) / most;
    v = mix(min(v, 1.0), min(v * by, 1.0), min(back * 5.0, 1.0));
  }
  return min(v, 1.0);
}

float swept(float index, float value, float at) {
  return abs(u_sweep - index) < 0.5 ? at : value;
}

float mixed(float value, float look) {
  return clamp(value + look, -1.0, 1.0);
}

void main() {
  vec2 size = vec2(u_width, u_height);
  vec2 local = (v_texcoord - 0.5) * size;
  float distance = smooth_rounded_box(local, size * 0.5, u_radius);
  float pixel = max(0.5 * (length(dFdx(local)) + length(dFdy(local))), 1e-5);
  float cover = clamp(0.5 - distance / pixel, 0.0, 1.0); // an edge on the pixel grid stays whole, a tilted one is smooth

  vec2 part = vec2(1.0);
  if (u_aspect > 0.0) {
    float shape = size.x / size.y;
    part = shape < u_aspect ? vec2(shape / u_aspect, 1.0) : vec2(1.0, u_aspect / shape);
  }
  vec4 photo = texture2D(u_texture, 0.5 + (v_texcoord - 0.5) * part);
  float at = clamp(local.x / max(size.x * 0.5 - u_inset, 1.0), -1.0, 1.0);
  float strength = swept(8.0, u_strength, 0.5 + 0.5 * at);
  float brightness = mixed(swept(1.0, u_brightness, at), u_look_brightness * strength);
  float highlights = mixed(swept(3.0, u_highlights, at), u_look_highlights * strength);
  // @covers
  vec3 taken = photo.rgb;
  if (u_top > 0.0) {
    float stays = 1.0 - recovered(brightness, highlights);
    // @stays
    taken = reached(taken, texture2D(u_beyond, 0.5 + (v_texcoord - 0.5) * part), 1.0 - stays);
  }
  vec3 color = graded(taken, brightness,
                      mixed(swept(2.0, u_contrast, at), u_look_contrast * strength), highlights,
                      mixed(swept(4.0, u_shadows, at), u_look_shadows * strength), mixed(swept(5.0, u_warmth, at), u_look_warmth * strength),
                      mixed(swept(6.0, u_tint, at), u_look_tint * strength),
                      (1.0 + swept(7.0, u_color, at)) * (1.0 + u_look_color * strength) - 1.0, u_look_fade * strength);
  // @parts
  float a = photo.a * u_opacity * cover;
  gl_FragColor = vec4(color * a, a);
}
)";

  constexpr std::size_t kValues = 8; // of a part's light, in the order of graded()
  static_assert(photo_edit::kMostParts == 8);

  // The photo's own shader: kFragment with a layer for every part.
  std::string photoFragment() {
    std::string text = smooth_corner::fragment(kFragment);
    const auto put = [&text](std::string_view mark, const std::string& with) { text.replace(text.find(mark), mark.size(), with); };
    put("// @parts_uniforms", std::format(R"(
uniform sampler2D u_covers0;
uniform sampler2D u_covers1;
uniform sampler2D u_marked;
uniform float u_part[{}];
uniform float u_count;
uniform float u_mark;
uniform float u_mark_red;
uniform float u_mark_green;
uniform float u_mark_blue;
uniform float u_mark_left;
uniform float u_mark_top;
uniform float u_mark_width;
uniform float u_mark_height;)", photo_edit::kMostParts * kValues));
    put("// @covers", "vec4 covers0 = u_count > 0.5 ? texture2D(u_covers0, v_texcoord) : vec4(0.0);\n"
                      "  vec4 covers1 = u_count > 4.5 ? texture2D(u_covers1, v_texcoord) : vec4(0.0);");
    std::string layers;
    std::string stays;
    for (std::size_t i = 0; i < photo_edit::kMostParts; ++i) {
      const std::string cover = std::format("covers{}.{}", i / 4, "rgba"[i % 4]);
      stays += std::format("    if (u_count > {}.5) stays *= 1.0 - {} * recovered(u_part[{}], u_part[{}]);\n", i, cover, i * kValues, (i * kValues) + 2);
      std::string values;
      for (std::size_t v = 0; v < kValues; ++v) {
        values += std::format(", u_part[{}]", (i * kValues) + v);
      }
      layers += std::format("  if (u_count > {0}.5 && {1} > 0.0) color = mix(color, graded(color{2}), {1});\n", i, cover, values);
    }
    put("// @stays", stays);
    put("// @parts", layers + R"(
  if (u_mark > 0.0) {
    float marked = texture2D(u_marked, vec2(u_mark_left, u_mark_top) + v_texcoord * vec2(u_mark_width, u_mark_height)).a;
    float grey = dot(color, vec3(0.299, 0.587, 0.114));
    color = mix(color, vec3(u_mark_red, u_mark_green, u_mark_blue) * (0.55 + 0.6 * grey), 0.55 * marked);
    float line = clamp(1.6 - abs(marked - 0.5) / max(fwidth(marked), 2e-2), 0.0, 1.0);
    color = mix(color, vec3(1.0), 0.9 * line);
  })");
    return text;
  }
  // "u_part[0]" and so on: a uniform's name must outlive every draw.
  const std::string& partName(std::size_t i) {
    static const auto names = [] {
      std::array<std::string, photo_edit::kMostParts * kValues> out;
      for (std::size_t n = 0; n < out.size(); ++n) {
        out[n] = std::format("u_part[{}]", n);
      }
      return out;
    }();
    return names[i];
  }

  constexpr std::array<std::string_view, 7> kNames{"u_brightness", "u_contrast", "u_highlights", "u_shadows", "u_warmth", "u_tint", "u_color"};
  constexpr std::array<std::string_view, 7> kLookNames{"u_look_brightness", "u_look_contrast", "u_look_highlights", "u_look_shadows",
                                                       "u_look_warmth", "u_look_tint", "u_look_color"};
  static_assert(kNames.size() == photo_edit::kGradeValues.size());
} // namespace

namespace photo_shader {

  void setUp(TextureShaderNode& node, float aspect) {
    static const std::string source = smooth_corner::fragment(kFragment);
    node.setFragment(source);
    node.setUniform("u_aspect", aspect);
  }

  void setUpPhoto(TextureShaderNode& node) {
    static const std::string source = photoFragment();
    node.setFragment(source);
    node.setUniform("u_aspect", 0.0F);
  }

  void setBeyond(TextureShaderNode& node, TextureId beyond, float top) {
    node.setTexture("u_beyond", beyond);
    node.setUniform("u_top", beyond != 0 ? top : 0.0F);
  }

  void setParts(TextureShaderNode& node, std::span<const photo_edit::Part> parts, TextureId first, TextureId second) {
    const std::size_t count = std::min(parts.size(), photo_edit::kMostParts);
    node.setUniform("u_count", static_cast<float>(count));
    node.setTexture("u_covers0", first);
    node.setTexture("u_covers1", second);
    for (std::size_t i = 0; i < count; ++i) {
      const Grade& g = parts[i].grade;
      const auto& look = photo_edit::kLooks[static_cast<std::size_t>(g.look)];
      for (std::size_t v = 0; v < kNames.size(); ++v) {
        const auto at = photo_edit::kGradeValues[v].at;
        const float value = at == &Grade::color ? ((1.0F + (g.*at)) * (1.0F + (look.grade.*at * g.strength))) - 1.0F
                                                : std::clamp((g.*at) + (look.grade.*at * g.strength), -1.0F, 1.0F);
        node.setUniform(partName((i * kValues) + v), value);
      }
      node.setUniform(partName((i * kValues) + kNames.size()), look.fade * g.strength);
    }
  }

  void setMarked(TextureShaderNode& node, TextureId area, const Color& tint, const photo_parts::Bounds& region) {
    node.setTexture("u_marked", area);
    node.setUniform("u_mark", area != 0 ? 1.0F : 0.0F);
    node.setUniform("u_mark_red", tint.r);
    node.setUniform("u_mark_green", tint.g);
    node.setUniform("u_mark_blue", tint.b);
    node.setUniform("u_mark_left", region.left);
    node.setUniform("u_mark_top", region.top);
    node.setUniform("u_mark_width", region.right - region.left);
    node.setUniform("u_mark_height", region.bottom - region.top);
  }

  void setShape(TextureShaderNode& node, float radius) {
    node.setUniform("u_width", node.width());
    node.setUniform("u_height", node.height());
    node.setUniform("u_radius", radius);
  }

  void setGrade(TextureShaderNode& node, const Grade& grade, float Grade::* sweep, float inset) {
    const auto& look = photo_edit::kLooks[static_cast<std::size_t>(grade.look)];
    float index = sweep == &Grade::strength ? 8.0F : 0.0F;
    for (std::size_t i = 0; i < kNames.size(); ++i) {
      const auto at = photo_edit::kGradeValues[i].at;
      node.setUniform(kNames[i], grade.*at);
      node.setUniform(kLookNames[i], look.grade.*at);
      index = at == sweep ? static_cast<float>(i + 1) : index;
    }
    node.setUniform("u_look_fade", look.fade);
    node.setUniform("u_strength", grade.strength);
    node.setUniform("u_sweep", index);
    node.setUniform("u_inset", inset);
  }

} // namespace photo_shader
