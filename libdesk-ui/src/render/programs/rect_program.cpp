#include "render/programs/rect_program.h"
#include "render/programs/smooth_corner_glsl.h"

#include "render/core/render_styles.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

  constexpr char kVertexShaderSource[] = R"(
precision highp float;

attribute vec2 a_position;
uniform vec2 u_surface_size;
uniform vec2 u_quad_size;
uniform vec2 u_rect_origin;
uniform vec2 u_rect_size;
uniform mat3 u_transform;
varying vec2 v_pixel;

vec2 to_ndc(vec2 pixel_pos) {
    vec2 normalized = pixel_pos / u_surface_size;
    return vec2(normalized.x * 2.0 - 1.0, 1.0 - normalized.y * 2.0);
}

void main() {
    vec2 local = a_position * u_quad_size;
    vec3 pixel = u_transform * vec3(local, 1.0);
    v_pixel = local - u_rect_origin;
    gl_Position = vec4(to_ndc(pixel.xy), 0.0, 1.0);
}
)";

  constexpr char kFragmentShaderSource[] = R"(
#extension GL_OES_standard_derivatives : require
precision highp float;

uniform vec2 u_rect_size;
uniform vec4 u_color;
uniform vec4 u_border_color;
uniform int u_fill_mode;
uniform vec2 u_gradient_direction;
uniform vec4 u_gradient_stops;
uniform vec4 u_gradient_color0;
uniform vec4 u_gradient_color1;
uniform vec4 u_gradient_color2;
uniform vec4 u_gradient_color3;
uniform vec4 u_corner_shapes; // tl, tr, br, bl: 0 = convex, 1 = concave
uniform vec4 u_logical_inset; // left, top, right, bottom
uniform vec4 u_radii;  // tl, tr, br, bl
uniform float u_softness;
uniform int u_no_aa;
uniform int u_invert_fill;
uniform float u_border_width;
uniform vec2 u_border_dash; // dash, gap; x <= 0 = solid
uniform int u_outer_shadow;
uniform vec2 u_shadow_cutout_offset;
uniform int u_shadow_exclusion;
uniform vec2 u_shadow_exclusion_offset;
uniform vec2 u_shadow_exclusion_size;
uniform vec4 u_shadow_exclusion_corner_shapes;
uniform vec4 u_shadow_exclusion_logical_inset;
uniform vec4 u_shadow_exclusion_radii;
varying vec2 v_pixel;

// @smooth_corner

float rounded_rect_distance(vec2 point, vec2 size, vec4 radii) {
    vec2 half_size = size * 0.5;
    vec2 centered = point - half_size;
    float r = centered.x < 0.0
        ? (centered.y < 0.0 ? radii.x : radii.w)
        : (centered.y < 0.0 ? radii.y : radii.z);
    return smooth_rounded_box(centered, half_size, r);
}

float circle_extent(float radius, float delta) {
    return sqrt(max(0.0, radius * radius - delta * delta));
}

