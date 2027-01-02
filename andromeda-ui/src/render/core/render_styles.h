#pragma once

#include "render/core/color.h"
#include "render/core/texture_handle.h"

#include <array>
#include <cstdint>

enum class FillMode {
  None,
  Solid,
  LinearGradient,
};

enum class GradientDirection {
  Horizontal,
  Vertical,
};

enum class CornerShape {
  Convex,
  Concave,
};

struct CornerShapes {
  CornerShape tl = CornerShape::Convex;
  CornerShape tr = CornerShape::Convex;
  CornerShape br = CornerShape::Convex;
  CornerShape bl = CornerShape::Convex;
};

constexpr bool operator==(const CornerShapes& lhs, const CornerShapes& rhs) noexcept {
  return lhs.tl == rhs.tl && lhs.tr == rhs.tr && lhs.br == rhs.br && lhs.bl == rhs.bl;
}

struct RectInsets {
  float left = 0.0F;
  float top = 0.0F;
  float right = 0.0F;
  float bottom = 0.0F;
};

constexpr bool operator==(const RectInsets& lhs, const RectInsets& rhs) noexcept {
  return lhs.left == rhs.left && lhs.top == rhs.top && lhs.right == rhs.right && lhs.bottom == rhs.bottom;
}

// Per-corner radii: top-left, top-right, bottom-right, bottom-left.
// Implicit construction from a single float sets all four corners uniformly,
// so existing `.radius = value` assignments continue to compile unchanged.
struct Radii {
  float tl = 0.0F;
  float tr = 0.0F;
  float br = 0.0F;
  float bl = 0.0F;

  Radii() = default;
  /* implicit */ Radii(float r) : tl(r), tr(r), br(r), bl(r) {} // NOLINT(google-explicit-constructor)
  Radii(float tlv, float trv, float brv, float blv) : tl(tlv), tr(trv), br(brv), bl(blv) {}
};

constexpr bool operator==(const Radii& lhs, const Radii& rhs) noexcept {
  return lhs.tl == rhs.tl && lhs.tr == rhs.tr && lhs.br == rhs.br && lhs.bl == rhs.bl;
}

struct GradientStop {
  float position = 0.0F;
  Color color{};
};

constexpr bool operator==(const GradientStop& lhs, const GradientStop& rhs) noexcept {
  return lhs.position == rhs.position && lhs.color == rhs.color;
}

// Linear-gradient darkening applied to an image's texels inside the image draw, so the image and
// its scrim resolve to a single antialiased edge instead of two stacked rounded rects. Only the
// color is affected; transparent texels stay transparent.
struct ImageScrim {
  GradientDirection direction = GradientDirection::Horizontal;
  std::array<GradientStop, 4> stops{};
  bool enabled = false;
};

constexpr bool operator==(const ImageScrim& lhs, const ImageScrim& rhs) noexcept {
  return lhs.enabled == rhs.enabled && lhs.direction == rhs.direction && lhs.stops == rhs.stops;
}

// An alpha ramp along one axis in local px: 0 before the first stop, rising to 1 at the second, 1 until the third, falling
// to 0 at the fourth. Off where a pair does not rise.
struct ImageFade {
  std::array<float, 4> stops{};
  bool horizontal = false;
};

// What hides part of an image: the alpha of a texture, of which `rect` (u, v, width, height) lies over the image's box.
struct ImageCutout {
  TextureId texture;
  std::array<float, 4> rect{0.0F, 0.0F, 1.0F, 1.0F};
  // The other way round: only what the texture covers shows.
  bool inverted = false;
  bool operator==(const ImageCutout&) const = default;
};

// How the rect draws its soft edge; see setDropShadow.
enum class OuterShadow : std::uint8_t { None, Drop, Glow };

