float rounded_rect_distance_at(
    vec2 point, vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
) {
  vec2 relative_pos = point - position;
  vec2 centered_pos = relative_pos - size * 0.5;

  float radius;
  if (centered_pos.x < 0.0) {
    radius = centered_pos.y < 0.0 ? radius_tl : radius_bl;
  } else {
    radius = centered_pos.y < 0.0 ? radius_tr : radius_br;
  }

  // Continuous-curvature corner, the same formula as libdesk-ui smooth_corner_glsl.h (radius.smoothing token).
  vec2 half_size = size * 0.5;
  float max_r = min(half_size.x, half_size.y);
  float s = radius > 0.0 ? clamp((max_r / radius - 1.0) / 0.88, 0.0, TOKEN_RADIUS_SMOOTHING) : 0.0;
  float e = min(radius * (1.0 + 0.88 * s), max_r);
  vec2 q = abs(centered_pos) - (half_size - vec2(e));
  if (min(q.x, q.y) <= 0.0) {
    return max(q.x, q.y) - e;
  }
  if (s > 0.001) {
    float n = 2.0 + 5.0 * s;
    vec2 u = q / e;
    return (pow(pow(u.x, n) + pow(u.y, n), 1.0 / n) - 1.0) * e;
  }
  return length(q) - e;
}

// The outward unit gradient of rounded_rect_distance_at, in closed form: one pow in a smoothed corner instead of the
// four distance evaluations of a central difference.
vec2 rounded_rect_normal_at(
    vec2 point, vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
) {
  vec2 centered_pos = point - position - size * 0.5;
  float radius;
  if (centered_pos.x < 0.0) {
    radius = centered_pos.y < 0.0 ? radius_tl : radius_bl;
  } else {
    radius = centered_pos.y < 0.0 ? radius_tr : radius_br;
  }
  vec2 half_size = size * 0.5;
  float max_r = min(half_size.x, half_size.y);
  float s = radius > 0.0 ? clamp((max_r / radius - 1.0) / 0.88, 0.0, TOKEN_RADIUS_SMOOTHING) : 0.0;
  float e = min(radius * (1.0 + 0.88 * s), max_r);
  vec2 q = abs(centered_pos) - (half_size - vec2(e));
  vec2 g;
  if (q.x > 0.0 && q.y > 0.0) {
    g = s > 0.001 ? pow(q / e, vec2(1.0 + 5.0 * s)) : q;
  } else {
    g = q.x > q.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
  }
  return normalize(g) * sign(centered_pos + 1e-6);
}

float rounded_rect_distance(
    vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
) {
  return rounded_rect_distance_at(gl_FragCoord.xy, size, position, radius_tl, radius_tr, radius_bl, radius_br);
}

float liquid_band(vec2 size, float liquid, float scale) {
  float cap = liquid <= 0.0 ? 16.0 : TOKEN_LENS_BAND_MAX * (1.0 + 2.0 * liquid) / 3.0;
  return min(min(size.x, size.y) * TOKEN_LENS_BAND, cap * scale);
}

// The convex dome's slope at band position t (0 inner end, 1 rim): a circular arc tilting to asin(TOKEN_LENS_DOME).
float bezel_slope(float t) {
  float s = TOKEN_LENS_DOME * t;
  return s * inversesqrt(1.0 - s * s);
}

// How far inward (px) the dome bends the view at band position t, by Snell's law through TOKEN_LENS_DEPTH band widths
// of glass. It rises linearly from the inner end, so the face magnifies evenly, and steeply at the rim, which shows
// the backdrop from further inside. On a capsule the rim's bend would pass the far side; it stops one px inside it, so
// the lens, colour fringe included, never reads outside its shape (fx_lens_reach).
float lens_shift(float t, float band, vec2 size) {
  float slope = bezel_slope(t);
  float n2 = TOKEN_LENS_IOR * TOKEN_LENS_IOR;
  float ray = sqrt(n2 + (n2 - 1.0) * slope * slope);
  float bend = TOKEN_LENS_DEPTH * slope * (n2 - 1.0) / (n2 + ray) * band;
  float chord = min(size.x, size.y) - (1.0 - t) * band;
  return clamp(min(bend, chord / (1.0 + TOKEN_LENS_DISPERSION) - 1.0), 0.0, bend);
}

// How much of the sharp lens image covers the blur at band position t (lens = the Lens strength): only the outer
// part of the bezel, so labels inside the glass keep the blur behind them.
float lens_cover(float t, float lens) { return min(1.6 * lens, 1.0) * smoothstep(0.45, 1.0, t); }

// The sharp backdrop seen through the lens at uv, which sits `-bend` (uv units) from the unbent point: red bends
// TOKEN_LENS_DISPERSION less and blue more, the colour fringe of real glass.
// A bend past the output's edge reads the backdrop mirrored there, as glass beside a frame would, not one edge texel
// smeared into streaks.
vec2 lens_mirror(vec2 uv) { return 1.0 - abs(1.0 - abs(uv)); }

