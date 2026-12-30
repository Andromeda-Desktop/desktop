#pragma once

#include "render/core/damage_region.h"
#include "render/core/mat3.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// A picture with parts that move on their own: what an animated SVG becomes once it is read (live_svg.h). Nothing is
// drawn from the file again after that: a frame only moves textures and lines that are on the GPU already.
namespace live {

  // One endless SMIL animation of a transform or of the opacity.
  struct Motion {
    enum class Kind : std::uint8_t { Translate, Rotate, Scale, Opacity };
    Kind kind = Kind::Translate;
    bool discrete = false;
    double begin = 0.0; // s
    double duration = 1.0;
    std::vector<double> times;                  // 0..1, as many as values
    std::vector<std::array<float, 3>> values;   // x y, or angle cx cy (degrees), or sx sy, or the opacity
    std::vector<std::array<float, 4>> splines;  // the easing of each step; empty: linear

    // Nothing before it begins.
    [[nodiscard]] std::optional<std::array<float, 3>> at(double seconds) const;
    [[nodiscard]] static Mat3 matrix(Kind kind, const std::array<float, 3>& value);
  };

  // What an element and each group it is in do to it: `rest` always, or `placed` in place of it while motions run.
  struct Step {
    Mat3 rest = Mat3::identity();   // the transform attribute
    Mat3 placed = Mat3::identity(); // what stays of it under the motions: all (additive="sum"), or nothing
    std::vector<Motion> motions;

    [[nodiscard]] Mat3 at(double seconds) const;
  };

  struct Vertex {
    float x = 0.0F;
    float y = 0.0F;
    float nx = 0.0F; // from the middle of the line to its side, half the line's width long
    float ny = 0.0F;
    float side = 0.0F; // -1 or 1
    std::array<std::uint8_t, 4> color{};
  };

  struct Part {
    std::vector<std::shared_ptr<const Step>> steps; // outermost first
    std::vector<Motion> fades;
    float opacity = 1.0F;                           // before a fade begins
    // Where its pixels are before the steps.
    DamageRect bounds;
    // A picture over `bounds`, premultiplied RGBA...
    int width = 0;
    int height = 0;
    // Emptied once they are on the GPU: a scene that outlives its context is read again.
    mutable std::vector<std::uint8_t> pixels;
    bool opaque = false;
    // ...or lines, a triangle strip.
    std::vector<Vertex> lines;

    [[nodiscard]] bool moves() const noexcept;
    [[nodiscard]] Mat3 transform(double seconds) const;
    [[nodiscard]] float alpha(double seconds) const;
  };

  struct Scene {
    std::uint64_t id = 0; // unique per read: the GPU copies are cached by it
    float width = 0.0F;   // of the drawing, in its own units
    float height = 0.0F;
    std::vector<Part> parts; // bottom first

    // How fast anything moves around now, in units of `pixel` (drawing units per pixel) a second, over the visible
    // area; a fade counts by its steps of a 255th.
    [[nodiscard]] float speed(double seconds, const DamageRect& visible, float pixel) const;
    // Where the moving parts are, in drawing units; empty: nothing moves.
    [[nodiscard]] std::optional<DamageRect> movingBounds(double seconds) const;
    [[nodiscard]] std::size_t bytes() const noexcept;
  };

  // The largest and the smallest stretch of a transform.
  [[nodiscard]] std::array<float, 2> stretch(const Mat3& m) noexcept;

} // namespace live
