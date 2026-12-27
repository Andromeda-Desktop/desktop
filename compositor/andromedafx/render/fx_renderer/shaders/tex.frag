#define SOURCE % d
#define EFFECTS % d
#define SAMPLE_CLAMP % d
#define PERSPECTIVE % d
#define CONTENT % d
#define CURVE % d

#define SOURCE_TEXTURE_RGBA 1
#define SOURCE_TEXTURE_RGBX 2
#define SOURCE_TEXTURE_EXTERNAL 3

#if !defined(SOURCE) || !defined(EFFECTS) || !defined(SAMPLE_CLAMP) || !defined(PERSPECTIVE) || !defined(CONTENT) || !defined(CURVE)
#error "Missing shader preamble"
#endif

#if SOURCE == SOURCE_TEXTURE_EXTERNAL
#extension GL_OES_EGL_image_external : require
#endif

#if PERSPECTIVE
#extension GL_OES_standard_derivatives : enable
#endif

precision highp float;

varying vec2 v_texcoord;
#if PERSPECTIVE
varying vec2 v_card_uv;
#endif

#if SOURCE == SOURCE_TEXTURE_EXTERNAL
uniform samplerExternalOES tex;
#elif SOURCE == SOURCE_TEXTURE_RGBA || SOURCE == SOURCE_TEXTURE_RGBX
uniform sampler2D tex;
#endif

uniform float alpha;
#if !CURVE
uniform int source_tf;
uniform mat3 primaries_matrix;
uniform float lum_multiplier;
uniform vec2 source_luminances;
uniform int target_tf;
uniform bool map_hdr_to_sdr;
#endif
// The colour mixed toward the tint colour (rgb) by a: glass density over its backdrop, or a fill folded into a buffer.
uniform vec4 tint_mix;
// Share of source_tex (a blur's sharp source, same size and orientation) under the texture, 0 = off.
uniform sampler2D source_tex;
uniform float source_mix;

#if CONTENT
// The window drawn over this glass, premultiplied. With content_corners it takes the quad's corners. content_solid is 1
// for a buffer without an alpha channel, whose texels may hold anything there.
varying vec2 v_content;
uniform sampler2D content_tex;
uniform float content_alpha;
uniform bool content_corners;
uniform float content_solid;

vec4 under_content(vec4 glass, float corners) {
  vec4 content = texture2D(content_tex, v_content);
  content.a = max(content.a, content_solid);
  content *= content_corners ? content_alpha * corners : content_alpha;
  return content + glass * (1.0 - content.a);
}
#endif

#define TRANSFER_FUNCTION_PASSTHROUGH 0
#define TRANSFER_FUNCTION_SRGB 1
#define TRANSFER_FUNCTION_ST2084_PQ 2
#define TRANSFER_FUNCTION_EXT_LINEAR 4
#define TRANSFER_FUNCTION_GAMMA22 8
#define TRANSFER_FUNCTION_BT1886 16

#if EFFECTS || PERSPECTIVE
uniform float radius_top_left;
uniform float radius_top_right;
uniform float radius_bottom_left;
uniform float radius_bottom_right;
#endif

#if PERSPECTIVE
uniform vec2 card_size;
uniform float border_width;
uniform vec4 border_color;
uniform float halo_width;
uniform vec4 halo_color;
uniform float hairline_width;
uniform vec4 hairline_color;
#endif

#if EFFECTS
uniform vec2 size;
uniform vec2 position;

uniform vec2 clip_size;
uniform vec2 clip_position;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;
#endif

// EFFECTS 1 rounds and clips; 2 also draws the glass block.
#if EFFECTS == 2

// Liquid glass (0 = off): the backdrop bends toward the centre near the rim.
uniform float liquid;
// Specular rim (0 = off): the light on the edge, with or without refraction.
uniform float rim;
// Lens (0 = off): the sharp backdrop, displaced by the glass thickness, shows through the rim band over the blur.
uniform float lens;
uniform sampler2D lens_tex;
// The blur's brightness, contrast and saturation (one matrix) for the sharp layer, applied in gamma space when
// lens_grade_tf names the linear-light encoding of the texture; identity = none.
uniform mat4 lens_grade;
uniform int lens_grade_tf;
// The texture holds only what lies behind the shape: the bend reflects at the edge (lens_bend_inside).
uniform bool bend_inside;
// UV step of one framebuffer pixel; the y sign follows the texture orientation.
uniform vec2 liquid_texel;
// The shape whose edge gets the rim; liquid_radius < 0 = the quad's own corners.
uniform vec2 liquid_size;
uniform vec2 liquid_position;
// cos, sin of the liquid shape's clockwise rotation about its centre; sin 0 = none.
uniform vec2 liquid_rotation;
uniform float liquid_radius;
// Render px per logical px.
uniform float liquid_scale;
// Pointer key light: x, y and reach in render px (reach 0: the fixed top-left light), strength 0-1.
uniform vec4 light;
// Merged glass: liquid_count >= 2 shapes (x, y, w, h render px) join by a smooth union over liquid_merge px; the union
// is the coverage.
uniform int liquid_count;
uniform vec4 liquid_shapes[4];
uniform float liquid_radii[4];
uniform float liquid_merge;
#endif

