// 0 draws only the flat face, past the bezel and the corners (glass_interior); 1 also the outline; 2 takes the outline
// from its map; 3 draws that map (glass_outline_fill).
#define EDGE % d
// The outline comes from a texture (glass in the shape of digits), not from rounded boxes; may also have a front.
#define SHAPE % d

// Every glass surface: one brightness curve, one bent edge and two edge lines over a blurred backdrop.
// protocol/glass_role.cpp holds the values and the CPU twin of glass_tone. corner_alpha.frag follows this file.
// Colours are encoded; "logical" lengths are divided by glass_scale, the others are render px.

precision highp float;

varying highp vec2 v_texcoord;

uniform sampler2D tex;
uniform float alpha;
// enum glass_source: 0 finished blur, 1 half-resolution level, 2 half-resolution level already toned.
uniform int glass_reads;

// tex holds the half-resolution blur level: the last upsample of blur2.frag happens here.
uniform float radius;
uniform vec2 halfpixel;
uniform vec4 sample_bounds;
// From the target's coordinates to those of the same point in `tex`.
uniform vec2 level_scale;
// The level is smooth enough to be read once per pixel (blur_reads_once).
uniform bool single_tap;
// The blur's sharp source, mixed over it by source_mix.
uniform sampler2D source_tex;
uniform float source_mix;

// Darkest and brightest tone, curve, colour boost: under white ink, under black ink.
uniform vec4 glass_white;
uniform vec4 glass_black;
// 0 white ink to 1 black ink; how much the glass exists, 0 to 1.
uniform vec2 glass_state;
// Transfer function of a linear work buffer (1 sRGB, 8 gamma 2.2), 0 when it is encoded.
uniform int glass_linear;

float glass_tone(float v, vec3 range, bool black) {
  float value = black ? range.y - (range.y - range.x) * (1.0 - pow(v, range.z))
                      : range.x + (range.y - range.x) * (1.0 - pow(1.0 - v, range.z));
  return min(value, 1.0);
}

vec3 glass_encoded(vec3 c) {
  c = clamp(c, 0.0, 1.0);
  if (glass_linear == 0) {
    return c;
  }
  return glass_linear == 1 ? mix(12.92 * c, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c))
                           : pow(c, vec3(1.0 / 2.2));
}

vec3 glass_decoded(vec3 c) {
  if (glass_linear == 0) {
    return c;
  }
  return glass_linear == 1 ? mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)) : pow(c, vec3(2.2));
}

float glass_luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

// Colour shrinks with the room the range leaves it, so no hue clips.
vec3 glass_face(vec3 c) {
  float v = glass_luma(c);
  float ink = glass_state.x;
  float tone;
  float room;
  if (ink <= 0.0) {
    tone = glass_tone(v, glass_white.xyz, false);
    room = (tone - glass_white.x) / max(v, 0.02);
  } else if (ink >= 1.0) {
    tone = glass_tone(v, glass_black.xyz, true);
    room = (glass_black.y - tone) / max(1.0 - v, 0.02);
  } else {
    tone = mix(glass_tone(v, glass_white.xyz, false), glass_tone(v, glass_black.xyz, true), ink);
    room = mix((tone - glass_white.x) / max(v, 0.02), (glass_black.y - tone) / max(1.0 - v, 0.02), ink);
  }
  float chroma = mix(glass_white.w, glass_black.w, ink) * clamp(room, 0.0, 1.0);
#if SHAPE
  // Letters over a pale or a dark picture would be plain grey: a faint hue there grows until it can be named, a strong
  // one stays as it is, and a picture without any colour gives none.
  float hue = max(max(abs(c.r - v), abs(c.g - v)), abs(c.b - v));
  chroma = max(chroma, min(0.24, 0.8 * mix(tone, 1.0 - tone, ink)) / (hue + 0.06));
#endif
  return clamp(mix(v, tone, glass_state.y) + (c - v) * mix(1.0, chroma, glass_state.y), 0.0, 1.0);
}

#if EDGE
// One UV step per render px.
uniform vec2 glass_texel;
// Logical bezel width, bend, light strength, hairline strength (SHAPE: shadow strength).
uniform vec4 glass_edge;
// Pointer light: x, y, reach, strength.
uniform vec4 light;