float shape_distance(vec2 point, vec2 size, vec4 radii, vec4 corner_shapes, vec4 logical_inset) {
    vec4 safe_inset = max(logical_inset, vec4(0.0));
    vec2 body_min = min(safe_inset.xy, size);
    vec2 body_max = max(body_min, size - safe_inset.zw);
    vec2 body_size = max(body_max - body_min, vec2(0.0));
    float max_radius = max(min(body_size.x, body_size.y) * 0.5, 0.0);
    vec4 r = clamp(radii, vec4(0.0), vec4(max_radius));

    bool tl_concave = corner_shapes.x > 0.5;
    bool tr_concave = corner_shapes.y > 0.5;
    bool br_concave = corner_shapes.z > 0.5;
    bool bl_concave = corner_shapes.w > 0.5;
    bool any_concave = tl_concave || tr_concave || br_concave || bl_concave;

    if (!any_concave) {
        return rounded_rect_distance(point - body_min, body_size, r);
    }

    float x = point.x;
    float y = point.y;
    float left = body_min.x;
    float right = body_max.x;
    float top = body_min.y;
    float bottom = body_max.y;

    float radius = r.x;
    if (radius > 0.0 && y < body_min.y + radius) {
        float sample_y = clamp(y, body_min.y, body_min.y + radius);
        float dy = sample_y - (body_min.y + radius);
        float extent = circle_extent(radius, dy);
        if (tl_concave) {
            left = min(left, body_min.x - radius + extent);
        } else {
            left = max(left, body_min.x + radius - extent);
        }
    }
    if (radius > 0.0 && x < body_min.x + radius) {
        float sample_x = clamp(x, body_min.x, body_min.x + radius);
        float dx = sample_x - (body_min.x + radius);
        float extent = circle_extent(radius, dx);
        if (tl_concave) {
            top = min(top, body_min.y - radius + extent);
        } else {
            top = max(top, body_min.y + radius - extent);
        }
    }

    radius = r.y;
    if (radius > 0.0 && y < body_min.y + radius) {
        float sample_y = clamp(y, body_min.y, body_min.y + radius);
        float dy = sample_y - (body_min.y + radius);
        float extent = circle_extent(radius, dy);
        if (tr_concave) {
            right = max(right, body_max.x + radius - extent);
        } else {
            right = min(right, body_max.x - radius + extent);
        }
    }
    if (radius > 0.0 && x > body_max.x - radius) {
        float sample_x = clamp(x, body_max.x - radius, body_max.x);
        float dx = sample_x - (body_max.x - radius);
        float extent = circle_extent(radius, dx);
        if (tr_concave) {
            top = min(top, body_min.y - radius + extent);
        } else {
            top = max(top, body_min.y + radius - extent);
        }
    }

    radius = r.z;
    if (radius > 0.0 && y > body_max.y - radius) {
        float sample_y = clamp(y, body_max.y - radius, body_max.y);
        float dy = sample_y - (body_max.y - radius);
        float extent = circle_extent(radius, dy);
        if (br_concave) {
            right = max(right, body_max.x + radius - extent);
        } else {
            right = min(right, body_max.x - radius + extent);
        }
    }
    if (radius > 0.0 && x > body_max.x - radius) {
        float sample_x = clamp(x, body_max.x - radius, body_max.x);
        float dx = sample_x - (body_max.x - radius);
        float extent = circle_extent(radius, dx);
        if (br_concave) {
            bottom = max(bottom, body_max.y + radius - extent);
        } else {
            bottom = min(bottom, body_max.y - radius + extent);
        }
    }

    radius = r.w;
    if (radius > 0.0 && y > body_max.y - radius) {
        float sample_y = clamp(y, body_max.y - radius, body_max.y);
        float dy = sample_y - (body_max.y - radius);
        float extent = circle_extent(radius, dy);
        if (bl_concave) {
            left = min(left, body_min.x - radius + extent);
        } else {
            left = max(left, body_min.x + radius - extent);
        }
    }
    if (radius > 0.0 && x < body_min.x + radius) {
        float sample_x = clamp(x, body_min.x, body_min.x + radius);
        float dx = sample_x - (body_min.x + radius);
        float extent = circle_extent(radius, dx);
        if (bl_concave) {
            bottom = max(bottom, body_max.y + radius - extent);
        } else {
            bottom = min(bottom, body_max.y - radius + extent);
        }
    }

    float boundary_distance = max(max(left - x, x - right), max(top - y, y - bottom));

    // The carved boundary above measures distance along x/y, so on an arc its
    // gradient is not unit length and it creases where the dominant edge term
    // switches; both distort the coverage ramp. A convex corner is a single circle,
    // so use its exact perpendicular distance and keep the corner a true SDF.
    radius = r.x;
    if (!tl_concave && radius > 0.0 && x < body_min.x + radius && y < body_min.y + radius) {
        boundary_distance = max(
            max(x - body_max.x, y - body_max.y),
            length(point - vec2(body_min.x + radius, body_min.y + radius)) - radius
        );
    }

    radius = r.y;
    if (!tr_concave && radius > 0.0 && x > body_max.x - radius && y < body_min.y + radius) {
        boundary_distance = max(
            max(body_min.x - x, y - body_max.y),
            length(point - vec2(body_max.x - radius, body_min.y + radius)) - radius
        );
    }

    radius = r.z;
    if (!br_concave && radius > 0.0 && x > body_max.x - radius && y > body_max.y - radius) {
        boundary_distance = max(
            max(body_min.x - x, body_min.y - y),
            length(point - vec2(body_max.x - radius, body_max.y - radius)) - radius
        );
    }

    radius = r.w;
    if (!bl_concave && radius > 0.0 && x < body_min.x + radius && y > body_max.y - radius) {
        boundary_distance = max(
            max(x - body_max.x, body_min.y - y),
            length(point - vec2(body_min.x + radius, body_max.y - radius)) - radius
        );
    }

    float visual_clip = max(max(-point.x, point.x - size.x), max(-point.y, point.y - size.y));
    return max(boundary_distance, visual_clip);
}

// Analytic edge coverage: the signed distance is normalized by its screen-space
// rate of change, so the transition is one device pixel wide whatever the
// surface scale, node scale, or how fast the field varies along a curve. The
// linear ramp is the exact box-filter coverage of a straight edge, so an edge
// landing on a pixel boundary still gives 100% on the inside pixel and 0% on the
// outside one. A smoothstep window instead pushes partial coverage toward the
// extremes, which reads as stair-stepping on curves.
// At a sharp corner the nearest edge switches between two pixels and the derivatives read too fast or next to nothing;
// a true distance changes as fast as the point itself (point_rate: its slower axis and its faster one), and along a
// smoothed corner no less than 0.7 of that.
float coverage_for(float distance, vec2 point_rate) {
    if (u_no_aa == 1) {
        return 1.0 - step(0.0, distance);
    }
    float pixel_width = clamp(length(vec2(dFdx(distance), dFdy(distance))), max(0.7 * point_rate.x, 1e-5), point_rate.y);
    return clamp(0.5 - distance / pixel_width, 0.0, 1.0);
}

float gradient_segment_t(float position, float start, float end) {
    return clamp((position - start) / max(end - start, 0.0001), 0.0, 1.0);
}

