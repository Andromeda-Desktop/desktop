#pragma once

#include "render/core/glass_shape.h"
#include "render/core/wallpaper_types.h"

#include <cstdint>
#include <span>
#include <vector>

// A wallpaper's picture with its foreground mask; both may be smaller than the wallpaper itself.
struct DepthMask {
  // RGBA: the picture's colour, and in alpha the mask (255 = stands in front).
  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  // The wallpaper's own size.
  int sourceWidth = 0;
  int sourceHeight = 0;
  // The mask is the picture's own and its edges are right as they are, not found in the picture.
  bool exact = false;
  // What stands in front sways: by this share of the picture's width at most.
  float sway = 0.0F;
};

// How the wallpaper lies on the screen, as its WallpaperNode draws it. Lengths are surface px.
struct DepthView {
  float screenWidth = 0.0F;
  float screenHeight = 0.0F;
  WallpaperFillMode fillMode = WallpaperFillMode::Crop;
  WallpaperSpanParams span{};
  bool operator==(const DepthView&) const = default;
};

// A rect of the screen and the pixels it is sampled at.
struct DepthBox {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  int pixelWidth = 0;
  int pixelHeight = 0;
  bool operator==(const DepthBox&) const = default;
};

[[nodiscard]] inline DepthBox depthBox(const GlassCoverage& coverage) {
  return {
      .x = coverage.x,
      .y = coverage.y,
      .width = coverage.width,
      .height = coverage.height,
      .pixelWidth = coverage.pixelWidth,
      .pixelHeight = coverage.pixelHeight,
  };
}

// The mask and the picture as the screen shows them over `box` grown by `margin` box pixels on every side.
struct DepthSample {
  std::vector<std::uint8_t> mask;
  std::vector<std::uint8_t> rgb;
  // 0 = outside the picture; mask and rgb there continue its edge.
  std::vector<std::uint8_t> inside;
  int width = 0;
  int height = 0;
};

[[nodiscard]] DepthSample sampleDepth(const DepthMask& mask, const DepthView& view, const DepthBox& box, int margin);

// Moves the edge of a coarse `mask` onto the edges of its picture `rgb` (guided filter, He et al.) and narrows it to
// one or two pixels. Nothing is in front further than `radius` from where the coarse mask is.
[[nodiscard]] std::vector<std::uint8_t> refineDepthFront(
    std::span<const std::uint8_t> mask, std::span<const std::uint8_t> rgb, int width, int height, int radius
);

// What stands in front inside `box`, one byte per pixel; empty when nothing does. Outside the picture nothing is.
[[nodiscard]] std::vector<std::uint8_t>
cropDepthFront(const DepthMask& mask, const DepthView& view, const DepthBox& box);

// What stands in front over the whole screen, found once: any box of it is cut on the spot, for a clock that moves.
struct DepthScreen {
  // One byte per pixel; empty when nothing stands in front.
  std::vector<std::uint8_t> front;
  int width = 0;
  int height = 0;
  // Pixels of it per surface px.
  float scale = 1.0F;
  // What stands in front inside `box`, one byte per pixel; empty when nothing does.
  [[nodiscard]] std::vector<std::uint8_t> crop(const DepthBox& box) const;
  // The share of `box` that is hidden, near enough to say so: from a few points of it.
  [[nodiscard]] float hidden(const DepthBox& box) const;
};

// `scale`: pixels per surface px; fewer on a screen that would take more than a clock's edge can show.
[[nodiscard]] DepthScreen depthScreen(const DepthMask& mask, const DepthView& view, float scale);

// The share of `coverage`'s ink that `front`, its size, hides.
[[nodiscard]] float hiddenShare(const GlassCoverage& coverage, std::span<const std::uint8_t> front);

// The time stays readable and the depth looks right behind `front`. `every`: the clock's glass with each digit place
// showing 0, then 1 to 9, all the size of `front`, so the answer holds at every minute. A digit is connected ink; a mark
// of the time, much lower than the digits, may go behind the scene whole. `front` hides at most 45 % of the digits and
// at most 65 % of any one; of the digits it hides more than 20 % of, it leaves none in four visible pieces and over the
// whole time at most two in more than one; and at most 14 % of what stands in front is see-through away from the rim of an edge.
[[nodiscard]] bool depthFrontReadable(std::span<const GlassCoverage> every, std::span<const std::uint8_t> front);

// The same for the clock in `box` over `mask`, wherever what stands in front sways to. `front`: its cut at rest.
[[nodiscard]] bool depthReadable(
    const DepthMask& mask, const DepthView& view, const DepthBox& box, std::span<const GlassCoverage> every,
    std::span<const std::uint8_t> front
);
