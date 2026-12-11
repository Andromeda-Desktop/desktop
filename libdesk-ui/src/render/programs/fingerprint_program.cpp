#include "render/programs/fingerprint_program.h"

#include "render/core/render_styles.h"

#include <array>
#include <numbers>
#include <stdexcept>

namespace {

  // Ridge segments in the unit square (-1..1, y down). A ridge lies on ring `radius` of the whorl: an ellipse of
  // axes AXES * radius (see the shader) whose centre sits lower for the inner rings (`whorl`), so the ridges crowd at
  // the bottom as on a print. Angles in degrees, clockwise from the top; an arc may run past 180 (it wraps under the
  // core). Segments fill in this order: the core first, then outward.
  struct Segment {
    float radius;
    float startDeg;
    float endDeg;
    bool whorl = true;
  };
  constexpr std::array<Segment, 23> kSegments{{
      {.radius = 0.09F, .startDeg = -150.0F, .endDeg = 170.0F},
      {.radius = 0.18F, .startDeg = -170.0F, .endDeg = -25.0F},
      {.radius = 0.18F, .startDeg = 5.0F, .endDeg = 200.0F},
      {.radius = 0.27F, .startDeg = -120.0F, .endDeg = 95.0F},
      {.radius = 0.27F, .startDeg = 120.0F, .endDeg = 215.0F},
      {.radius = 0.36F, .startDeg = -160.0F, .endDeg = -40.0F},
      {.radius = 0.36F, .startDeg = -15.0F, .endDeg = 150.0F},
      {.radius = 0.36F, .startDeg = 175.0F, .endDeg = 190.0F},
      {.radius = 0.45F, .startDeg = -110.0F, .endDeg = 60.0F},
      {.radius = 0.45F, .startDeg = 85.0F, .endDeg = 235.0F},
      {.radius = 0.54F, .startDeg = -165.0F, .endDeg = -75.0F},
      {.radius = 0.54F, .startDeg = -50.0F, .endDeg = 110.0F},
      {.radius = 0.54F, .startDeg = 135.0F, .endDeg = 200.0F},
      {.radius = 0.63F, .startDeg = -130.0F, .endDeg = 20.0F},
      {.radius = 0.63F, .startDeg = 45.0F, .endDeg = 170.0F},
      {.radius = 0.63F, .startDeg = 195.0F, .endDeg = 215.0F},
      {.radius = 0.72F, .startDeg = -150.0F, .endDeg = -55.0F},
      {.radius = 0.72F, .startDeg = -30.0F, .endDeg = 140.0F},
      {.radius = 0.72F, .startDeg = 160.0F, .endDeg = 200.0F},
      {.radius = 0.81F, .startDeg = -125.0F, .endDeg = 35.0F},
      {.radius = 0.81F, .startDeg = 60.0F, .endDeg = 155.0F},
      {.radius = 0.90F, .startDeg = -100.0F, .endDeg = -20.0F},
      {.radius = 0.90F, .startDeg = 5.0F, .endDeg = 110.0F},
  }};

  constexpr char kVertexShaderSource[] = R"(
precision highp float;

attribute vec2 a_position;
uniform vec2 u_surface_size;
uniform vec2 u_rect_size;
uniform mat3 u_transform;
varying vec2 v_pixel;

vec2 to_ndc(vec2 pixel_pos) {
    vec2 normalized = pixel_pos / u_surface_size;
    return vec2(normalized.x * 2.0 - 1.0, 1.0 - normalized.y * 2.0);
}

void main() {
    vec2 local = a_position * u_rect_size;
    vec3 pixel = u_transform * vec3(local, 1.0);
    v_pixel = local;
    gl_Position = vec4(to_ndc(pixel.xy), 0.0, 1.0);
}
)";

  // Distance to each ridge arc (an ellipse arc, round caps at the ends). The nearest ridge decides the colour: fill
  // up to its share of progress, track after. u_glow adds a soft accent halo around the filled ridges.
  constexpr char kFragmentShaderSource[] = R"(