vec2 lens_mirror(vec2 uv);
float pointer_near(vec2 p, vec4 light);
#endif

#if EDGE >= 2
// The most the outline bends, render px. The map holds a shift as a part of it, in 16 bits with an exact 0.
uniform float outline_reach;
const float kStill = 32768.0 / 65535.0;
const float kShift = 32767.0 / 65535.0;
#endif

#if EDGE == 2
// The outline's `bend` in the left half and its `line` in the right.
uniform sampler2D outline_map;
uniform vec2 outline_texel;
// Where the map's first px lies, and where that would lie for the map to end where the shape does.
uniform vec4 outline_place;
// The map's middle px, which stands for every px between the edges, and the width of a half.
uniform vec3 outline_size;

void glass_outline(vec2 p, out vec4 bend, out vec4 line) {
  vec2 at = max(min(p - outline_place.xy, outline_size.xy), p - outline_place.zw);
  bend = texture2D(outline_map, at * outline_texel);
  bend.xy = (bend.xy - kStill) / kShift * outline_reach;
  line = texture2D(outline_map, vec2(at.x + outline_size.z, at.y) * outline_texel);
}
#elif EDGE
// Render px per logical px.
uniform float glass_scale;
// Logical hairline half width, logical short side.
uniform vec2 glass_line;
// The screen's vertical in render space.
uniform vec2 glass_up;
// Up to four shapes (x, y, width, height) that join by a smooth union over glass_merge. A negative first radius means
// the quad's own corners, which can differ and flare.
uniform int glass_count;
uniform vec4 glass_shapes[4];
uniform float glass_radii[4];
uniform float glass_merge;
// cos, sin of the first shape's clockwise rotation about its centre.
uniform vec2 glass_rotation;

uniform vec2 size;
uniform vec2 position;
uniform float radius_top_left;
uniform float radius_top_right;
uniform float radius_bottom_left;
uniform float radius_bottom_right;

uniform vec2 clip_size;
uniform vec2 clip_position;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;

float surface_alpha(vec2 size, vec2 position, float tl, float tr, float bl, float br);
float corner_alpha(vec2 size, vec2 position, bool is_cutout, float tl, float tr, float bl, float br);
float rounded_rect_distance_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
float body_distance_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
vec2 rounded_rect_normal_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
vec2 body_normal_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
float smooth_union(float a, float b, float k);

#if SHAPE
// Alpha and red hold the high and low byte of 0.5 - distance / (2 * shape_spread), so bilinear reads stay exact; green
// and blue hold the outward normal around 128.
uniform sampler2D shape_tex;
uniform vec4 shape_box;
uniform mat3 shape_proj;
// Render px.
uniform float shape_spread;
// From the texture's axes to the screen's.
uniform mat2 shape_turn;

vec2 shape_uv(vec2 p) {
  vec2 uv = (p - shape_box.xy) / shape_box.zw;
  return (vec3(uv, 1.0) * shape_proj).xy;
}

vec4 shape_at(vec2 p) { return texture2D(shape_tex, shape_uv(p)); }

// Over the same box as shape_tex. Alpha: how much stands in front. Red: how much of its shadow falls on the glass.
uniform sampler2D front_tex;
uniform float front_strength;
// Set by glass_outline: how far the edge faces the light (up and a little left on the screen, however it is turned),
// -1 to 1, and how much of the bevel is at this pixel.
vec2 shape_bevel;

float shape_distance(vec4 s) { return (1.0 - 2.0 * dot(s.ar, vec2(65280.0, 255.0) / 65535.0)) * shape_spread; }

vec2 shape_facing(vec4 s) { return (s.gb * 255.0 - 128.0) / 127.0; }

vec2 shape_normal(vec4 s) { return shape_turn * shape_facing(s); }

vec4 front_at(vec2 p) { return front_strength > 0.0 ? front_strength * texture2D(front_tex, shape_uv(p)) : vec4(0.0); }
#endif

