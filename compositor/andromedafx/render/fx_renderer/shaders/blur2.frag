#extension GL_OES_standard_derivatives : enable
#define EFFECTS % d
#define COMPOSITE % d
#define CORNERS % d
#define GLASS % d
// The glass rim band and outline; 0 draws only the interior past both (render_blur_composite's split).
#define EDGE % d
// A feathered backdrop, none of the glass terms: 1 composes two blur levels and the fade to its outline at the near
// level's resolution, 2 draws that image at full resolution.
#define FEATHER % d

#if !defined(EFFECTS) || !defined(COMPOSITE) || !defined(CORNERS) || !defined(GLASS) || !defined(EDGE) \
    || !defined(FEATHER)
#error "Missing shader preamble"
#endif
#if FEATHER && !GLASS
#error "FEATHER needs GLASS"
#endif
#if GLASS && !(COMPOSITE && CORNERS)
#error "GLASS needs COMPOSITE and CORNERS"
#endif

precision highp float;

varying highp vec2 v_texcoord;
uniform sampler2D tex;

uniform float radius;
uniform vec2 halfpixel;
uniform vec4 sample_bounds;

#if EFFECTS
uniform float brightness;
uniform float contrast;
uniform float saturation;
uniform float noise;
// wlr_color_transfer_function of SDR values in a linear work buffer, or 0 when
// it is already encoded
#define TRANSFER_FUNCTION_SRGB 1
#define TRANSFER_FUNCTION_GAMMA22 8
uniform int linear;

float srgb_channel_to_linear(float x) { return x > 0.04045 ? pow((x + 0.055) / 1.055, 2.4) : x / 12.92; }

vec3 srgb_color_to_linear(vec3 color) {
  return vec3(srgb_channel_to_linear(color.r), srgb_channel_to_linear(color.g), srgb_channel_to_linear(color.b));
}

float linear_channel_to_srgb(float x) { return x > 0.0031308 ? 1.055 * pow(x, 1.0 / 2.4) - 0.055 : 12.92 * x; }

vec3 linear_color_to_srgb(vec3 color) {
  return vec3(linear_channel_to_srgb(color.r), linear_channel_to_srgb(color.g), linear_channel_to_srgb(color.b));
}

mat4 brightnessMatrix() {
  float b = brightness - 1.0;
  // clang-format off
  return mat4(1, 0, 0, 0,
              0, 1, 0, 0,
              0, 0, 1, 0,
              b, b, b, 1);
  // clang-format on
}

mat4 contrastMatrix() {
  float t = (1.0 - contrast) / 2.0;
  // clang-format off
  return mat4(contrast, 0, 0, 0,
              0, contrast, 0, 0,
              0, 0, contrast, 0,
              t, t, t, 1);
  // clang-format on
}

mat4 saturationMatrix() {
  vec3 luminance = vec3(0.3086, 0.6094, 0.0820) * (1.0 - saturation);
  vec3 red = vec3(luminance.x);
  red.x += saturation;
  vec3 green = vec3(luminance.y);
  green.y += saturation;
  vec3 blue = vec3(luminance.z);
  blue.z += saturation;
  // clang-format off
  return mat4(red, 0,
              green, 0,
              blue, 0,
              0, 0, 0, 1);
  // clang-format on
}

float noiseAmount(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 1689.1984);
  p3 += dot(p3, p3.yzx + 33.33);
  float hash = fract((p3.x + p3.y) * p3.z);
  return (mod(hash, 1.0) - 0.5) * noise;
}
#endif

#if COMPOSITE
// The final upsample draws straight into the pass target, in place of storing
// the full-resolution level and drawing that as a texture. An 8-bit level
// would clamp to [0, 1] before alpha and corners scale it, so `clamp_level`
// reproduces that; a half-float level keeps the range.
uniform float alpha;
uniform int clamp_level;

#if CORNERS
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
float corner_alpha(
    vec2 size, vec2 position, bool is_cutout, float radius_tl, float radius_tr, float radius_bl, float radius_br
);

