#pragma once

#include "render/core/glass_shape.h"
#include "render/core/wallpaper_types.h"

#include <cstdint>
#include <span>
#include <vector>

// A wallpaper's foreground mask, 255 = stands in front; `pixels` may be smaller than the wallpaper itself.
struct DepthMask {
  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  // The wallpaper's own size.
  int sourceWidth = 0;
  int sourceHeight = 0;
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

// What stands in front inside `box`, one byte per pixel; empty when nothing does. Outside the picture nothing is.
[[nodiscard]] std::vector<std::uint8_t> cropDepthFront(const DepthMask& mask, const DepthView& view, const DepthBox& box);

// The time stays readable behind `front` (the size of the coverage): it hides at most 35 % of all the coverage and at
// most half of any one glyph.
[[nodiscard]] bool depthFrontReadable(const GlassCoverage& coverage, std::span<const std::uint8_t> front);