vec4 gradient_fill(float position) {
    vec4 stops = clamp(u_gradient_stops, vec4(0.0), vec4(1.0));
    stops.y = max(stops.y, stops.x);
    stops.z = max(stops.z, stops.y);
    stops.w = max(stops.w, stops.z);

    vec4 c0 = u_gradient_color0;
    vec4 c1 = u_gradient_color1;
    vec4 c2 = u_gradient_color2;
    vec4 c3 = u_gradient_color3;

    if (position <= stops.y) {
        return mix(c0, c1, gradient_segment_t(position, stops.x, stops.y));
    }
    if (position <= stops.z) {
        return mix(c1, c2, gradient_segment_t(position, stops.y, stops.z));
    }
    return mix(c2, c3, gradient_segment_t(position, stops.z, stops.w));
}

// Dash coverage at p: arc length along the rounded outline (clockwise from the top edge after the top-left corner),
// folded into one dash period; the period is stretched so the perimeter holds a whole number of periods.
float dash_mask(vec2 p) {
    if (u_border_dash.x <= 0.0) {
        return 1.0;
    }
    vec2 size = u_rect_size;
    float r = clamp(u_radii.x, 0.0, 0.5 * min(size.x, size.y));
    float w = size.x - 2.0 * r;
    float h = size.y - 2.0 * r;
    float q = 1.5707963 * r;
    float perimeter = 2.0 * (w + h) + 4.0 * q;
    float s;
    bool left = p.x < r;
    bool right = p.x > size.x - r;
    bool top = p.y < r;
    bool bottom = p.y > size.y - r;
    if (top && right) {
        vec2 d = p - vec2(size.x - r, r);
        s = w + r * atan(d.x, -d.y);
    } else if (bottom && right) {
        vec2 d = p - vec2(size.x - r, size.y - r);
        s = w + q + h + r * atan(d.y, d.x);
    } else if (bottom && left) {
        vec2 d = p - vec2(r, size.y - r);
        s = 2.0 * w + 2.0 * q + h + r * atan(-d.x, d.y);
    } else if (top && left) {
        vec2 d = p - vec2(r, r);
        s = 2.0 * w + 3.0 * q + 2.0 * h + r * atan(-d.y, -d.x);
    } else {
        // Straight edges: the nearest one.
        float dt = p.y;
        float db = size.y - p.y;
        float dl = p.x;
        float dr = size.x - p.x;
        float m = min(min(dt, db), min(dl, dr));
        if (m == dt) {
            s = p.x - r;
        } else if (m == dr) {
            s = w + q + (p.y - r);
        } else if (m == db) {
            s = w + 2.0 * q + h + (size.x - r - p.x);
        } else {
            s = 2.0 * w + 3.0 * q + h + (size.y - r - p.y);
        }
    }
    float period = u_border_dash.x + max(u_border_dash.y, 0.0);
    float count = max(1.0, floor(perimeter / period + 0.5));
    period = perimeter / count;
    float dash = period * u_border_dash.x / (u_border_dash.x + max(u_border_dash.y, 0.0));
    float t = mod(s, period);
    float edge = 0.6;
    return smoothstep(0.0, edge, t) * (1.0 - smoothstep(dash - edge, dash, t));
}