#if GLASS
// The glass block of tex.frag, applied to the composite in place of a second full-resolution draw. See tex.frag for
// the meaning of each uniform; v_texcoord addresses the full-size texture, as the tex draw's would.
uniform float liquid;
uniform float rim;
uniform bool soft_rim;
// Px over which the composite goes from the sharp scene at the shape's edge to its deepest blur (0 = off). `tex` holds
// a blur level 1/level_div of the texture; a feathered composite blends from it to the level in feather_tex, 1/feather_div
// of the texture, and never shows the final upsample.
uniform float feather;
uniform float level_div;
uniform sampler2D feather_tex;
uniform vec4 feather_bounds;
uniform float feather_div;
uniform vec2 transmission;
uniform float lens;
uniform sampler2D lens_tex;
uniform vec4 tint_mix;
uniform vec2 liquid_texel;
uniform vec2 liquid_size;
uniform vec2 liquid_position;
// cos, sin of the liquid shape's clockwise rotation about its centre; sin 0 = none.
uniform vec2 liquid_rotation;
uniform float liquid_radius;
// Render px per logical px.
uniform float liquid_scale;
uniform vec4 light;
// Merged glass: liquid_count >= 2 shapes (x, y, w, h render px) join by a smooth union over liquid_merge px; the union
// is the coverage.
uniform int liquid_count;
uniform vec4 liquid_shapes[4];
uniform float liquid_radii[4];
uniform float liquid_merge;

float rounded_rect_distance_at(
    vec2 point, vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
);
float body_distance_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
vec2 rounded_rect_normal_at(
    vec2 point, vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
);
vec2 body_normal_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
vec3 glass_highlight(vec4 color, vec2 specular, float light);
float glass_transmit(float y, vec2 curve);
float liquid_band(vec2 size, float liquid, float scale);
float lens_shift(float t, float band, vec2 size);
vec2 lens_mirror(vec2 uv);
vec4 lens_sample(sampler2D tex, vec2 uv, vec2 bend);
float lens_cover(float t, float lens);
float rim_width(float scale);
float rim_line(float covered, float inner);
float glass_shade(float on, float line, vec2 normal, bool soft);
vec2 glass_specular(
    float shine, float d, float line, float band, float scale, vec2 normal, float near, bool soft, float liquid
);
float pointer_near(vec2 p, vec4 light);
float smooth_union(float a, float b, float k);

float liquid_distance(vec2 point) {
  if (liquid_count >= 2) {
    float d = rounded_rect_distance_at(
        point, liquid_shapes[0].zw, liquid_shapes[0].xy, liquid_radii[0], liquid_radii[0], liquid_radii[0], liquid_radii[0]
    );
    for (int i = 1; i < 4; ++i) {
      if (i >= liquid_count) {
        break;
      }
      float r = liquid_radii[i];
      d = smooth_union(d, rounded_rect_distance_at(point, liquid_shapes[i].zw, liquid_shapes[i].xy, r, r, r, r),
                       liquid_merge);
    }
    return d;
  }
  if (liquid_radius >= 0.0) {
    return rounded_rect_distance_at(
        point, liquid_size, liquid_position, liquid_radius, liquid_radius, liquid_radius, liquid_radius
    );
  }
  return body_distance_at(
      point, size, position, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right
  );
}

// The outward unit normal of liquid_distance: closed form for one shape, a central difference over merged shapes.
vec2 liquid_normal(vec2 p) {
  if (liquid_count >= 2) {
    vec2 g = vec2(liquid_distance(p + vec2(1.0, 0.0)) - liquid_distance(p - vec2(1.0, 0.0)),
                  liquid_distance(p + vec2(0.0, 1.0)) - liquid_distance(p - vec2(0.0, 1.0)));
    return length(g) > 0.0 ? normalize(g) : vec2(0.0);
  }
  if (liquid_radius >= 0.0) {
    return rounded_rect_normal_at(
        p, liquid_size, liquid_position, liquid_radius, liquid_radius, liquid_radius, liquid_radius
    );
  }
  return body_normal_at(p, size, position, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right);
}

// A point in the unrotated frame of the liquid shape.
vec2 liquid_frame(vec2 p) {
  if (liquid_rotation.y == 0.0) {
    return p;
  }
  vec2 c = liquid_position + liquid_size * 0.5;
  vec2 d = p - c;
  return c + vec2(liquid_rotation.x * d.x + liquid_rotation.y * d.y, liquid_rotation.x * d.y - liquid_rotation.y * d.x);
}

// A direction in that frame, on screen.
vec2 liquid_unframe(vec2 v) {
  if (liquid_rotation.y == 0.0) {
    return v;
  }
  return vec2(liquid_rotation.x * v.x - liquid_rotation.y * v.y, liquid_rotation.y * v.x + liquid_rotation.x * v.y);
}

// The glass outline's anti-aliased coverage of this fragment with the outline moved `inset` px in: the quad's
// surface_alpha, and for merged or rotated shapes the liquid outline. The composite multiplies it in at 0; the rim
// line (rim_line) is the part between 0 and its width.
float glass_coverage(float inset) {
  float coverage = surface_alpha(
      size - 2.0 * inset, position + inset, max(radius_top_left - inset, 0.0), max(radius_top_right - inset, 0.0),
      max(radius_bottom_left - inset, 0.0), max(radius_bottom_right - inset, 0.0)
  );
  if (liquid_count >= 2 || liquid_rotation.y != 0.0) {
    coverage *= clamp(0.5 - inset - liquid_distance(liquid_frame(gl_FragCoord.xy)), 0.0, 1.0);
  }
  return coverage;
}

