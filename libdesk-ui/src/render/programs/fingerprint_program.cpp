#include "render/programs/fingerprint_program.h"

#include "render/core/render_styles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <stdexcept>

namespace {

  // An arc of an ellipse in the unit square (-1..1, y down): centre, axes, and its start and end angles in degrees,
  // clockwise from the top. The start lies in -180..180 (the shader wraps an angle once); the end may run past 180.
  // The arcs of a figure fill in table order.
  struct Arc {
    float centerX;
    float centerY;
    float axisX;
    float axisY;
    float startDeg;
    float endDeg;
  };

  // A fingerprint ridge lies on ring `radius` of the whorl: an ellipse whose centre sits lower for the inner rings, so
  // the ridges crowd at the bottom as on a print. The core fills first, then outward.
  constexpr Arc ridge(float radius, float startDeg, float endDeg) {
    return {.centerX = -0.05F * radius,
            .centerY = -0.04F + 0.08F - 0.16F * radius,
            .axisX = 0.74F * radius,
            .axisY = 0.9F * radius,
            .startDeg = startDeg,
            .endDeg = endDeg};
  }
  constexpr std::array<Arc, 23> kFingerprintArcs{{
      ridge(0.09F, -150.0F, 170.0F), ridge(0.18F, -170.0F, -25.0F), ridge(0.18F, 5.0F, 200.0F),
      ridge(0.27F, -120.0F, 95.0F),  ridge(0.27F, 120.0F, 215.0F),  ridge(0.36F, -160.0F, -40.0F),
      ridge(0.36F, -15.0F, 150.0F),  ridge(0.36F, 175.0F, 190.0F),  ridge(0.45F, -110.0F, 60.0F),
      ridge(0.45F, 85.0F, 235.0F),   ridge(0.54F, -165.0F, -75.0F), ridge(0.54F, -50.0F, 110.0F),
      ridge(0.54F, 135.0F, 200.0F),  ridge(0.63F, -130.0F, 20.0F),  ridge(0.63F, 45.0F, 170.0F),
      ridge(0.63F, 195.0F, 215.0F),  ridge(0.72F, -150.0F, -55.0F), ridge(0.72F, -30.0F, 140.0F),
      ridge(0.72F, 160.0F, 200.0F),  ridge(0.81F, -125.0F, 35.0F),  ridge(0.81F, 60.0F, 155.0F),
      ridge(0.90F, -100.0F, -20.0F), ridge(0.90F, 5.0F, 110.0F),
  }};

  // One dash of the scan ring around the face: twelve of them, clockwise from the top.
  constexpr Arc scanDash(int index) {
    const float turn = -9.0F + 30.0F * static_cast<float>(index);
    const float start = turn > 180.0F ? turn - 360.0F : turn;
    return {.centerX = 0.0F, .centerY = 0.0F, .axisX = 0.92F, .axisY = 0.92F, .startDeg = start, .endDeg = start + 18.0F};
  }
  // The mouth of the face for `smile` 0..1: an arc of a circle through the two corners of the mouth that dips by
  // `smile` of the full depth, so 0 is a level line (an arc too shallow to see) and 1 the full smile. The corners rise
  // a little as it curves.
  Arc mouthArc(float smile) {
    constexpr float kHalfWidth = 0.37F;
    constexpr float kFullDepth = 0.14F;
    constexpr float kLevelY = 0.33F;
    constexpr float kCornerRise = 0.05F;
    const float amount = std::clamp(smile, 0.0F, 1.0F);
    const float depth = std::max(0.004F, kFullDepth * amount);
    const float radius = (kHalfWidth * kHalfWidth + depth * depth) / (2.0F * depth);
    const float cornerY = kLevelY - kCornerRise * amount;
    const float halfSpan = std::asin(kHalfWidth / radius) * 180.0F / std::numbers::pi_v<float>;
    return {.centerX = 0.0F,
            .centerY = cornerY + depth - radius,
            .axisX = radius,
            .axisY = radius,
            .startDeg = 180.0F - halfSpan,
            .endDeg = 180.0F + halfSpan};
  }

  // The features of a face inside a ring of scan dashes; the ring stands for the head. The ring fills dash by dash as
  // the scan goes on, then the face itself: the eyes, the nose and the mouth. The mouth is the last arc: draw() puts
  // mouthArc(style.smile) in its place.
  constexpr std::array<Arc, 16> kFaceArcs{{
      scanDash(0), scanDash(1), scanDash(2), scanDash(3), scanDash(4),  scanDash(5),
      scanDash(6), scanDash(7), scanDash(8), scanDash(9), scanDash(10), scanDash(11),
      // The eyes: upright strokes, each a short arc of a wide circle (near straight) at x = -0.3 and 0.3.
      {.centerX = -0.9F, .centerY = -0.32F, .axisX = 0.6F, .axisY = 0.6F, .startDeg = 81.5F, .endDeg = 98.5F},
      {.centerX = 0.9F, .centerY = -0.32F, .axisX = 0.6F, .axisY = 0.6F, .startDeg = -98.5F, .endDeg = -81.5F},
      // The nose: down the bridge and hooked back at the tip.
      {.centerX = -0.07F, .centerY = -0.1F, .axisX = 0.09F, .axisY = 0.28F, .startDeg = 38.0F, .endDeg = 212.0F},
      {},
  }};