uniform float discard_transparent;

#if SAMPLE_CLAMP
// Normalized texel range the fragment may sample: xy is the first sampled texel
// center, zw the last. A cropped surface whose crop edge falls between texels
// snaps its source box to whole texels for sharpness, which can leave the box
// reaching one texel past the crop. Clamping here duplicates the last texel
// inside the crop instead of pulling in whatever the client left outside it,
// which for a client-side-decorated window is its transparent shadow margin.
// The clamp is compiled only into the variants selected for such crops, so
// every other draw keeps the exact fetch drivers already handle well.
uniform vec4 sample_bounds;
#define SAMPLE_UV(uv) clamp(uv, sample_bounds.xy, sample_bounds.zw)
#else
#define SAMPLE_UV(uv) (uv)
#endif

vec4 sample_texture(vec2 uv) {
#if SOURCE == SOURCE_TEXTURE_RGBA || SOURCE == SOURCE_TEXTURE_EXTERNAL
  return texture2D(tex, SAMPLE_UV(uv));
#elif SOURCE == SOURCE_TEXTURE_RGBX
  return vec4(texture2D(tex, SAMPLE_UV(uv)).rgb, 1.0);
#endif
}

#if CURVE
// BT.1886 shown as sRGB per channel: a cubic below curve_knee, from it on a line less q / (x + d)^2.
uniform highp vec4 curve_line;
uniform highp vec4 curve_toe;
uniform highp float curve_knee;

vec4 convert_color(vec4 color) {
  vec3 x = clamp(color.a == 0.0 ? vec3(0.0) : color.rgb / color.a, 0.0, 1.0);
  vec3 shifted = x + curve_line.w;
  vec3 hi = curve_line.x * x + curve_line.y - curve_line.z / (shifted * shifted);
  vec3 lo = ((curve_toe.x * x + curve_toe.y) * x + curve_toe.z) * x + curve_toe.w;
  return vec4(clamp(mix(lo, hi, step(curve_knee, x)), 0.0, 1.0) * color.a, color.a);
}
#else
float srgb_channel_to_linear(float x) { return x > 0.04045 ? pow((x + 0.055) / 1.055, 2.4) : x / 12.92; }

vec3 srgb_color_to_linear(vec3 color) {
  return vec3(srgb_channel_to_linear(color.r), srgb_channel_to_linear(color.g), srgb_channel_to_linear(color.b));
}

vec3 pq_color_to_linear(vec3 color) {
  float inv_m1 = 1.0 / 0.1593017578125;
  float inv_m2 = 1.0 / 78.84375;
  float c1 = 0.8359375;
  float c2 = 18.8515625;
  float c3 = 18.6875;
  vec3 power = pow(color, vec3(inv_m2));
  vec3 num = max(power - c1, 0.0);
  vec3 denom = c2 - c3 * power;
  return pow(num / denom, vec3(inv_m1));
}

vec3 bt1886_color_to_linear(vec3 color) {
  float l_min = source_luminances.x;
  float l_max = source_luminances.y;
  float lb = pow(l_min, 1.0 / 2.4);
  float lw = pow(l_max, 1.0 / 2.4);
  float a = pow(lw - lb, 2.4);
  float b = lb / (lw - lb);
  vec3 luminance = a * pow(color + vec3(b), vec3(2.4));
  return (luminance - l_min) / (l_max - l_min);
}

float linear_channel_to_srgb(float x) { return x > 0.0031308 ? 1.055 * pow(x, 1.0 / 2.4) - 0.055 : 12.92 * x; }

vec3 linear_color_to_srgb(vec3 color) {
  return vec3(linear_channel_to_srgb(color.r), linear_channel_to_srgb(color.g), linear_channel_to_srgb(color.b));
}

vec3 linear_color_to_gamma22(vec3 color) { return pow(max(color, vec3(0.0)), vec3(1.0 / 2.2)); }

vec3 hdr_to_sdr(vec3 color) {
  // Retain shadows and midtones, then roll highlights toward SDR peak with a
  // continuous Reinhard shoulder. Scaling the triplet retains channel ratios
  // instead of turning distinct bright colors into independently clipped ones.
  const float knee = 0.8;
  float peak = max(max(color.r, color.g), color.b);
  if (peak <= knee) {
    return color;
  }
  float excess = peak - knee;
  float mapped_peak = knee + excess / (1.0 + excess / (1.0 - knee));
  return color * (mapped_peak / peak);
}