// The liquid outline is not the quad's (rim_on_liquid in fx_pass.c).
uniform bool rim_on_liquid;

// The rim line of this fragment (rim_line): along the quad's outline when it is the liquid shape, else along the
// liquid outline at distance d, which a clip box larger than the shape would leave fully covered.
float glass_rim_line(float d, float width) {
  if (rim_on_liquid) {
    return rim_line(clamp(0.5 - d, 0.0, 1.0), clamp(0.5 - width - d, 0.0, 1.0));
  }
  return rim_line(glass_coverage(0.0), glass_coverage(width));
}
#endif
#endif
#endif

// The 8-tap upsample of one blur level, clamped to the level's texels.
vec4 upsample_level(sampler2D level, vec2 uv, vec4 bounds) {
  vec4 sum = texture2D(level, clamp(uv + vec2(-halfpixel.x * 2.0, 0.0) * radius, bounds.xy, bounds.zw));
  sum += texture2D(level, clamp(uv + vec2(-halfpixel.x, halfpixel.y) * radius, bounds.xy, bounds.zw)) * 2.0;
  sum += texture2D(level, clamp(uv + vec2(0.0, halfpixel.y * 2.0) * radius, bounds.xy, bounds.zw));
  sum += texture2D(level, clamp(uv + vec2(halfpixel.x, halfpixel.y) * radius, bounds.xy, bounds.zw)) * 2.0;
  sum += texture2D(level, clamp(uv + vec2(halfpixel.x * 2.0, 0.0) * radius, bounds.xy, bounds.zw));
  sum += texture2D(level, clamp(uv + vec2(halfpixel.x, -halfpixel.y) * radius, bounds.xy, bounds.zw)) * 2.0;
  sum += texture2D(level, clamp(uv + vec2(0.0, -halfpixel.y * 2.0) * radius, bounds.xy, bounds.zw));
  sum += texture2D(level, clamp(uv + vec2(-halfpixel.x, -halfpixel.y) * radius, bounds.xy, bounds.zw)) * 2.0;
  return sum / 12.0;
}

#if EFFECTS
// The blur controls and noise on a composite colour; light_level takes its luminance where glass transmission dims it.
vec4 blur_effects(vec4 color, vec2 texcoord, inout float light_level) {
  float color_alpha = color.a;
  // Blur controls are defined for gamma-encoded content. Convert FP16 linear
  // work-buffer samples so HDR rendering preserves the SDR blur appearance.
  if (linear == TRANSFER_FUNCTION_GAMMA22 && color_alpha != 0.0) {
    color.rgb = pow(max(color.rgb / color_alpha, vec3(0.0)), vec3(1.0 / 2.2)) * color_alpha;
  } else if (linear == TRANSFER_FUNCTION_SRGB && color_alpha != 0.0) {
    color.rgb = linear_color_to_srgb(max(color.rgb / color_alpha, vec3(0.0))) * color_alpha;
  }
  // Do *not* transpose the combined matrix when multiplying
  color = brightnessMatrix() * contrastMatrix() * saturationMatrix() * color;
  color.xyz += noiseAmount(texcoord);
#if GLASS
  if (transmission.x > 0.0 && color_alpha > 0.0) {
    float y = dot(color.rgb / color_alpha, vec3(0.2126, 0.7152, 0.0722));
    light_level = y;
    color.rgb *= glass_transmit(y, transmission);
  }
#endif
  if (linear == TRANSFER_FUNCTION_GAMMA22 && color_alpha != 0.0) {
    color.rgb = pow(max(color.rgb / color_alpha, vec3(0.0)), vec3(2.2)) * color_alpha;
  } else if (linear == TRANSFER_FUNCTION_SRGB && color_alpha != 0.0) {
    color.rgb = srgb_color_to_linear(color.rgb / color_alpha) * color_alpha;
  }
  return color;
}
#endif

