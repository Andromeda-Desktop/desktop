#pragma once

// The fragment shaders of LogoMark and LockEye (contract: TextureShaderDraw). They work in the units of the logo's 512 x 512
// artwork: u_x, u_y, u_w, u_h place the node's rect there, and u_px is the size of one device pixel.
// GLSL ES 1.0; every colour below is premultiplied.

// The eye: a black visor in a white border, with open pupils, the logo's closed smile or eyes shut tight.
#define LOGO_SHADER_EYE                                                                                                \
  R"(
precision highp float;
varying vec2 v_texcoord;
uniform sampler2D u_texture;
uniform float u_opacity;
uniform float u_x, u_y, u_w, u_h, u_px;
uniform float u_eye_x, u_eye_y, u_eye_w, u_eye_h, u_eye_turn, u_eye_alpha, u_shadow;
uniform float u_open, u_flat, u_lid, u_look_x, u_look_y, u_sheen;

vec4 over(vec4 below, vec4 above) { return above + below * (1.0 - above.a); }
vec4 ink(vec3 color, float a) { return vec4(color * a, a); }
// How much of a pixel lies inside an edge `d` away (negative = inside).
float inside(float d) { return clamp(0.5 - d / u_px, 0.0, 1.0); }
float box(vec2 p, vec2 half_size, float r) {
  vec2 q = abs(p) - half_size + r;
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

vec4 eye(vec2 at) {
  float cs = cos(u_eye_turn);
  float sn = sin(u_eye_turn);
  vec2 d = at - vec2(u_eye_x, u_eye_y);
  vec2 p = vec2(cs * d.x + sn * d.y, cs * d.y - sn * d.x);
  vec2 half_size = 0.5 * vec2(u_eye_w, u_eye_h);
  float edge = box(p, half_size, min(46.0, min(half_size.x, half_size.y)));

  vec4 c = vec4(0.0);
  if (u_shadow > 0.0) {
    c = ink(vec3(0.0), 0.42 * u_shadow * (1.0 - smoothstep(-22.0, 24.0, box(d - vec2(0.0, 12.0), half_size + 7.0, min(60.0, half_size.y + 7.0)))));
  }
  vec3 visor = mix(vec3(0.102, 0.102, 0.133), vec3(0.02, 0.02, 0.031), clamp(p.y / u_eye_h + 0.5, 0.0, 1.0));
  float glint = p.x + 0.35 * p.y - mix(-0.8, 0.8, u_sheen) * u_eye_w;
  visor = mix(visor, vec3(0.784, 0.847, 1.0), 0.3 * max(0.0, 1.0 - abs(glint) / 34.0) * step(0.0, u_sheen) * step(u_sheen, 0.999));
  c = over(c, ink(visor, inside(edge)));
  c = over(c, ink(vec3(1.0), inside(abs(edge) - 7.0)));

  float wide = u_eye_w / 212.0;
  vec2 q = vec2(p.x - u_look_x, p.y - u_look_y - u_open);
  q.x = abs(q.x) - 40.0 * wide;
  float pupil;
  if (u_open >= 1.0) {
    float tall = 0.5 * max(10.0, 36.0 * u_lid);
    pupil = box(q, vec2(11.5, tall), min(11.5, tall));
  } else {
    // The pill flattens to a dash, and the dash spreads into the smile: a shallow parabola with round ends.
    float reach = mix(20.0, 6.5, u_open);
    float depth = mix(9.0, 0.0, u_open) * (1.0 - u_flat);
    float x = clamp(q.x, -reach, reach);
    float slope = 2.0 * depth * x / (reach * reach);
    vec2 from = q - vec2(x, depth * (1.0 - x * x / (reach * reach)));
    pupil = (abs(q.x) > reach ? length(from) : abs(from.y) / sqrt(1.0 + slope * slope)) - 5.0;
  }
  c = over(c, ink(vec3(0.486, 0.961, 0.902), inside(pupil)));
  return c * u_eye_alpha;
}

vec2 here() { return vec2(u_x, u_y) + v_texcoord * vec2(u_w, u_h); }
)"

inline constexpr char kLogoPeekShader[] = LOGO_SHADER_EYE R"(
void main() { gl_FragColor = eye(here()) * u_opacity; }
)";

// The texture is assets/logo-motion.webp, four tiles: the ring's far half, its near half, the A's glow, the finished
// logo. The two halves are whole flat discs; the shader tilts them and shows the part behind or before the A.
inline constexpr char kLogoShader[] = LOGO_SHADER_EYE R"(
uniform float u_base, u_base_scale, u_base_y, u_draw, u_glow, u_core, u_flash, u_dip, u_splay;
uniform float u_spin, u_form, u_tilt, u_squish, u_ring, u_burst, u_kick, u_comet, u_comet_alpha, u_final;
uniform float u_r0_x, u_r0_y, u_r0_w, u_r0_line, u_r0_alpha;
uniform float u_r1_x, u_r1_y, u_r1_w, u_r1_line, u_r1_alpha;

const float TAU = 6.2831853;
const vec2 HUB = vec2(256.0, 250.0);

// p: -0.5..0.5 over the tile's artwork, which fills 496 of the tile's 512 texels.
vec4 tile(vec2 corner, vec2 p) {
  vec2 q = p * 0.484375 + 0.25;
  // No early return: a texture read needs the same path in every pixel.
  vec2 kept = clamp(q, 0.002, 0.498);
  vec4 t = texture2D(u_texture, corner + kept, -0.5);
  t.a *= step(distance(q, kept), 0.0);
  return vec4(t.rgb * t.a, t.a);
}