struct RoundedRectStyle {
  Color fill{};
  Color border{};
  FillMode fillMode = FillMode::Solid;
  GradientDirection gradientDirection = GradientDirection::Horizontal;
  std::array<GradientStop, 4> gradientStops{};
  CornerShapes corners{};
  RectInsets logicalInset{};
  Radii radius;
  float softness = 1.0F;
  bool noAa = false;
  bool invertFill = false;
  // With invertFill: the border runs round the outside of the hole, not along the edge of the rect.
  bool borderRoundHole = false;
  float borderWidth = 0.0F;
  // Dashed border: dash and gap lengths along the edge, in the same units as borderWidth; 0 = solid. The pattern is
  // stretched so a whole number of dashes fits the perimeter. Uses the top-left radius for every corner.
  float borderDash = 0.0F;
  float borderGap = 0.0F;
  OuterShadow outerShadow = OuterShadow::None;
  float shadowCutoutOffsetX = 0.0F;
  float shadowCutoutOffsetY = 0.0F;
  bool shadowExclusion = false;
  float shadowExclusionOffsetX = 0.0F;
  float shadowExclusionOffsetY = 0.0F;
  float shadowExclusionWidth = 0.0F;
  float shadowExclusionHeight = 0.0F;
  CornerShapes shadowExclusionCorners{};
  RectInsets shadowExclusionLogicalInset{};
  Radii shadowExclusionRadius;
};

// Drop: only the soft edge around the shape is drawn (the area under it stays clear). Glow: the shape fills too,
// so the fill fades out over 2 x softness centred on its edge.
// Makes `style` the drop shadow of a shape drawn `offsetY` above it: the edge fades over `blur`, and the area under
// the shape stays clear. Without outerShadow, softness only antialiases a hard edge.
constexpr void setDropShadow(RoundedRectStyle& style, float blur, float offsetY) noexcept {
  style.outerShadow = OuterShadow::Drop;
  // The shader fades over 2 x softness centred on the edge.
  style.softness = blur * 0.5F;
  style.shadowCutoutOffsetY = offsetY;
}

constexpr bool operator==(const RoundedRectStyle& lhs, const RoundedRectStyle& rhs) noexcept {
  return lhs.fill == rhs.fill
      && lhs.border == rhs.border
      && lhs.fillMode == rhs.fillMode
      && lhs.gradientDirection == rhs.gradientDirection
      && lhs.corners == rhs.corners
      && lhs.gradientStops == rhs.gradientStops
      && lhs.logicalInset == rhs.logicalInset
      && lhs.radius == rhs.radius
      && lhs.softness == rhs.softness
      && lhs.noAa == rhs.noAa
      && lhs.invertFill == rhs.invertFill
      && lhs.borderRoundHole == rhs.borderRoundHole
      && lhs.borderWidth == rhs.borderWidth
      && lhs.borderDash == rhs.borderDash
      && lhs.borderGap == rhs.borderGap
      && lhs.outerShadow == rhs.outerShadow
      && lhs.shadowCutoutOffsetX == rhs.shadowCutoutOffsetX
      && lhs.shadowCutoutOffsetY == rhs.shadowCutoutOffsetY
      && lhs.shadowExclusion == rhs.shadowExclusion
      && lhs.shadowExclusionOffsetX == rhs.shadowExclusionOffsetX
      && lhs.shadowExclusionOffsetY == rhs.shadowExclusionOffsetY
      && lhs.shadowExclusionWidth == rhs.shadowExclusionWidth
      && lhs.shadowExclusionHeight == rhs.shadowExclusionHeight
      && lhs.shadowExclusionCorners == rhs.shadowExclusionCorners
      && lhs.shadowExclusionLogicalInset == rhs.shadowExclusionLogicalInset
      && lhs.shadowExclusionRadius == rhs.shadowExclusionRadius;
}

struct SpinnerStyle {
  Color color{};
  float thickness = 2.0F;
};

struct CountdownRingStyle {
  Color color{};
  float thickness = 6.0F;
  float progress = 1.0F;
};

// What a FingerprintNode draws: a fingerprint whorl, or the features of a face in a ring of scan dashes.
enum class BiometricFigure : std::uint8_t { Fingerprint, Face };