float glass_distance(vec2 p) {
  if (glass_radii[0] < 0.0) {
    return body_distance_at(p, size, position, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right);
  }
  float r = glass_radii[0];
  float d = rounded_rect_distance_at(p, glass_shapes[0].zw, glass_shapes[0].xy, r, r, r, r);
  for (int i = 1; i < 4; ++i) {
    if (i >= glass_count) {
      break;
    }
    r = glass_radii[i];
    d = smooth_union(d, rounded_rect_distance_at(p, glass_shapes[i].zw, glass_shapes[i].xy, r, r, r, r), glass_merge);
  }
  return d;
}

vec2 glass_normal(vec2 p) {
  if (glass_count >= 2) {
    vec2 g = vec2(glass_distance(p + vec2(1.0, 0.0)) - glass_distance(p - vec2(1.0, 0.0)),
                  glass_distance(p + vec2(0.0, 1.0)) - glass_distance(p - vec2(0.0, 1.0)));
    return length(g) > 0.0 ? normalize(g) : vec2(0.0);
  }
  if (glass_radii[0] < 0.0) {
    return body_normal_at(p, size, position, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right);
  }
  float r = glass_radii[0];
  return rounded_rect_normal_at(p, glass_shapes[0].zw, glass_shapes[0].xy, r, r, r, r);
}

// A point in the unrotated frame of the first shape, and a direction of that frame on screen.
vec2 glass_frame(vec2 p) {
  vec2 c = glass_shapes[0].xy + glass_shapes[0].zw * 0.5;
  vec2 d = p - c;
  return c + vec2(glass_rotation.x * d.x + glass_rotation.y * d.y, glass_rotation.x * d.y - glass_rotation.y * d.x);
}

vec2 glass_unframe(vec2 v) {
  return vec2(glass_rotation.x * v.x - glass_rotation.y * v.y, glass_rotation.y * v.x + glass_rotation.x * v.y);
}

float glass_bell(float x) { return exp(-x * x); }

// How far toward the middle a pixel `t` inside the edge reads the backdrop: Snell's law (n = 1.5) on a quarter
// superellipse of exponent 2.4. fx_glass_reach (fx_pass.c) is its CPU twin.
float glass_bend(float t) {
  float bezel = glass_edge.x;
  if (bezel <= 0.0 || t >= bezel) {
    return 0.0;
  }
  float q = 1.0 - clamp(t / bezel, 0.02, 1.0);
  float curve = pow(q, 1.4);
  float rest = max(1.0 - curve * q, 1e-4);
  float height = pow(rest, 1.0 / 2.4);
  float slope = curve * height / rest;
  // tan(atan(slope) - asin(sin(atan(slope)) / 1.5)) without a trigonometric call.
  float inner = slope * inversesqrt(2.25 + 1.25 * slope * slope);
  float turn = (slope - inner) / (1.0 + slope * inner);
  return min(turn * (glass_edge.y * min(1.0, glass_line.y / 64.0) + height * bezel), 0.8 * glass_line.y);
}

// What the outline does to a pixel, by its shape alone. `bend`: xy how far off the backdrop is read (render px), z how
// much the bezel thins the tint, w how far the edge faces up or down. `line`: the light line, the glow behind it, the
// dark line (strongest where the edge faces sideways; SHAPE: the soft shadow cast round the shape) and the coverage.
void glass_outline(vec2 p, out vec4 bend, out vec4 line) {
  vec2 q = glass_rotation.y == 0.0 ? p : glass_frame(p);
#if SHAPE
  vec4 shape = shape_at(p);
  float d = shape_distance(shape);
#else
  float d = glass_distance(q);
#endif
  float t = max(-d / glass_scale, 0.0);
  bend = vec4(0.0);
  line = vec4(0.0, 0.0, 0.0, clamp(0.5 - d, 0.0, 1.0));
#if SHAPE
  shape_bevel = vec2(0.0);
#endif
  if (t >= max(glass_edge.x, 11.0)) {
    return;
  }
#if SHAPE
  vec2 normal = shape_normal(shape);
#else
  vec2 normal = glass_normal(q);
#endif
  if (glass_rotation.y != 0.0) {
    normal = glass_unframe(normal);
  }
  float up = min(abs(dot(normal, glass_up)), 1.0);
  float inner = max(1.0 - t / max(glass_edge.x, 1.0), 0.0);
  bend = vec4(-normal * glass_bend(t) * glass_scale, 0.45 * mix(0.35, 1.0, up) * inner * inner, up);
  float at = 0.26 - 0.17 * (1.0 - up);
  line.x = glass_bell((t - at) / max(0.76, 0.5 / glass_scale));
  line.y = pow(up, 5.6) * exp(-max(t - at, 0.0) / 2.4);
#if SHAPE
  // The rim catches the light where the edge faces it and, through the glass, on the far side. Dark glass is told from
  // the picture by its rim, so there more of it goes all the way round.
  float facing = dot(shape_facing(shape), vec2(-0.45, -0.893));
  shape_bevel = vec2(facing, inner * inner);
  bend.w = mix(0.90, 0.34, glass_state.x) + mix(0.10, 0.66, glass_state.x) * pow(abs(facing), 1.5);
  // A picture's front is not behind the glass: where the bend would reach into it, the glass bends less.
  bend.xy *= 1.0 - front_at(p + bend.xy).a;
  float fall = 1.0 - smoothstep(0.0, 10.0, d / glass_scale);
  line.z = fall * fall;
#else
  line.z = pow(max(1.0 - up, 0.0), 1.3) * glass_bell((0.2 - d / glass_scale) / glass_line.x);
#endif
}
#endif