precision highp float;

#define MAX_SEGMENTS 28

uniform vec2 u_rect_size;
uniform vec4 u_track;
uniform vec4 u_fill;
uniform float u_stroke;
uniform float u_progress;
uniform float u_glow;
// radius, start angle, end angle (radians), 1 = a whorl ring (centre shifts with the radius).
uniform vec4 u_segments[MAX_SEGMENTS];
uniform float u_segment_count;
varying vec2 v_pixel;

const vec2 CENTER = vec2(0.0, -0.04);
const vec2 AXES = vec2(0.74, 0.9);
const float TWO_PI = 6.28318530718;

void main() {
    // The print fills 90 % of the node: the rest is room for the glow.
    float unit = min(u_rect_size.x, u_rect_size.y) * 0.5 * 0.9;
    vec2 q = (v_pixel - u_rect_size * 0.5) / unit;

    float best = 1e6;
    float bestMask = 0.0;
    for (int i = 0; i < MAX_SEGMENTS; ++i) {
        if (float(i) >= u_segment_count) {
            break;
        }
        vec4 segment = u_segments[i];
        float r = segment.x;
        float a0 = segment.y;
        float a1 = segment.z;
        vec2 center = CENTER + segment.w * vec2(-0.05 * r, 0.08 - 0.16 * r);
        vec2 axes = AXES * r;
        vec2 e = (q - center) / axes;
        float len = max(length(e), 1e-4);
        float theta = atan(e.x, -e.y);
        if (theta < a0) {
            theta += TWO_PI;
        }
        float d;
        float t;
        if (theta <= a1) {
            // |f| / |grad f| for f = length(e) - 1: the distance to the ellipse.
            d = abs(len - 1.0) / max(length((e / len) / axes), 1e-4);
            t = (theta - a0) / (a1 - a0);
        } else {
            vec2 p0 = center + vec2(sin(a0), -cos(a0)) * axes;
            vec2 p1 = center + vec2(sin(a1), -cos(a1)) * axes;
            float d0 = length(q - p0);
            float d1 = length(q - p1);
            d = min(d0, d1);
            t = d0 < d1 ? 0.0 : 1.0;
        }
        if (d < best) {
            best = d;
            float fill = clamp(u_progress * u_segment_count - float(i), 0.0, 1.0);
            float lengthPx = (a1 - a0) * (axes.x + axes.y) * 0.5 * unit;
            if (fill <= 0.0) {
                bestMask = 0.0;
            } else if (fill >= 1.0) {
                bestMask = 1.0;
            } else {
                bestMask = clamp((fill - t) * lengthPx + 0.5, 0.0, 1.0);
            }
        }
    }

    float halfStroke = u_stroke * 0.5;
    float distPx = best * unit;
    float coverage = clamp(halfStroke - distPx + 0.5, 0.0, 1.0);
    vec4 color = mix(u_track, u_fill, bestMask);
    color.rgb = mix(color.rgb, vec3(1.0), 0.15 * u_glow * bestMask);
    float strokeAlpha = coverage * color.a;
    float halo = u_glow * bestMask * 0.42 * exp(-max(distPx - halfStroke, 0.0) / (u_stroke * 2.2)) * (1.0 - coverage);
    float haloAlpha = halo * u_fill.a;
    float alpha = strokeAlpha + haloAlpha;
    if (alpha <= 0.0) {
        discard;
    }
    gl_FragColor = vec4(color.rgb * strokeAlpha + u_fill.rgb * haloAlpha, alpha);
}
)";

  constexpr float kDegToRad = std::numbers::pi_v<float> / 180.0F;

} // namespace