void main() {
    float aa = max(u_softness, 0.85);
    vec2 local_point = v_pixel;
    vec2 uv = clamp(local_point / u_rect_size, vec2(0.0), vec2(1.0));

    bool any_concave = u_corner_shapes.x > 0.5 || u_corner_shapes.y > 0.5 || u_corner_shapes.z > 0.5 || u_corner_shapes.w > 0.5;
    bool shadow = u_outer_shadow != 0;
    bool exclusion = shadow && u_shadow_exclusion == 1 && u_shadow_exclusion_size.x > 0.0 && u_shadow_exclusion_size.y > 0.0;
    bool border = !shadow && u_border_width > 0.0 && u_border_color.a > 0.0;
    int shape_count = exclusion ? 3 : (shadow || (border && !any_concave)) ? 2 : 1;

    // The compiler inlines every shape_distance call site. One call in a loop with a
    // uniform trip count cannot unroll, so the shader holds one copy. Shape 0 is the
    // rect, 1 the shadow cutout or the border's inner edge, 2 the shadow exclusion.
    float outer_distance = 0.0;
    float second_distance = 0.0;
    float exclusion_distance = 0.0;
    for (int i = 0; i < shape_count; ++i) {
        vec2 point = local_point;
        vec2 size = u_rect_size;
        vec4 radii = u_radii;
        vec4 corner_shapes = u_corner_shapes;
        vec4 inset = u_logical_inset;
        if (i == 1) {
            if (shadow) {
                point = local_point + u_shadow_cutout_offset;
            } else if (u_invert_fill == 2) {
                // The hole grown by the border's width: what lies between the two is the border.
                radii = u_radii + vec4(u_border_width) * step(vec4(0.001), u_radii);
                inset = u_logical_inset - vec4(u_border_width);
            } else {
                point = local_point - vec2(u_border_width);
                size = max(u_rect_size - vec2(u_border_width * 2.0), vec2(0.0));
                radii = max(u_radii - vec4(u_border_width), vec4(0.0));
                inset = max(u_logical_inset - vec4(u_border_width), vec4(0.0));
            }
        } else if (i == 2) {
            point = local_point + u_shadow_exclusion_offset;
            size = u_shadow_exclusion_size;
            radii = u_shadow_exclusion_radii;
            corner_shapes = u_shadow_exclusion_corner_shapes;
            inset = u_shadow_exclusion_logical_inset;
        }
        float distance = shape_distance(point, size, radii, corner_shapes, inset);
        if (i == 0) {
            outer_distance = distance;
        } else if (i == 1) {
            second_distance = distance;
        } else {
            exclusion_distance = distance;
        }
    }

    // The concave shapes measure along x and y: their distance has no such bound.
    vec2 rates = vec2(length(dFdx(v_pixel)), length(dFdy(v_pixel)));
    vec2 point_rate = any_concave ? vec2(0.0, 1e5) : vec2(min(rates.x, rates.y), max(rates.x, rates.y));
    float outer_coverage = coverage_for(outer_distance, point_rate);
    if (u_invert_fill != 0) outer_coverage = 1.0 - outer_coverage;

    if (shadow) {
        float cutout_aa = 0.85;
        float shadow_outer_coverage = 1.0 - smoothstep(-aa, aa, outer_distance);
        float cutout_mask = u_outer_shadow == 1 ? 1.0 - smoothstep(-cutout_aa, cutout_aa, second_distance) : 0.0;
        float shadow_coverage = shadow_outer_coverage * (1.0 - cutout_mask);
        if (exclusion) {
            float exclusion_mask = 1.0 - smoothstep(-cutout_aa, cutout_aa, exclusion_distance);
            shadow_coverage *= 1.0 - exclusion_mask;
        }
        float out_alpha = u_color.a * shadow_coverage;
        if (out_alpha <= 0.0) {
            discard;
        }
        gl_FragColor = vec4(u_color.rgb * out_alpha, out_alpha);
        return;
    }

    float gradient_pos = clamp(dot(uv, u_gradient_direction), 0.0, 1.0);
    vec4 fill_base;
    if (u_fill_mode == 0) {
        fill_base = vec4(0.0);
    } else if (u_fill_mode == 1) {
        fill_base = u_color;
    } else {
        fill_base = gradient_fill(gradient_pos);
    }

    if (!border) {
        float out_alpha = fill_base.a * outer_coverage;
        if (out_alpha <= 0.0) {
            discard;
        }
        gl_FragColor = vec4(fill_base.rgb * out_alpha, out_alpha);
        return;
    }

    float inner_distance = any_concave ? outer_distance + u_border_width : second_distance;
    float inner_coverage = coverage_for(inner_distance, point_rate);
    if (u_invert_fill == 2) inner_coverage = 1.0 - inner_coverage;

    float dash = dash_mask(local_point);
    if (fill_base.a <= 0.0) {
        float ring_coverage = outer_coverage * (1.0 - inner_coverage) * dash;
        float out_alpha = u_border_color.a * ring_coverage;
        if (out_alpha <= 0.0) {
            discard;
        }
        gl_FragColor = vec4(u_border_color.rgb * out_alpha, out_alpha);
        return;
    }

    // Fill and border occupy disjoint regions: the fill lives where
    // inner_coverage == 1, the border ring lives where inner_coverage == 0.
    // Mix between them so a translucent fill never sits on top of a
    // full-area border backplane (which would mask its opacity).
    // Between dashes the ring shows the fill.
    float border_a = mix(fill_base.a, u_border_color.a, dash);
    vec3 border_pm = mix(fill_base.rgb * fill_base.a, u_border_color.rgb * u_border_color.a, dash);
    vec3 fill_pm = fill_base.rgb * fill_base.a;

    vec3 interior_rgb = mix(border_pm, fill_pm, inner_coverage);
    float interior_a = mix(border_a, fill_base.a, inner_coverage);

    // Apply outer shape mask
    float out_alpha = interior_a * outer_coverage;
    if (out_alpha <= 0.0) {
        discard;
    }

    // Output premultiplied alpha
    gl_FragColor = vec4(interior_rgb * outer_coverage, out_alpha);
}
)";

  // Batched draws: the per-rect uniforms of simple rects come from vertex attributes, and the same fragment shader
  // reads them through varyings. Positions are in NDC, computed on the CPU.
  constexpr char kBatchVertexShaderSource[] = R"(
precision highp float;

attribute vec4 a_position_pixel; // ndc.xy, rect-local pixel.xy
attribute vec4 a_size_border;    // rect size.xy, border width, unused
attribute vec4 a_color;
attribute vec4 a_border_color;
attribute vec4 a_radii;
attribute vec4 a_logical_inset;
varying vec2 v_pixel;
varying vec2 v_rect_size;
varying float v_border_width;
varying vec4 v_color;
varying vec4 v_border_color;
varying vec4 v_radii;
varying vec4 v_logical_inset;