#if EDGE
// The tone untinted glass has where the face has the tone `y`: that of Apple's captures over the same backdrop
// (.agent/glass-roles/design.md, 2). `y` itself for solid glass, which has no backdrop.
float glass_untinted(float y) {
  float span = glass_white.y - glass_white.x;
  if (span < 0.01) {
    return y;
  }
  return 0.798 - 0.674 * pow(clamp((glass_white.y - y) / span, 0.0, 1.0), 1.0 / glass_white.z);
}

// The light line just inside the edge and the glow behind it, brightest where the edge faces up or down. Under white ink
// the line shows the backdrop as untinted glass does, so it shines however dark the face is, and the tint thins toward
// the edge as the glass does, which gives the bezel its volume over a plain backdrop.
vec3 glass_lit(vec3 c, vec4 bend, vec4 line, float near) {
  float strength = glass_edge.z * glass_state.y;
  float shine = max(bend.w, near) * line.x;
  float y = glass_luma(c);
  float clear = max(shine, bend.z) * strength * (1.0 - glass_state.x);
  c *= 1.0 + max(glass_untinted(y) / max(y, 0.02) - 1.0, 0.0) * clear;
#if SHAPE
  // Light glass has a body: its bevel is brighter toward the light and shaded away from it.
  float body = strength * glass_state.x * shape_bevel.y;
  c = mix(c, vec3(1.0), 0.30 * body * max(shape_bevel.x, 0.0)) * (1.0 - 0.17 * body * max(-shape_bevel.x, 0.0));
#endif
  return min(c + strength * (0.172 * shine + 0.105 * line.y) * (1.6 - 0.82 * glass_luma(c)), 1.0);
}
#endif

vec4 sample_texel(vec2 uv) { return texture2D(tex, clamp(uv, sample_bounds.xy, sample_bounds.zw)); }

vec4 upsampled(vec2 texcoord) {
  vec2 uv = texcoord * level_scale;
  if (single_tap) {
    return sample_texel(uv);
  }
  vec4 sum = sample_texel(uv + vec2(-halfpixel.x * 2.0, 0.0) * radius);
  sum += sample_texel(uv + vec2(-halfpixel.x, halfpixel.y) * radius) * 2.0;
  sum += sample_texel(uv + vec2(0.0, halfpixel.y * 2.0) * radius);
  sum += sample_texel(uv + vec2(halfpixel.x, halfpixel.y) * radius) * 2.0;
  sum += sample_texel(uv + vec2(halfpixel.x * 2.0, 0.0) * radius);
  sum += sample_texel(uv + vec2(halfpixel.x, -halfpixel.y) * radius) * 2.0;
  sum += sample_texel(uv + vec2(0.0, -halfpixel.y * 2.0) * radius);
  sum += sample_texel(uv + vec2(-halfpixel.x, -halfpixel.y) * radius) * 2.0;
  return sum / 12.0;
}

vec4 finished(vec2 texcoord) {
  vec4 blurred = texture2D(tex, texcoord);
  return source_mix > 0.0 ? mix(blurred, texture2D(source_tex, texcoord), source_mix) : blurred;
}