vec4 convert_color(vec4 color) {
  if (source_tf == TRANSFER_FUNCTION_PASSTHROUGH) {
    return color;
  }

  float color_alpha = color.a;
  vec3 rgb = color_alpha == 0.0 ? vec3(0.0) : color.rgb / color_alpha;
  // Extended-linear negative channels carry colors outside the source gamut.
  // Preserve them through the primary conversion and linear blend buffer.
  if (source_tf != TRANSFER_FUNCTION_EXT_LINEAR) {
    rgb = max(rgb, vec3(0.0));
  }

  if (source_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = srgb_color_to_linear(rgb);
  } else if (source_tf == TRANSFER_FUNCTION_ST2084_PQ) {
    rgb = pq_color_to_linear(rgb);
  } else if (source_tf == TRANSFER_FUNCTION_GAMMA22) {
    rgb = pow(rgb, vec3(2.2));
  } else if (source_tf == TRANSFER_FUNCTION_BT1886) {
    rgb = bt1886_color_to_linear(rgb);
  }

  rgb *= lum_multiplier;
  rgb = primaries_matrix * rgb;
  if (map_hdr_to_sdr) {
    rgb = hdr_to_sdr(rgb);
  }
  if (target_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = linear_color_to_srgb(max(rgb, vec3(0.0)));
  } else if (target_tf == TRANSFER_FUNCTION_GAMMA22) {
    rgb = linear_color_to_gamma22(rgb);
  }

  return vec4(rgb * color_alpha, color_alpha);
}
#endif

#if EFFECTS || PERSPECTIVE
float rounded_rect_distance_at(
    vec2 point, vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
);
#endif

#if EFFECTS
float surface_alpha(vec2 size, vec2 position, float tl, float tr, float bl, float br);
float corner_alpha(
    vec2 size, vec2 position, bool is_cutout, float radius_tl, float radius_tr, float radius_bl, float radius_br
);
#endif

#if EFFECTS == 2
float body_distance_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
vec2 rounded_rect_normal_at(
    vec2 point, vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
);
vec2 body_normal_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br);
float rim_band(vec2 size, float liquid, float scale);
float liquid_band(vec2 size, float liquid, float scale);
float lens_shift(float t);
vec2 lens_mirror(vec2 uv);
float lens_bend_inside(float d, float bend);
vec4 lens_sample(sampler2D tex, vec2 uv, vec2 bend);
float lens_cover(float t, float lens);
float glass_shade(float on, float d, float scale, vec2 normal);
float glass_specular(float shine, float d, float band, float scale, vec2 normal, float near, float liquid);
float pointer_near(vec2 p, vec4 light);
float smooth_union(float a, float b, float k);

vec4 lens_graded(vec4 color) {
  if (lens_grade == mat4(1.0) || color.a == 0.0) {
    return color;
  }
  vec3 rgb = max(color.rgb / color.a, vec3(0.0));
  if (lens_grade_tf == TRANSFER_FUNCTION_GAMMA22) {
    rgb = linear_color_to_gamma22(rgb);
  } else if (lens_grade_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = linear_color_to_srgb(rgb);
  }
  rgb = (lens_grade * vec4(rgb * color.a, color.a)).rgb / color.a;
  if (lens_grade_tf == TRANSFER_FUNCTION_GAMMA22) {
    rgb = pow(max(rgb, vec3(0.0)), vec3(2.2));
  } else if (lens_grade_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = srgb_color_to_linear(max(rgb, vec3(0.0)));
  }
  return vec4(rgb * color.a, color.a);
}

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
#endif