void main() {
    v_pixel = a_position_pixel.zw;
    v_rect_size = a_size_border.xy;
    v_border_width = a_size_border.z;
    v_color = a_color;
    v_border_color = a_border_color;
    v_radii = a_radii;
    v_logical_inset = a_logical_inset;
    gl_Position = vec4(a_position_pixel.xy, 0.0, 1.0);
}
)";

  std::string batchFragmentSource() {
    std::string source = kFragmentShaderSource;
    const std::pair<const char*, const char*> varyings[] = {
        {"uniform vec2 u_rect_size;", "varying vec2 v_rect_size;\n#define u_rect_size v_rect_size"},
        {"uniform vec4 u_color;", "varying vec4 v_color;\n#define u_color v_color"},
        {"uniform vec4 u_border_color;", "varying vec4 v_border_color;\n#define u_border_color v_border_color"},
        {"uniform vec4 u_logical_inset;", "varying vec4 v_logical_inset;\n#define u_logical_inset v_logical_inset"},
        {"uniform vec4 u_radii;", "varying vec4 v_radii;\n#define u_radii v_radii"},
        {"uniform float u_border_width;", "varying float v_border_width;\n#define u_border_width v_border_width"},
    };
    // The values batchable() fixes become constants, so the compiler drops gradients, dashes and shadows.
    const std::pair<const char*, const char*> constants[] = {
        {"uniform int u_fill_mode;", "const int u_fill_mode = 1;"},
        {"uniform vec4 u_corner_shapes;", "const vec4 u_corner_shapes = vec4(0.0);"},
        {"uniform int u_no_aa;", "const int u_no_aa = 0;"},
        {"uniform int u_invert_fill;", "const int u_invert_fill = 0;"},
        {"uniform vec2 u_border_dash;", "const vec2 u_border_dash = vec2(0.0);"},
        {"uniform int u_outer_shadow;", "const int u_outer_shadow = 0;"},
        {"uniform int u_shadow_exclusion;", "const int u_shadow_exclusion = 0;"},
    };
    for (const auto& [from, to] : constants) {
      const std::size_t at = source.find(from);
      if (at == std::string::npos) {
        throw std::runtime_error("rect batch shader: uniform not found");
      }
      source.replace(at, std::strlen(from), to);
    }
    for (const auto& [from, to] : varyings) {
      const std::size_t at = source.find(from);
      if (at == std::string::npos) {
        throw std::runtime_error("rect batch shader: uniform not found");
      }
      source.replace(at, std::strlen(from), to);
    }
    return smooth_corner::fragment(source.c_str());
  }

  constexpr std::size_t kBatchFloatsPerVertex = 24;

} // namespace

bool RectProgram::batchable(const RoundedRectStyle& style) noexcept {
  const auto convex = [](const CornerShapes& c) {
    return c.tl == CornerShape::Convex && c.tr == CornerShape::Convex && c.br == CornerShape::Convex
        && c.bl == CornerShape::Convex;
  };
  return style.fillMode == FillMode::Solid && convex(style.corners) && !style.noAa && !style.invertFill
      && style.borderDash <= 0.0F && style.outerShadow == OuterShadow::None && !style.shadowExclusion;
}

bool RectProgram::paints(float width, float height, const RoundedRectStyle& style) noexcept {
  return width > 0.0F && height > 0.0F && (style.fill.a > 0.0F || (style.borderWidth > 0.0F && style.border.a > 0.0F));
}

float RectProgram::batchPadding(const RoundedRectStyle& style) noexcept {
  return std::max(style.borderWidth + style.softness + 2.0F, 2.0F);
}

bool RectProgram::isBare(const RoundedRectStyle& style) noexcept {
  const auto& r = style.radius;
  const auto& inset = style.logicalInset;
  return r.tl <= 0.0F
      && r.tr <= 0.0F
      && r.br <= 0.0F
      && r.bl <= 0.0F
      && style.softness <= 0.0F
      && (style.borderWidth <= 0.0F || style.border.a <= 0.0F)
      && inset.left <= 0.0F
      && inset.top <= 0.0F
      && inset.right <= 0.0F
      && inset.bottom <= 0.0F;
}

std::optional<DamageRect> RectProgram::interior(float width, float height, const RoundedRectStyle& style) noexcept {
  // Distance from each side inside which the shader result can differ from the plain fill: inset, border, the
  // smoothed corner extent (smooth_rounded_box: e <= r * (1 + 0.88 s)) and the antialiasing ramp.
  const float cornerScale = 1.0F + 0.88F * static_cast<float>(Tokens::radiusSmoothing);
  const auto& r = style.radius;
  const auto& inset = style.logicalInset;
  const float edge = style.borderWidth + 2.0F;
  const DamageRect box{
      std::max(inset.left, 0.0F) + std::max({r.tl, r.bl, 0.0F}) * cornerScale + edge,
      std::max(inset.top, 0.0F) + std::max({r.tl, r.tr, 0.0F}) * cornerScale + edge,
      width - std::max(inset.right, 0.0F) - std::max({r.tr, r.br, 0.0F}) * cornerScale - edge,
      height - std::max(inset.bottom, 0.0F) - std::max({r.bl, r.br, 0.0F}) * cornerScale - edge
  };
  // Below this size the extra eight quads cost more than the cheap pixels save.
  constexpr float kMinInterior = 32.0F;
  return box.x1 - box.x0 >= kMinInterior && box.y1 - box.y0 >= kMinInterior ? std::optional(box) : std::nullopt;
}