void FingerprintProgram::ensureInitialized() {
  if (m_program.isValid()) {
    return;
  }

  m_program.create(kVertexShaderSource, kFragmentShaderSource);
  m_positionLocation = glGetAttribLocation(m_program.id(), "a_position");
  m_surfaceSizeLocation = glGetUniformLocation(m_program.id(), "u_surface_size");
  m_rectSizeLocation = glGetUniformLocation(m_program.id(), "u_rect_size");
  m_trackLocation = glGetUniformLocation(m_program.id(), "u_track");
  m_fillLocation = glGetUniformLocation(m_program.id(), "u_fill");
  m_strokeLocation = glGetUniformLocation(m_program.id(), "u_stroke");
  m_progressLocation = glGetUniformLocation(m_program.id(), "u_progress");
  m_glowLocation = glGetUniformLocation(m_program.id(), "u_glow");
  m_segmentsLocation = glGetUniformLocation(m_program.id(), "u_segments");
  m_segmentCountLocation = glGetUniformLocation(m_program.id(), "u_segment_count");
  m_transformLocation = glGetUniformLocation(m_program.id(), "u_transform");

  if (m_positionLocation < 0
      || m_surfaceSizeLocation < 0
      || m_rectSizeLocation < 0
      || m_trackLocation < 0
      || m_fillLocation < 0
      || m_strokeLocation < 0
      || m_progressLocation < 0
      || m_glowLocation < 0
      || m_segmentsLocation < 0
      || m_segmentCountLocation < 0
      || m_transformLocation < 0) {
    throw std::runtime_error("failed to query fingerprint shader locations");
  }
}

void FingerprintProgram::destroy() {
  m_program.destroy();
  m_positionLocation = -1;
  m_surfaceSizeLocation = -1;
  m_rectSizeLocation = -1;
  m_trackLocation = -1;
  m_fillLocation = -1;
  m_strokeLocation = -1;
  m_progressLocation = -1;
  m_glowLocation = -1;
  m_segmentsLocation = -1;
  m_segmentCountLocation = -1;
  m_transformLocation = -1;
}

void FingerprintProgram::abandon() noexcept { m_program.abandon(); }

void FingerprintProgram::draw(
    float surfaceWidth, float surfaceHeight, float width, float height, const FingerprintStyle& style,
    const Mat3& transform
) const {
  if (!m_program.isValid() || width <= 0.0F || height <= 0.0F) {
    return;
  }

  static const std::array<GLfloat, kSegments.size() * 4> segments = [] {
    std::array<GLfloat, kSegments.size() * 4> packed{};
    for (std::size_t i = 0; i < kSegments.size(); ++i) {
      packed[(i * 4) + 0] = kSegments[i].radius;
      packed[(i * 4) + 1] = kSegments[i].startDeg * kDegToRad;
      packed[(i * 4) + 2] = kSegments[i].endDeg * kDegToRad;
      packed[(i * 4) + 3] = kSegments[i].whorl ? 1.0F : 0.0F;
    }
    return packed;
  }();

  const std::array<GLfloat, 12> vertices = {
      0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F, 1.0F,
  };

  glUseProgram(m_program.id());
  glUniform2f(m_surfaceSizeLocation, surfaceWidth, surfaceHeight);
  glUniform2f(m_rectSizeLocation, width, height);
  glUniform4f(m_trackLocation, style.track.r, style.track.g, style.track.b, style.track.a);
  glUniform4f(m_fillLocation, style.fill.r, style.fill.g, style.fill.b, style.fill.a);
  glUniform1f(m_strokeLocation, style.stroke);
  glUniform1f(m_progressLocation, style.progress);
  glUniform1f(m_glowLocation, style.glow);
  glUniform4fv(m_segmentsLocation, static_cast<GLsizei>(kSegments.size()), segments.data());
  glUniform1f(m_segmentCountLocation, static_cast<float>(kSegments.size()));
  glUniformMatrix3fv(m_transformLocation, 1, GL_FALSE, transform.m.data());
  const auto posAttr = static_cast<GLuint>(m_positionLocation);
  glVertexAttribPointer(posAttr, 2, GL_FLOAT, GL_FALSE, 0, vertices.data());
  glEnableVertexAttribArray(posAttr);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glDisableVertexAttribArray(posAttr);
}