void main() {
  vec2 uv = v_texcoord;
#if EFFECTS == 2
  float specular = 0.0;
  float shade = 0.0;
  float lens_weight = 0.0;
  vec2 lens_uv = uv;
  vec2 lens_bend = vec2(0.0);
  if (max(liquid, rim) > 0.0) {
    // t = 1 at the edge, 0 at the band's inner end.
    float band = liquid_band(liquid_size, liquid, liquid_scale);
    vec2 p = gl_FragCoord.xy;
    vec2 lp = liquid_frame(p);
    float d = liquid_distance(lp);
    // Past the rim band there is no refraction and no rim: skip the four extra distance evaluations.
    if (d > -band) {
      vec2 normal = liquid_unframe(liquid_normal(lp));
      float t = clamp(1.0 + d / band, 0.0, 1.0);
      // Refraction through the bezel: the backdrop is sampled from further out (fx_lens_reach), squeezed toward the rim.
      float shift = lens_shift(t) * band;
      // The sharp layer bends outward; lens_bend sets the colour fringe.
      lens_uv = lens_mirror(uv + normal * (shift * liquid) * liquid_texel);
      float bend = bend_inside ? lens_bend_inside(d, shift * liquid) : shift * liquid;
      uv = lens_mirror(uv + normal * bend * liquid_texel);
      lens_bend = -normal * (shift * lens) * liquid_texel;
      lens_weight = lens_cover(t, lens);
      // Specular: a reflection, not an outline: a bright line on the outermost pixels over a soft inner glow
      // (glass_specular), lit from the key lights and the pointer; the coverage mask cuts it outside.
      // The pointer light also bleeds softly into the band, so it reads as light on glass, not a thicker line.
      float near = pointer_near(p, light);
      specular = glass_specular(rim, d, rim_band(liquid_size, liquid, liquid_scale), liquid_scale, normal, near, liquid);
      shade = glass_shade(liquid > 0.0 ? 1.0 : 0.0, d, liquid_scale, normal);
    }
  }
#endif
  vec4 base = sample_texture(uv);
  if (source_mix > 0.0) {
    base = mix(base, texture2D(source_tex, uv), source_mix);
  }
#if EFFECTS == 2
  // The outer bezel shows the sharp backdrop copy, bent, over the blur.
  if (lens_weight > 0.0) {
    base = mix(base, lens_graded(lens_sample(lens_tex, lens_uv, lens_bend)), lens_weight);
  }
#endif
  vec4 color = convert_color(base);
  // A neutral grade must preserve negative scRGB channels until output conversion.
  if (tint_mix.a != 0.0) {
    color.rgb = mix(max(color.rgb, 0.0), tint_mix.rgb * color.a, tint_mix.a);
  }
#if PERSPECTIVE
  vec2 card_pos = v_card_uv * card_size;
  float d = rounded_rect_distance_at(
      card_pos, card_size, vec2(0.0), radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right
  );
  float aa = max(length(vec2(dFdx(d), dFdy(d))), 1e-3) * 0.5;
  float body_cov = 1.0 - smoothstep(-aa, aa, d);
  vec4 card_col = color;
  if (hairline_width > 0.0) {
    float hl_cov = clamp(smoothstep(-aa, aa, d + hairline_width), 0.0, 1.0);
    vec4 hl = hairline_color * hl_cov;
    card_col = hl + card_col * (1.0 - hl.a);
  }
  vec4 out_col = card_col * body_cov;
  if (border_width > 0.0) {
    float outer_cov = 1.0 - smoothstep(border_width - aa, border_width + aa, d);
    out_col += border_color * max(0.0, outer_cov - body_cov);
  }
  if (halo_width > 0.0) {
    float reach = max(border_width, 0.0);
    float inner_cov = border_width > 0.0 ? 1.0 - smoothstep(reach - aa, reach + aa, d) : body_cov;
    float halo_cov = 1.0 - smoothstep(reach + halo_width - aa, reach + halo_width + aa, d);
    out_col += halo_color * max(0.0, halo_cov - inner_cov);
  }
  gl_FragColor = out_col * alpha;
#elif EFFECTS
#if EFFECTS == 2
  color.rgb *= 1.0 - shade;
  // Screen, not add: the rim lifts what is below white, so over a bright backdrop it stays a highlight, not a white band.
  color.rgb += specular * (color.a - color.rgb);
#endif
  float quad_corner_alpha = surface_alpha(
      size, position, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right
  );

  // Clipping
  float clip_corner_alpha = corner_alpha(
      clip_size - 1.0, clip_position + 0.5, true, clip_radius_top_left, clip_radius_top_right, clip_radius_bottom_left,
      clip_radius_bottom_right
  );

#if EFFECTS == 2
  // Merged and rotated shapes: their outline, not the quad, is the coverage.
  float merged_alpha = liquid_count >= 2 || liquid_rotation.y != 0.0
      ? clamp(0.5 - liquid_distance(liquid_frame(gl_FragCoord.xy)), 0.0, 1.0)
      : 1.0;
#else
  const float merged_alpha = 1.0;
#endif
#if CONTENT
  gl_FragColor = under_content(color * quad_corner_alpha * clip_corner_alpha * merged_alpha, quad_corner_alpha) * alpha;
#else
  gl_FragColor = color * alpha * quad_corner_alpha * clip_corner_alpha * merged_alpha;
#endif
#elif CONTENT
  gl_FragColor = under_content(color, 1.0) * alpha;
#else
  gl_FragColor = color * alpha;
#endif

  if (gl_FragColor.a < discard_transparent) {
    discard;
  }
}