void RectProgram::appendBatched(
    std::vector<float>& out, const ClipSpace& space, float width, float height, const RoundedRectStyle& style,
    const Mat3& transform, const std::optional<DamageRect>& without, const std::optional<DamageRect>& inside
) {
  if (!paints(width, height, style)) {
    return;
  }
  const float padding = batchPadding(style);
  const auto& r = style.radius;
  const auto& inset = style.logicalInset;
  const auto& m = transform.m;
  const auto vertex = [&](float lx, float ly) {
    out.insert(
        out.end(),
        {
            space.x(m[0] * lx + m[3] * ly + m[6]),
            space.y(m[1] * lx + m[4] * ly + m[7]),
            lx,
            ly,
            width,
            height,
            style.borderWidth,
            0.0F,
            style.fill.r,
            style.fill.g,
            style.fill.b,
            style.fill.a,
            style.border.r,
            style.border.g,
            style.border.b,
            style.border.a,
            r.tl,
            r.tr,
            r.br,
            r.bl,
            inset.left,
            inset.top,
            inset.right,
            inset.bottom,
        }
    );
  };
  const auto quad = [&](float x0, float y0, float x1, float y1) {
    if (inside) {
      x0 = std::max(x0, inside->x0);
      y0 = std::max(y0, inside->y0);
      x1 = std::min(x1, inside->x1);
      y1 = std::min(y1, inside->y1);
      if (x1 <= x0 || y1 <= y0) {
        return;
      }
    }
    vertex(x0, y0);
    vertex(x1, y0);
    vertex(x0, y1);
    vertex(x0, y1);
    vertex(x1, y0);
    vertex(x1, y1);
  };
  if (!without) {
    quad(-padding, -padding, width + padding, height + padding);
    return;
  }
  // The ring of a 3x3 grid on shared vertices: no T-junctions, so no pixel is drawn twice or missed.
  const std::array<float, 4> xs{-padding, without->x0, without->x1, width + padding};
  const std::array<float, 4> ys{-padding, without->y0, without->y1, height + padding};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t col = 0; col < 3; ++col) {
      if (row != 1 || col != 1) {
        quad(xs[col], ys[row], xs[col + 1], ys[row + 1]);
      }
    }
  }
}

void RectProgram::drawBatched(const std::vector<float>& vertices) const {
  const BatchProgram& batch = m_batchPrograms[ShaderProgram::hasClips() ? 1 : 0];
  if (!batch.program.isValid() || vertices.empty()) {
    return;
  }
  batch.program.use();
  constexpr auto stride = static_cast<GLsizei>(kBatchFloatsPerVertex * sizeof(float));
  for (std::size_t i = 0; i < batch.attributes.size(); ++i) {
    const auto attr = static_cast<GLuint>(batch.attributes[i]);
    glVertexAttribPointer(attr, 4, GL_FLOAT, GL_FALSE, stride, vertices.data() + i * 4);
    glEnableVertexAttribArray(attr);
  }
  glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size() / kBatchFloatsPerVertex));
  for (const GLint attr : batch.attributes) {
    glDisableVertexAttribArray(static_cast<GLuint>(attr));
  }
}

void RectProgram::ensureBatchInitialized() {
  const bool clips = ShaderProgram::hasClips();
  BatchProgram& batch = m_batchPrograms[clips ? 1 : 0];
  if (batch.program.isValid()) {
    return;
  }
  const std::string fragment = batchFragmentSource();
  batch.program.create(
      kBatchVertexShaderSource, fragment.c_str(), clips ? ShaderProgram::Clips::Cut : ShaderProgram::Clips::Ignore
  );
  const GLuint id = batch.program.id();
  const char* names[] = {"a_position_pixel", "a_size_border", "a_color", "a_border_color", "a_radii", "a_logical_inset"};
  for (std::size_t i = 0; i < batch.attributes.size(); ++i) {
    batch.attributes[i] = glGetAttribLocation(id, names[i]);
    if (batch.attributes[i] < 0) {
      throw std::runtime_error("failed to query rect batch shader attributes");
    }
  }
}