  constexpr float kDegToRad = std::numbers::pi_v<float> / 180.0F;

  // The uniforms of a figure: {centre, axes} and {start, end in radians} per arc.
  template <std::size_t N> struct PackedArcs {
    std::array<GLfloat, N * 4> shapes{};
    std::array<GLfloat, N * 2> spans{};
  };
  template <std::size_t N> constexpr PackedArcs<N> pack(const std::array<Arc, N>& arcs) {
    PackedArcs<N> packed;
    for (std::size_t i = 0; i < N; ++i) {
      packed.shapes[(i * 4) + 0] = arcs[i].centerX;
      packed.shapes[(i * 4) + 1] = arcs[i].centerY;
      packed.shapes[(i * 4) + 2] = arcs[i].axisX;
      packed.shapes[(i * 4) + 3] = arcs[i].axisY;
      packed.spans[(i * 2) + 0] = arcs[i].startDeg * kDegToRad;
      packed.spans[(i * 2) + 1] = arcs[i].endDeg * kDegToRad;
    }
    return packed;
  }
  constexpr auto kFingerprintPacked = pack(kFingerprintArcs);
  constexpr auto kFacePacked = pack(kFaceArcs);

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

  // Distance to each arc (an ellipse arc, round caps at the ends). The nearest arc decides the colour: fill up to its
  // share of progress, track after. u_glow adds a soft accent halo around the filled arcs.
  constexpr char kFragmentShaderSource[] = R"(
precision highp float;

#define MAX_SEGMENTS 28

uniform vec2 u_rect_size;
uniform vec4 u_track;
uniform vec4 u_fill;
uniform float u_stroke;
uniform float u_progress;
uniform float u_glow;
// centre.xy and axes.xy of each arc's ellipse, in the unit square.
uniform vec4 u_shapes[MAX_SEGMENTS];
// start and end angle (radians, clockwise from the top).
uniform vec2 u_spans[MAX_SEGMENTS];
uniform float u_segment_count;
varying vec2 v_pixel;

const float TWO_PI = 6.28318530718;

void main() {
    // The figure fills 90 % of the node: the rest is room for the glow.
    float unit = min(u_rect_size.x, u_rect_size.y) * 0.5 * 0.9;
    vec2 q = (v_pixel - u_rect_size * 0.5) / unit;

    float best = 1e6;
    float bestMask = 0.0;
    for (int i = 0; i < MAX_SEGMENTS; ++i) {
        if (float(i) >= u_segment_count) {
            break;
        }
        vec2 center = u_shapes[i].xy;
        vec2 axes = u_shapes[i].zw;
        float a0 = u_spans[i].x;
        float a1 = u_spans[i].y;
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
  m_shapesLocation = glGetUniformLocation(m_program.id(), "u_shapes");
  m_spansLocation = glGetUniformLocation(m_program.id(), "u_spans");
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
      || m_shapesLocation < 0
      || m_spansLocation < 0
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
  m_shapesLocation = -1;
  m_spansLocation = -1;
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

  const bool face = style.figure == BiometricFigure::Face;
  auto facePacked = kFacePacked;
  if (face) {
    const auto mouth = pack(std::array<Arc, 1>{mouthArc(style.smile)});
    std::ranges::copy(mouth.shapes, facePacked.shapes.end() - 4);
    std::ranges::copy(mouth.spans, facePacked.spans.end() - 2);
  }
  const GLfloat* shapes = face ? facePacked.shapes.data() : kFingerprintPacked.shapes.data();
  const GLfloat* spans = face ? facePacked.spans.data() : kFingerprintPacked.spans.data();
  const auto count = static_cast<GLsizei>(face ? kFaceArcs.size() : kFingerprintArcs.size());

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
  glUniform4fv(m_shapesLocation, count, shapes);
  glUniform2fv(m_spansLocation, count, spans);
  glUniform1f(m_segmentCountLocation, static_cast<float>(count));
  glUniformMatrix3fv(m_transformLocation, 1, GL_FALSE, transform.m.data());
  const auto posAttr = static_cast<GLuint>(m_positionLocation);
  glVertexAttribPointer(posAttr, 2, GL_FLOAT, GL_FALSE, 0, vertices.data());
  glEnableVertexAttribArray(posAttr);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glDisableVertexAttribArray(posAttr);
}