float glass_transmit(float y, vec2 curve) { return curve.x - curve.y * clamp(y, 0.0, 1.0); }

vec3 glass_highlight(vec4 color, vec2 specular, float light) {
  vec3 reflected = mix(vec3(color.a), color.rgb, 0.35);
  float strength = mix(specular.x, specular.y, smoothstep(0.5, 0.9, light));
  return color.rgb + strength * reflected * (color.a - color.rgb);
}

vec4 lens_sample(sampler2D tex, vec2 uv, vec2 bend) {
  vec4 color = texture2D(tex, lens_mirror(uv));
  color.r = texture2D(tex, lens_mirror(uv + bend * TOKEN_LENS_DISPERSION)).r;
  color.b = texture2D(tex, lens_mirror(uv - bend * TOKEN_LENS_DISPERSION)).b;
  return color;
}

// Smooth union of two distances: the shapes join with a fillet where they come within k of each other.
float smooth_union(float a, float b, float k) {
  float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
  return mix(b, a, h) - k * h * (1.0 - h);
}

// How near the pointer (light.xy, reach light.z render px, strength light.w) is to p: a Gaussian, light.w at it, 2 % of
// that at the reach. It depends on distance only, so the light slides along the rim with no side flip when the pointer
// crosses the edge.
float pointer_near(vec2 p, vec4 light) {
  if (light.z <= 0.0) {
    return 0.0;
  }
  float x = length(light.xy - p) / (0.5 * light.z);
  return light.w * exp(-x * x);
}

// The rim line's share of a pixel's coverage: the composite's coverage of the outline (`covered`) less its coverage of
// the outline shrunk by the line's width (`inner`), over `covered`. After the composite's coverage alpha a pixel gets
// the line's area under the outline's own edge filter, so a curve's rim never breaks into dashes.
// The rim line's width, render px, at `scale` render px per logical px.
float rim_width(float scale) { return TOKEN_LENS_RIM_WIDTH * scale; }

float rim_line(float covered, float inner) { return covered > 1e-4 ? clamp(1.0 - inner / covered, 0.0, 1.0) : 0.0; }

// The specular rim: a TOKEN_LENS_RIM_WIDTH logical px line at the clip edge (1) over a soft glow that eases to 0
// TOKEN_LENS_RIM_FALLOFF px inside it (0.5 at the edge); d = signed distance, line = rim_line of the pixel.
float rim_edge(float d, float line, float scale, bool soft) {
  float glow = smoothstep(0.0, 1.0, 1.0 + (d + 0.5) / (TOKEN_LENS_RIM_FALLOFF * scale));
  // The soft rim is the glow alone, with no width or offset by angle: either would leave a gap or a bump at the joins.
  return soft ? TOKEN_LENS_SOFT_RIM_GLOW * glow : max(line, 0.5 * glow);
}

// Top-left key and weaker, opposite fill. Keep the standard two-light response for other glass surfaces.
float rim_key_lighting(float l) {
  return pow(max(l, 0.0), 2.0) + 0.75 * pow(max(-l, 0.0), 2.0);
}

// The standard rim's key light: no pixel gets less than TOKEN_LENS_RIM_AMBIENT, so its line runs round every corner.
float hard_key_lit(float l) {
  return max(rim_key_lighting(l), TOKEN_LENS_RIM_AMBIENT);
}

// Liquid glass is lit at the corners that face the key and fill lights; the straight edges between them keep only
// TOKEN_LENS_LIQUID_RIM_EDGE (toward the key) or TOKEN_LENS_LIQUID_RIM_AMBIENT, so the rim reads as light on a curve,
// not as an even border.
float liquid_key_lit(vec2 normal) {
  vec2 toward_key = min(normal, 0.0);
  float ambient = mix(TOKEN_LENS_LIQUID_RIM_AMBIENT, TOKEN_LENS_LIQUID_RIM_EDGE, dot(toward_key, toward_key));
  // cos(2 * angle from the light's diagonal): 1 at the corner that faces it, 0 on a straight edge.
  float l = dot(normal, vec2(-0.70710678));
  float corner = max(2.0 * l * l - 1.0, 0.0);
  return max(ambient, l > 0.0 ? corner : 0.75 * corner);
}