void RectProgram::ensureInitialized() {
  if (m_program.isValid()) {
    return;
  }

  m_program.create(kVertexShaderSource, smooth_corner::fragment(kFragmentShaderSource).c_str());
  m_positionLocation = glGetAttribLocation(m_program.id(), "a_position");
  m_surfaceSizeLocation = glGetUniformLocation(m_program.id(), "u_surface_size");
  m_quadSizeLocation = glGetUniformLocation(m_program.id(), "u_quad_size");
  m_rectOriginLocation = glGetUniformLocation(m_program.id(), "u_rect_origin");
  m_rectSizeLocation = glGetUniformLocation(m_program.id(), "u_rect_size");
  m_colorLocation = glGetUniformLocation(m_program.id(), "u_color");
  m_borderColorLocation = glGetUniformLocation(m_program.id(), "u_border_color");
  m_fillModeLocation = glGetUniformLocation(m_program.id(), "u_fill_mode");
  m_gradientDirectionLocation = glGetUniformLocation(m_program.id(), "u_gradient_direction");
  m_gradientStopsLocation = glGetUniformLocation(m_program.id(), "u_gradient_stops");
  m_gradientColor0Location = glGetUniformLocation(m_program.id(), "u_gradient_color0");
  m_gradientColor1Location = glGetUniformLocation(m_program.id(), "u_gradient_color1");
  m_gradientColor2Location = glGetUniformLocation(m_program.id(), "u_gradient_color2");
  m_gradientColor3Location = glGetUniformLocation(m_program.id(), "u_gradient_color3");
  m_cornerShapesLocation = glGetUniformLocation(m_program.id(), "u_corner_shapes");
  m_logicalInsetLocation = glGetUniformLocation(m_program.id(), "u_logical_inset");
  m_radiiLocation = glGetUniformLocation(m_program.id(), "u_radii");
  m_softnessLocation = glGetUniformLocation(m_program.id(), "u_softness");
  m_noAaLocation = glGetUniformLocation(m_program.id(), "u_no_aa");
  m_invertFillLocation = glGetUniformLocation(m_program.id(), "u_invert_fill");
  m_borderWidthLocation = glGetUniformLocation(m_program.id(), "u_border_width");
  m_borderDashLocation = glGetUniformLocation(m_program.id(), "u_border_dash");
  m_outerShadowLocation = glGetUniformLocation(m_program.id(), "u_outer_shadow");
  m_shadowCutoutOffsetLocation = glGetUniformLocation(m_program.id(), "u_shadow_cutout_offset");
  m_shadowExclusionLocation = glGetUniformLocation(m_program.id(), "u_shadow_exclusion");
  m_shadowExclusionOffsetLocation = glGetUniformLocation(m_program.id(), "u_shadow_exclusion_offset");
  m_shadowExclusionSizeLocation = glGetUniformLocation(m_program.id(), "u_shadow_exclusion_size");
  m_shadowExclusionCornerShapesLocation = glGetUniformLocation(m_program.id(), "u_shadow_exclusion_corner_shapes");
  m_shadowExclusionLogicalInsetLocation = glGetUniformLocation(m_program.id(), "u_shadow_exclusion_logical_inset");
  m_shadowExclusionRadiiLocation = glGetUniformLocation(m_program.id(), "u_shadow_exclusion_radii");
  m_transformLocation = glGetUniformLocation(m_program.id(), "u_transform");

  if (m_positionLocation < 0
      || m_surfaceSizeLocation < 0
      || m_quadSizeLocation < 0
      || m_rectOriginLocation < 0
      || m_rectSizeLocation < 0
      || m_colorLocation < 0
      || m_borderColorLocation < 0
      || m_fillModeLocation < 0
      || m_gradientDirectionLocation < 0
      || m_radiiLocation < 0
      || m_softnessLocation < 0
      || m_gradientStopsLocation < 0
      || m_gradientColor0Location < 0
      || m_gradientColor1Location < 0
      || m_gradientColor2Location < 0
      || m_gradientColor3Location < 0
      || m_invertFillLocation < 0
      || m_noAaLocation < 0
      || m_cornerShapesLocation < 0
      || m_logicalInsetLocation < 0
      || m_borderWidthLocation < 0
      || m_borderDashLocation < 0
      || m_outerShadowLocation < 0
      || m_shadowCutoutOffsetLocation < 0
      || m_shadowExclusionLocation < 0
      || m_shadowExclusionOffsetLocation < 0
      || m_shadowExclusionSizeLocation < 0
      || m_shadowExclusionCornerShapesLocation < 0
      || m_shadowExclusionLogicalInsetLocation < 0
      || m_shadowExclusionRadiiLocation < 0
      || m_transformLocation < 0) {
    throw std::runtime_error("failed to query rounded-rect shader locations");
  }
}

void RectProgram::destroy() {
  m_program.destroy();
  for (BatchProgram& batch : m_batchPrograms) {
    batch.program.destroy();
  }
  m_positionLocation = -1;
  m_surfaceSizeLocation = -1;
  m_quadSizeLocation = -1;
  m_rectOriginLocation = -1;
  m_rectSizeLocation = -1;
  m_colorLocation = -1;
  m_borderColorLocation = -1;
  m_fillModeLocation = -1;
  m_gradientDirectionLocation = -1;
  m_gradientStopsLocation = -1;
  m_gradientColor0Location = -1;
  m_gradientColor1Location = -1;
  m_gradientColor2Location = -1;
  m_gradientColor3Location = -1;
  m_cornerShapesLocation = -1;
  m_logicalInsetLocation = -1;
  m_radiiLocation = -1;
  m_softnessLocation = -1;
  m_noAaLocation = -1;
  m_invertFillLocation = -1;
  m_borderWidthLocation = -1;
  m_borderDashLocation = -1;
  m_outerShadowLocation = -1;
  m_shadowCutoutOffsetLocation = -1;
  m_shadowExclusionLocation = -1;
  m_shadowExclusionOffsetLocation = -1;
  m_shadowExclusionSizeLocation = -1;
  m_shadowExclusionCornerShapesLocation = -1;
  m_shadowExclusionLogicalInsetLocation = -1;
  m_shadowExclusionRadiiLocation = -1;
  m_transformLocation = -1;
}

void RectProgram::abandon() noexcept {
  m_program.abandon();
  for (BatchProgram& batch : m_batchPrograms) {
    batch.program.abandon();
  }
}

