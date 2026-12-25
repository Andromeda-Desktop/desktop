precision highp float;

varying highp vec2 v_texcoord;
uniform sampler2D tex;

uniform float radius;
uniform vec2 halfpixel;
uniform vec4 sample_bounds;
// From the target's coordinates to those of the same point in `tex`.
uniform vec2 level_scale;

vec4 sample_texel(vec2 uv) { return texture2D(tex, clamp(uv, sample_bounds.xy, sample_bounds.zw)); }

void main() {
  vec2 uv = v_texcoord * level_scale;

  vec4 sum = sample_texel(uv) * 4.0;
  sum += sample_texel(uv - halfpixel.xy * radius);
  sum += sample_texel(uv + halfpixel.xy * radius);
  sum += sample_texel(uv + vec2(halfpixel.x, -halfpixel.y) * radius);
  sum += sample_texel(uv - vec2(halfpixel.x, -halfpixel.y) * radius);

  gl_FragColor = sum / 8.0;
}