vec4 ring(vec2 at, vec2 corner, float near) {
  float ct = cos(u_tilt);
  float st = sin(u_tilt);
  vec2 d = at - HUB;
  // On the disc, seen flat.
  vec2 e = vec2((ct * d.x + st * d.y) / 1.04, (ct * d.y - st * d.x) / u_squish);
  float shown = near > 0.5 ? clamp(e.y / 30.0, 0.0, 1.0) * clamp((length(e) - 63.0) / 42.0, 0.0, 1.0)
                           : clamp(0.5 - e.y / 60.0, 0.0, 1.0);
  float cp = cos(u_spin);
  float sp = sin(u_spin);
  vec2 disc = vec2(cp * e.x + sp * e.y, cp * e.y - sp * e.x) / (480.0 * u_form);
  vec4 c = tile(corner, disc);
  // The landing throws a brighter copy of the dust outward.
  c += tile(corner, disc / (1.0 + 0.13 * u_kick)) * min(1.0, 0.62 * u_burst);
  if (u_comet_alpha > 0.01) {
    // The tail trails 1.56 radians behind the head; ahead of the head its light is round.
    float angle = atan(e.y, e.x);
    float behind = mod(angle - u_comet, TAU);
    float on_tail = step(behind, 1.56);
    float trail = on_tail * behind / 1.56;
    float a = mix(u_comet, angle, on_tail);
    vec2 off = (e - (172.0 - 16.0 * trail) * vec2(cos(a), sin(a))) * vec2(1.04, u_squish);
    float near_line = length(off) / mix(21.0, 7.0, trail);
    float light = u_comet_alpha * pow(1.0 - trail, 1.5);
    c += vec4(vec3(0.8, 0.87, 1.0), 1.0) * light * exp(-4.5 * near_line * near_line);
  }
  c.a = min(c.a, 1.0);
  c.rgb = min(c.rgb, vec3(1.0));
  return c * shown * u_ring * u_base;
}

vec4 heart(vec2 at, float r, float a) {
  float p = length(at - HUB) / r;
  if (p >= 1.0) {
    return vec4(0.0);
  }
  vec4 c = p < 0.25 ? mix(vec4(1.0), vec4(1.0, 0.953, 0.839, 0.95), p / 0.25)
         : p < 0.6  ? mix(vec4(1.0, 0.953, 0.839, 0.95), vec4(1.0, 0.788, 0.541, 0.35), (p - 0.25) / 0.35)
                    : mix(vec4(1.0, 0.788, 0.541, 0.35), vec4(1.0, 0.624, 0.416, 0.0), (p - 0.6) / 0.4);
  return ink(c.rgb, c.a * a);
}

float leg(vec2 at, vec2 foot, vec2 top) {
  vec2 along = (top - foot) * u_draw;
  vec2 d = at - foot;
  return length(d - along * clamp(dot(d, along) / max(dot(along, along), 0.001), 0.0, 1.0)) - 32.0;
}

vec4 ripple(vec2 at, float x, float y, float w, float line, float a) {
  if (a <= 0.0) {
    return vec4(0.0);
  }
  vec2 radii = vec2(w, 0.17 * w);
  vec2 q = (at - vec2(x, y)) / radii;
  float l = max(length(q), 0.001);
  float d = abs(l - 1.0) * l / max(length(q / radii), 0.00001);
  return ink(vec3(0.812, 0.878, 1.0), a * inside(d - 0.5 * line));
}

void main() {
  vec2 at = here();
  vec4 done = tile(vec2(0.5, 0.5), at / 512.0 - 0.5);
  if (u_final >= 1.0) {
    gl_FragColor = done * u_opacity;
    return;
  }
  vec2 p = (at - vec2(256.0, 256.0 + u_base_y)) / u_base_scale + 256.0;
  vec4 c = ring(p, vec2(0.0, 0.0), 0.0);
  c = over(c, heart(p, 70.0 * (1.0 + 0.3 * u_flash), u_core * u_base));
  c = over(c, tile(vec2(0.0, 0.5), vec2(p.x, p.y - 0.5 * u_dip) / 512.0 - 0.5) * u_glow * u_base);
  if (u_draw > 0.001) {
    vec2 top = vec2(256.0, 104.0 + u_dip);
    float a = inside(min(leg(p, vec2(118.0 - u_splay, 436.0), top), leg(p, vec2(394.0 + u_splay, 436.0), top))) * u_base;
    float y = clamp((p.y - 104.0) / 332.0, 0.0, 1.0);
    vec3 color = y < 0.5 ? mix(vec3(1.0), vec3(0.914, 0.925, 0.965), y * 2.0)
                         : mix(vec3(0.914, 0.925, 0.965), vec3(0.549, 0.576, 0.682), y * 2.0 - 1.0);
    float r = length(p - HUB) / 170.0;
    float warm = r < 0.5 ? mix(0.75, 0.25, r * 2.0) : mix(0.25, 0.0, min(r * 2.0 - 1.0, 1.0));
    color = mix(color, mix(vec3(1.0, 0.835, 0.604), vec3(1.0, 0.698, 0.478), min(r * 2.0, 1.0)), warm * u_core);
    c = over(c, ink(color, a));
  }
  c = over(c, heart(p, 26.0 * (1.0 + 0.7 * u_flash), 0.8 * u_core * u_base));
  c = over(c, ripple(at, u_r0_x, u_r0_y, u_r0_w, u_r0_line, u_r0_alpha));
  c = over(c, ripple(at, u_r1_x, u_r1_y, u_r1_w, u_r1_line, u_r1_alpha));
  c = over(c, eye(at));
  c = over(c, ring(p, vec2(0.5, 0.0), 1.0));
  gl_FragColor = over(c, done * u_final) * u_opacity;
}
)";

#undef LOGO_SHADER_EYE