#if FEATHER == 1
// A feathered edge is sharp, then blurs through level `tex` to level `feather_tex` over the feather's depth and fades
// in over its outer part. Drawn per texel of `tex`, whose centre lies level_div times further out in render px.
void main() {
  float depth = clamp(-liquid_distance(liquid_frame(gl_FragCoord.xy * level_div)) / feather, 0.0, 1.0);
  vec4 color = mix(texture2D(tex, clamp(v_texcoord, sample_bounds.xy, sample_bounds.zw)),
                   upsample_level(feather_tex, v_texcoord * level_div / feather_div, feather_bounds),
                   smoothstep(0.3, 1.0, depth));
  gl_FragColor = color * smoothstep(0.0, 0.7, depth);
}
#elif FEATHER == 2
// The composed feather, 1/level_div of the texture in `tex`, premultiplied by its fade.
void main() {
  vec4 color = texture2D(tex, clamp(v_texcoord / level_div, sample_bounds.xy, sample_bounds.zw));
#if EFFECTS
  if (color.a > 0.0) {
    float light_level = 0.0;
    color = blur_effects(color / color.a, v_texcoord, light_level) * color.a;
  }
#endif
  if (clamp_level != 0) {
    color = clamp(color, 0.0, 1.0);
  }
  gl_FragColor = color * alpha;
  // The clipped region's rounded corners; its straight cut is the drawn region's (apply_clip_region).
  if (clip_size.x > 0.0) {
    gl_FragColor *= corner_alpha(clip_size - 1.0, clip_position + 0.5, true, clip_radius_top_left,
                                 clip_radius_top_right, clip_radius_bottom_left, clip_radius_bottom_right);
  }
}
#else
void main() {
  vec2 texcoord = v_texcoord;
#if COMPOSITE && GLASS
  vec2 specular = vec2(0.0);
  float light_level = 0.0;
  float shade = 0.0;
  float lens_weight = 0.0;
  vec2 lens_uv = texcoord;
  vec2 lens_bend = vec2(0.0);
  // Lens (liquid) bends and shades the bezel; only Edge reflection (rim) lights it.
  float shine = rim;
#if EDGE
  if (liquid > 0.0 || shine > 0.0) {
    float band = liquid_band(liquid_size, liquid, liquid_scale);
    vec2 p = gl_FragCoord.xy;
    vec2 lp = liquid_frame(p);
    float d = liquid_distance(lp);
    if (d > -band) {
      vec2 normal = liquid_unframe(liquid_normal(lp));
      float t = clamp(1.0 + d / band, 0.0, 1.0);
      float shift = lens_shift(t, band, liquid_size);
      lens_uv = lens_mirror(texcoord - normal * (shift * liquid) * liquid_texel);
      texcoord = lens_uv;
      lens_bend = normal * (shift * lens) * liquid_texel;
      lens_weight = lens_cover(t, lens);
      // The pointer light also bleeds softly into the band, so it reads as light on glass, not a thicker line.
      float near = pointer_near(p, light);
      float line = glass_rim_line(d, rim_width(liquid_scale));
      specular = glass_specular(shine, d, line, band, liquid_scale, normal, near, soft_rim, liquid);
      shade = glass_shade(liquid > 0.0 ? 1.0 : 0.0, line, normal, soft_rim);
    }
  }
#endif
#endif
#if COMPOSITE && GLASS
  vec2 uv = texcoord / level_div;
#else
  vec2 uv = texcoord / 2.0;
#endif

  vec4 color = upsample_level(tex, uv, sample_bounds);
#if COMPOSITE && GLASS
  // The outer bezel shows the sharp backdrop copy (full size), bent, over the blur, and takes the blur's grade below.
  if (lens_weight > 0.0) {
    color = mix(color, lens_sample(lens_tex, lens_uv, lens_bend), lens_weight);
  }
#endif

#if EFFECTS
#if !(COMPOSITE && GLASS)
  float light_level = 0.0;
#endif
  color = blur_effects(color, texcoord, light_level);
#endif

#if COMPOSITE
  if (clamp_level != 0) {
    color = clamp(color, 0.0, 1.0);
  }
#if GLASS
  if (tint_mix.a != 0.0) {
    color.rgb = mix(color.rgb, tint_mix.rgb * color.a, tint_mix.a);
  }
  color.rgb *= 1.0 - shade;
  color.rgb = glass_highlight(color, specular, light_level);
#endif
#if CORNERS && EDGE
  float quad_corner_alpha = surface_alpha(
      size, position, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right
  );
  float clip_corner_alpha = corner_alpha(
      clip_size - 1.0, clip_position + 0.5, true, clip_radius_top_left, clip_radius_top_right, clip_radius_bottom_left,
      clip_radius_bottom_right
  );
#if GLASS
  quad_corner_alpha *= liquid_count >= 2 || liquid_rotation.y != 0.0
      ? clamp(0.5 - liquid_distance(liquid_frame(gl_FragCoord.xy)), 0.0, 1.0)
      : 1.0;
#endif
  gl_FragColor = color * alpha * quad_corner_alpha * clip_corner_alpha;
#else
  gl_FragColor = color * alpha;
#endif
#else
  gl_FragColor = color;
#endif
}
#endif