// An enrollment figure drawn as arcs: `track` where not yet filled, `fill` where filled; progress 0..1 fills the arcs
// in order.
struct FingerprintStyle {
  BiometricFigure figure = BiometricFigure::Fingerprint;
  Color track{};
  Color fill{};
  float stroke = 6.0F;
  float progress = 0.0F;
  // 0..1: a soft halo around the filled arcs (the enrollment succeeded).
  float glow = 0.0F;
  // The face only, 0..1: the mouth is a level line at 0 and curves to the full smile at 1.
  float smile = 0.0F;
};

enum class ScreenCornerPosition : std::uint8_t {
  TopLeft,
  TopRight,
  BottomRight,
  BottomLeft,
};

struct ScreenCornerStyle {
  Color color = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  ScreenCornerPosition position = ScreenCornerPosition::TopLeft;
  float exponent = 4.0F;
};

constexpr bool operator==(const ScreenCornerStyle& lhs, const ScreenCornerStyle& rhs) noexcept {
  return lhs.color == rhs.color && lhs.position == rhs.position && lhs.exponent == rhs.exponent;
}

enum class AudioSpectrumOrientation : std::uint8_t {
  Horizontal,
  Vertical,
};

// Wave mode renders from this many control points, so wave visualizers request exactly this
// many spectrum bands and ignore their `bands` setting.
inline constexpr int kAudioSpectrumWaveBands = 32;

struct AudioSpectrumStyle {
  Color color1{};
  Color color2{};
  AudioSpectrumOrientation orientation = AudioSpectrumOrientation::Horizontal;
  bool mirrored = false;
  bool reversed = false;
  bool centered = false;
  bool wave = false;
};

constexpr bool operator==(const AudioSpectrumStyle& lhs, const AudioSpectrumStyle& rhs) noexcept {
  return lhs.color1 == rhs.color1
      && lhs.color2 == rhs.color2
      && lhs.orientation == rhs.orientation
      && lhs.mirrored == rhs.mirrored
      && lhs.reversed == rhs.reversed
      && lhs.centered == rhs.centered
      && lhs.wave == rhs.wave;
}

enum class FancyAudioVisualizerMode : std::uint8_t {
  Bars,
  Wave,
  Rings,
  BarsRings,
  WaveRings,
  All,
};

struct FancyAudioVisualizerStyle {
  Color primaryColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  Color secondaryColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  FancyAudioVisualizerMode mode = FancyAudioVisualizerMode::BarsRings;
  float time = 0.0F;
  float sensitivity = 1.5F;
  float rotationSpeed = 0.5F;
  float barWidth = 0.6F;
  float ringOpacity = 0.8F;
  float bloomIntensity = 0.5F;
  float waveThickness = 1.0F;
  float innerDiameter = 0.7F;
  float cornerRadius = 12.0F;
};

constexpr bool operator==(const FancyAudioVisualizerStyle& lhs, const FancyAudioVisualizerStyle& rhs) noexcept {
  return lhs.primaryColor == rhs.primaryColor
      && lhs.secondaryColor == rhs.secondaryColor
      && lhs.mode == rhs.mode
      && lhs.time == rhs.time
      && lhs.sensitivity == rhs.sensitivity
      && lhs.rotationSpeed == rhs.rotationSpeed
      && lhs.barWidth == rhs.barWidth
      && lhs.ringOpacity == rhs.ringOpacity
      && lhs.bloomIntensity == rhs.bloomIntensity
      && lhs.waveThickness == rhs.waveThickness
      && lhs.innerDiameter == rhs.innerDiameter
      && lhs.cornerRadius == rhs.cornerRadius;
}

enum class EffectType : std::uint8_t { None, Sun, Snow, Rain, Cloud, Fog, Stars };

struct EffectStyle {
  EffectType type = EffectType::None;
  float time = 0.0F;
  float radius = 0.0F;
  Color bgColor{};
};

struct GraphStyle {
  Color lineColor1{};
  float count1 = 0.0F;
  float scroll1 = 1.0F;

  Color lineColor2{};
  float count2 = 0.0F;
  float scroll2 = 1.0F;

  Color lineColor3{};
  float count3 = 0.0F;
  float scroll3 = 1.0F;

  float lineWidth = 1.5F;
  float graphFillOpacity = 0.15F;
  float aaSize = 0.5F;
};