void RectProgram::draw(
    float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
    const Mat3& transform
) const {
  if (!m_program.isValid() || width <= 0.0F || height <= 0.0F) {
    return;
  }

  const std::array<GLfloat, 12> vertices = {
      0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F, 1.0F,
  };

  const float padding = std::max(style.borderWidth + style.softness + 2.0F, 2.0F);
  const float quadWidth = width + padding * 2.0F;
  const float quadHeight = height + padding * 2.0F;
  const float rectOrigin = padding;
  const Mat3 quadTransform = transform * Mat3::translation(-padding, -padding);

  m_program.use();
  glUniform2f(m_surfaceSizeLocation, surfaceWidth, surfaceHeight);
  glUniform2f(m_quadSizeLocation, quadWidth, quadHeight);
  glUniform2f(m_rectOriginLocation, rectOrigin, rectOrigin);
  glUniform2f(m_rectSizeLocation, width, height);
  glUniform4f(m_colorLocation, style.fill.r, style.fill.g, style.fill.b, style.fill.a);
  glUniform4f(m_borderColorLocation, style.border.r, style.border.g, style.border.b, style.border.a);
  int fillMode = 0;
  if (style.fillMode == FillMode::Solid) {
    fillMode = 1;
  } else if (style.fillMode == FillMode::LinearGradient) {
    fillMode = 2;
  }
  glUniform1i(m_fillModeLocation, fillMode);
  glUniform2f(
      m_gradientDirectionLocation, style.gradientDirection == GradientDirection::Horizontal ? 1.0F : 0.0F,
      style.gradientDirection == GradientDirection::Vertical ? 1.0F : 0.0F
  );
  const auto& stop0 = style.gradientStops[0];
  const auto& stop1 = style.gradientStops[1];
  const auto& stop2 = style.gradientStops[2];
  const auto& stop3 = style.gradientStops[3];
  glUniform4f(m_gradientStopsLocation, stop0.position, stop1.position, stop2.position, stop3.position);
  glUniform4f(m_gradientColor0Location, stop0.color.r, stop0.color.g, stop0.color.b, stop0.color.a);
  glUniform4f(m_gradientColor1Location, stop1.color.r, stop1.color.g, stop1.color.b, stop1.color.a);
  glUniform4f(m_gradientColor2Location, stop2.color.r, stop2.color.g, stop2.color.b, stop2.color.a);
  glUniform4f(m_gradientColor3Location, stop3.color.r, stop3.color.g, stop3.color.b, stop3.color.a);
  const auto cornerShapeValue = [](CornerShape shape) { return shape == CornerShape::Concave ? 1.0F : 0.0F; };
  glUniform4f(
      m_cornerShapesLocation, cornerShapeValue(style.corners.tl), cornerShapeValue(style.corners.tr),
      cornerShapeValue(style.corners.br), cornerShapeValue(style.corners.bl)
  );
  glUniform4f(
      m_logicalInsetLocation, style.logicalInset.left, style.logicalInset.top, style.logicalInset.right,
      style.logicalInset.bottom
  );
  glUniform4f(m_radiiLocation, style.radius.tl, style.radius.tr, style.radius.br, style.radius.bl);
  glUniform1f(m_softnessLocation, style.softness);
  glUniform1i(m_noAaLocation, style.noAa ? 1 : 0);
  glUniform1i(m_invertFillLocation, style.invertFill ? (style.borderRoundHole ? 2 : 1) : 0);
  glUniform1f(m_borderWidthLocation, style.borderWidth);
  glUniform2f(m_borderDashLocation, style.borderDash, style.borderGap);
  glUniform1i(m_outerShadowLocation, static_cast<int>(style.outerShadow));
  glUniform2f(m_shadowCutoutOffsetLocation, style.shadowCutoutOffsetX, style.shadowCutoutOffsetY);
  glUniform1i(m_shadowExclusionLocation, style.shadowExclusion ? 1 : 0);
  glUniform2f(m_shadowExclusionOffsetLocation, style.shadowExclusionOffsetX, style.shadowExclusionOffsetY);
  glUniform2f(m_shadowExclusionSizeLocation, style.shadowExclusionWidth, style.shadowExclusionHeight);
  glUniform4f(
      m_shadowExclusionCornerShapesLocation, cornerShapeValue(style.shadowExclusionCorners.tl),
      cornerShapeValue(style.shadowExclusionCorners.tr), cornerShapeValue(style.shadowExclusionCorners.br),
      cornerShapeValue(style.shadowExclusionCorners.bl)
  );
  glUniform4f(
      m_shadowExclusionLogicalInsetLocation, style.shadowExclusionLogicalInset.left,
      style.shadowExclusionLogicalInset.top, style.shadowExclusionLogicalInset.right,
      style.shadowExclusionLogicalInset.bottom
  );
  glUniform4f(
      m_shadowExclusionRadiiLocation, style.shadowExclusionRadius.tl, style.shadowExclusionRadius.tr,
      style.shadowExclusionRadius.br, style.shadowExclusionRadius.bl
  );
  glUniformMatrix3fv(m_transformLocation, 1, GL_FALSE, quadTransform.m.data());
  const auto posAttr = static_cast<GLuint>(m_positionLocation);
  glVertexAttribPointer(posAttr, 2, GL_FLOAT, GL_FALSE, 0, vertices.data());
  glEnableVertexAttribArray(posAttr);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glDisableVertexAttribArray(posAttr);
}
