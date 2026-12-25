#include "ui/files/photo_shader.h"

#include "render/programs/smooth_corner_glsl.h"
#include "render/scene/texture_shader_node.h"

#include <array>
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

vec3 graded(vec3 v, float brightness, float contrast, float highlights, float shadows, float warmth, float tint, float color) {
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
  float grey = dot(v, vec3(0.299, 0.587, 0.114));
  return clamp(grey + (v - grey) * (1.0 + color), 0.0, 1.0);
}

float swept(float index, float value, float at) {
  return abs(u_sweep - index) < 0.5 ? at : value;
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
  vec3 color = graded(photo.rgb, swept(1.0, u_brightness, at), swept(2.0, u_contrast, at), swept(3.0, u_highlights, at),
                      swept(4.0, u_shadows, at), swept(5.0, u_warmth, at), swept(6.0, u_tint, at), swept(7.0, u_color, at));
  float a = photo.a * u_opacity * cover;
  gl_FragColor = vec4(color * a, a);
}
)";

  constexpr std::array<std::string_view, 7> kNames{"u_brightness", "u_contrast", "u_highlights", "u_shadows", "u_warmth", "u_tint", "u_color"};
  static_assert(kNames.size() == photo_edit::kGradeValues.size());
} // namespace

namespace photo_shader {

  void setUp(TextureShaderNode& node, float aspect) {
    static const std::string source = smooth_corner::fragment(kFragment);
    node.setFragment(source);
    node.setUniform("u_aspect", aspect);
  }

  void setShape(TextureShaderNode& node, float radius) {
    node.setUniform("u_width", node.width());
    node.setUniform("u_height", node.height());
    node.setUniform("u_radius", radius);
  }

  void setGrade(TextureShaderNode& node, const Grade& grade, float Grade::* sweep, float inset) {
    float index = 0.0F;
    for (std::size_t i = 0; i < kNames.size(); ++i) {
      const auto at = photo_edit::kGradeValues[i].at;
      node.setUniform(kNames[i], grade.*at);
      index = at == sweep ? static_cast<float>(i + 1) : index;
    }
    node.setUniform("u_sweep", index);
    node.setUniform("u_inset", inset);
  }

} // namespace photo_shader