vec4 backdrop(vec2 texcoord) {
  if (glass_reads != 0) {
    return upsampled(texcoord);
  }
  return finished(texcoord);
}

#if EDGE == 3
// The width of a half.
uniform float outline_width;

void main() {
  vec2 p = gl_FragCoord.xy;
  bool right = p.x > outline_width;
  vec4 bend;
  vec4 line;
  glass_outline(right ? vec2(p.x - outline_width, p.y) : p, bend, line);
  bend.xy = bend.xy / outline_reach * kShift + kStill;
  gl_FragColor = right ? line : bend;
}
#else
void main() {
#if EDGE
  vec2 p = gl_FragCoord.xy;
  vec4 bend;
  vec4 line;
  glass_outline(p, bend, line);
#if SHAPE
  // Most of the box round digits holds neither the glass nor its shadow.
  if (line.w <= 0.0 && line.z <= 0.0) {
    gl_FragColor = vec4(0.0);
    return;
  }
#endif
  // Squared, as the blur's size is (surface_blur.cpp applyStrength): a bend that outlasts the blur smears a sharp backdrop.
  vec4 color = backdrop(lens_mirror(v_texcoord + bend.xy * glass_state.y * glass_state.y * glass_texel));
  vec3 face = glass_encoded(color.rgb / max(color.a, 1e-4));
#if SHAPE
  vec3 behind = face;
#endif
  if (glass_reads != 2) {
    face = glass_face(face);
  }
#if SHAPE
  // Over an even sky nothing bends, so the body has to show that this is glass: lit from above, it is fullest at the top
  // and along the edges, and lets more of the picture through toward the foot and in the middle of a stroke. The wider
  // its range of tones, the clearer the glass: frosted, solid and high contrast glass stay even.
  float clear = clamp((mix(glass_white.y - glass_white.x, glass_black.y - glass_black.x, glass_state.x) - 0.2) * 4.0, 0.0, 1.0);
  float foot = clamp(shape_uv(p).y, 0.0, 1.0);
  float deep = smoothstep(3.0, 20.0, -shape_distance(shape_at(p)) / glass_scale);
  float body = 1.0 + (0.26 - 0.58 * foot - 0.20 * deep) * clear * glass_state.y;
  face = clamp(mix(behind, face, body), 0.0, 1.0);
#endif
  face = glass_lit(face, bend, line, pointer_near(p, light));
  float dark = glass_edge.w * glass_state.y * line.z;
#if EDGE == 2
  float clip = 1.0;
  float cover = line.w;
  float over = cover + (1.0 - cover) * dark;
#else
  float quad = surface_alpha(size, position, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right);
  float clip = corner_alpha(
      clip_size - 1.0, clip_position + 0.5, true, clip_radius_top_left, clip_radius_top_right, clip_radius_bottom_left,
      clip_radius_bottom_right
  );
  // A shape inside the quad: the quad only clips it, and the hairline or shadow crosses its outline, where only the dark
  // draws. Flared corners reach outside the body that glass_distance measures, so there the quad is the coverage.
  float cover = quad;
  float over = quad;
  if (glass_radii[0] >= 0.0) {
    clip *= quad;
    cover = line.w;
    over = cover + (1.0 - cover) * dark;
  }
#endif
#if SHAPE
  // The glass's own shadow lies under it, not on it. What stands in front casts one on the glass alone, not on the
  // picture it is part of.
  vec4 front = front_at(p);
  float shade = front.r * mix(1.0, 0.7, glass_state.x);
#else
  float shade = dark;
#endif
  gl_FragColor = vec4(glass_decoded(face * (1.0 - shade)) * cover, over) * alpha * color.a * clip;
#if SHAPE
  gl_FragColor *= 1.0 - front.a;
#endif
#else
  vec4 color = backdrop(v_texcoord);
  if (glass_reads == 2) {
    gl_FragColor = color * alpha;
    return;
  }
  vec3 face = glass_face(glass_encoded(color.rgb / max(color.a, 1e-4)));
  gl_FragColor = vec4(glass_decoded(face), 1.0) * alpha * color.a;
#endif
}
#endif