float rim_facing(vec2 normal, float near, bool soft) {
  float l = dot(normal, vec2(-0.70710678));
  float keys = hard_key_lit(l);
  if (soft) {
    // A wider source: the same lighting averaged at its centre and TOKEN_LENS_SOFT_RIM_SPREAD degrees either side.
    float spread = radians(TOKEN_LENS_SOFT_RIM_SPREAD);
    float side = sin(spread) * dot(normal, vec2(-0.70710678, 0.70710678));
    float center = cos(spread) * l;
    keys = 0.5 * rim_key_lighting(l) + 0.25 * (rim_key_lighting(center - side) + rim_key_lighting(center + side));
  }
  // Keep the pointer glint from burning a straight edge to white.
  return min(0.1 + keys + TOKEN_LENS_RIM_POINTER_BOOST * near, 1.2);
}

// How much the rim line of refracting glass (on = 1) darkens a bezel pixel: TOKEN_LENS_RIM_SHADE where no key light
// faces the edge, none where one does, so the edge never reads as an outline; the pointer light is left out, so its
// glint stays bright.
float glass_shade(float on, float line, vec2 normal, bool soft) {
  if (soft) {
    return 0.0;
  }
  return on * TOKEN_LENS_RIM_SHADE * line * (1.0 - min(liquid_key_lit(normal), 1.0));
}

// The specular light of a bezel pixel at signed distance d (px) in a band `band` px wide: the rim (rim_edge) over a
// glow that fills the outer half of the band, lit by rim_facing; liquid glass keeps only the rim and the bezel's Fresnel.
// line is the pixel's rim_line, a TOKEN_LENS_RIM_WIDTH logical px line under the outline's own coverage filter.
vec2 glass_specular(
    float shine, float d, float line, float band, float scale, vec2 normal, float near, bool soft, float liquid
) {
  float glow = clamp(1.0 + 2.0 * d / band, 0.0, 1.0);
  if (liquid > 0.0 && !soft) {
    // Corners facing a light peak; straight edges keep only the square of their ambient level, so the light sits on
    // the curves and the rim never runs round the shape as a border.
    float key = liquid_key_lit(normal);
    float facing = key * key + TOKEN_LENS_RIM_POINTER_BOOST * near;
    // A bright backdrop brings the reflection to the silhouette along the top and bottom arcs.
    float horizontal = normal.y * normal.y;
    float outer = horizontal * (line + 0.35 * glow * glow);
    float fade = smoothstep(0.0, 1.0, 1.0 + min(d, 0.0) / (TOKEN_LENS_LIQUID_RIM_FALLOFF * scale));
    float edge = max(line, 0.5 * fade);
    float slope = bezel_slope(clamp(1.0 + d / band, 0.0, 1.0));
    float x = 1.0 - inversesqrt(1.0 + slope * slope);
    // The lit corners also catch a crescent across the outer half of the bezel; the dim straight edges do not.
    float lit = min(facing, 1.0);
    float highlight = 0.8 * edge * lit + 0.3 * glow * glow * lit * lit;
    float inset_light = mix(highlight, 1.0, x * x * x * x * x);
    return shine * vec2(inset_light, min(1.0, outer + (1.0 - horizontal) * inset_light));
  }
  float soft_light = 0.08 * (1.0 + 4.0 * near) * glow * glow + 0.6 * rim_edge(d, line, scale, soft);
  return vec2(shine * soft_light * rim_facing(normal, near, soft));
}

#ifdef CORNER_FLARES
// True: the two negative corners of one edge flare across that edge (outward along the two sides), not along it.
uniform bool flare_across;

// Coverage of the concave flare of the corner at `corner` (sign = outward direction from the box centre), radius
// f > 0, along x (`along_x`) or y; -1 when rel is outside that flare's band.
float flare_coverage(vec2 rel, vec2 corner, vec2 outward, float f, bool along_x) {
  vec2 d = rel - corner;
  vec2 band = along_x ? vec2(d.x * outward.x, -d.y * outward.y) : vec2(-d.x * outward.x, d.y * outward.y);
  if (band.x <= 0.0 || band.y < 0.0 || band.x > f || band.y > f) {
    return -1.0;
  }
  return clamp(length(band - vec2(f, f)) - f + 0.5, 0.0, 1.0);
}

// A negative radius is a concave flare of that size outside the box (only in CORNER_FLARES programs: the extra code
// costs every glass pixel on Gen9 even when no radius is negative). Flares run along their edge: the two negative
// corners of a side (left or right) flare along that side, any other negative corner along its top or bottom edge.
// flare_across turns each one across its edge (a full-length bar's inner corners).
float flare_alpha(vec2 rel, vec2 size, float tl, float tr, float bl, float br) {
  float c = -1.0;
  if (tl < 0.0) c = max(c, flare_coverage(rel, vec2(0.0), vec2(-1.0, -1.0), -tl, (bl < 0.0) == flare_across));
  if (tr < 0.0) c = max(c, flare_coverage(rel, vec2(size.x, 0.0), vec2(1.0, -1.0), -tr, (br < 0.0) == flare_across));
  if (bl < 0.0) c = max(c, flare_coverage(rel, vec2(0.0, size.y), vec2(-1.0, 1.0), -bl, (tl < 0.0) == flare_across));
  if (br < 0.0) c = max(c, flare_coverage(rel, size, vec2(1.0, 1.0), -br, (tr < 0.0) == flare_across));
  return c;
}

