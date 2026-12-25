#pragma once

// The photo of the editor with its light (contract: TextureShaderDraw). photo_edit::light works the same formula out
// for the saved file, so a change to one belongs in the other. u_red, u_green and u_blue are Tone::power.
inline constexpr char kPhotoShader[] = R"(
#extension GL_OES_standard_derivatives : require
precision highp float;
uniform sampler2D u_texture;
uniform float u_opacity;
uniform float u_red;
uniform float u_green;
uniform float u_blue;
uniform float u_bend;
varying vec2 v_texcoord;

vec3 rise(vec3 x) {
  vec3 e = exp(2.0 * x);
  return (e - 1.0) / (e + 1.0);
}

void main() {
  vec4 photo = texture2D(u_texture, v_texcoord);
  // max: 0 to a power is undefined on some drivers.
  vec3 lit = pow(max(photo.rgb, vec3(1e-5)), vec3(u_red, u_green, u_blue));
  if (u_bend > 0.0) {
    lit = 0.5 + 0.5 * rise(u_bend * (lit - 0.5)) / rise(vec3(u_bend * 0.5));
  } else {
    lit = 0.5 + (lit - 0.5) * (1.0 + u_bend);
  }
  // A tilted photo's edge fades over one pixel; an edge on the pixel grid stays whole.
  vec2 edge = min(v_texcoord, 1.0 - v_texcoord) / max(fwidth(v_texcoord), vec2(1e-6));
  float cover = clamp(min(edge.x, edge.y) + 0.5, 0.0, 1.0);
  float a = photo.a * u_opacity * cover;
  gl_FragColor = vec4(clamp(lit, 0.0, 1.0) * a, a);
}
)";