// A box with flares (negative radii) includes them: the body is the box less the flares.
void flare_body(inout vec2 size, inout vec2 position, float tl, float tr, float bl, float br) {
  vec4 f = max(-vec4(tl, tr, bl, br), 0.0);
  bool side_pair = (tl < 0.0 && bl < 0.0) || (tr < 0.0 && br < 0.0);
  if (side_pair == flare_across) {
    vec2 cut = vec2(max(f.x, f.z), max(f.y, f.w));
    position.x += cut.x;
    size.x -= cut.x + cut.y;
  } else {
    vec2 cut = vec2(max(f.x, f.y), max(f.z, f.w));
    position.y += cut.x;
    size.y -= cut.x + cut.y;
  }
}

#endif

// The outward unit normal of body_distance_at.
vec2 body_normal_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br) {
#ifdef CORNER_FLARES
  if (min(min(tl, tr), min(bl, br)) < 0.0) {
    flare_body(size, position, tl, tr, bl, br);
  }
  return rounded_rect_normal_at(point, size, position, max(tl, 0.0), max(tr, 0.0), max(bl, 0.0), max(br, 0.0));
#else
  return rounded_rect_normal_at(point, size, position, tl, tr, bl, br);
#endif
}

// The signed distance to the body of a box whose negative radii are flares (the rim and lens outline).
float body_distance_at(vec2 point, vec2 size, vec2 position, float tl, float tr, float bl, float br) {
#ifdef CORNER_FLARES
  if (min(min(tl, tr), min(bl, br)) < 0.0) {
    flare_body(size, position, tl, tr, bl, br);
  }
  return rounded_rect_distance_at(point, size, position, max(tl, 0.0), max(tr, 0.0), max(bl, 0.0), max(br, 0.0));
#else
  return rounded_rect_distance_at(point, size, position, tl, tr, bl, br);
#endif
}

// Returns 0.0 outside and 1.0 inside the rounded rectangle. A cutout reverses
// the result so the rectangle interior becomes transparent.
float corner_alpha(
    vec2 size, vec2 position, bool is_cutout, float radius_tl, float radius_tr, float radius_bl, float radius_br
) {
#ifdef CORNER_FLARES
  if (min(min(radius_tl, radius_tr), min(radius_bl, radius_br)) < 0.0) {
    flare_body(size, position, radius_tl, radius_tr, radius_bl, radius_br);
    // Every flare lies outside the body box on one axis.
    vec2 flare_rel = gl_FragCoord.xy - position;
    if (any(lessThan(flare_rel, vec2(0.0))) || any(greaterThan(flare_rel, size))) {
      float flare = flare_alpha(flare_rel, size, radius_tl, radius_tr, radius_bl, radius_br);
      if (flare >= 0.0) {
        return is_cutout ? 1.0 - flare : flare;
      }
    }
    radius_tl = max(radius_tl, 0.0);
    radius_tr = max(radius_tr, 0.0);
    radius_bl = max(radius_bl, 0.0);
    radius_br = max(radius_br, 0.0);
  }
#endif
  // Exact shortcuts: 1 px inside the part no corner curve reaches, or 1 px outside the box, the smoothstep below is
  // 0 or 1. Most fragments of a large surface take the first one.
  vec2 rel = gl_FragCoord.xy - position;
  float radius = max(max(radius_tl, radius_tr), max(radius_bl, radius_br));
  float inset = min(radius * (1.0 + 0.88 * TOKEN_RADIUS_SMOOTHING), min(size.x, size.y) * 0.5) + 1.0;
  if (rel.x >= inset && rel.y >= inset && rel.x <= size.x - inset && rel.y <= size.y - inset) {
    return is_cutout ? 0.0 : 1.0;
  }
  if (rel.x <= -1.0 || rel.y <= -1.0 || rel.x >= size.x + 1.0 || rel.y >= size.y + 1.0) {
    return is_cutout ? 1.0 : 0.0;
  }
  float dist = rounded_rect_distance(size, position, radius_tl, radius_tr, radius_bl, radius_br);
  float result = smoothstep(0.0, 1.0, dist);
  return is_cutout ? result : 1.0 - result;
}

uniform bool exact_outline;

float surface_alpha(vec2 size, vec2 position, float tl, float tr, float bl, float br) {
  if (exact_outline) {
    return clamp(0.5 - rounded_rect_distance(size, position, tl, tr, bl, br), 0.0, 1.0);
  }
  return corner_alpha(size - 0.5, position + 0.25, false, tl, tr, bl, br);
}
