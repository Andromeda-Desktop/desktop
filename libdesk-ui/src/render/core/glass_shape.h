#pragma once

#include <cstdint>
#include <vector>

// The box of one glyph in a coverage's pixels, right and bottom excluded.
struct GlassGlyph {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
  bool operator==(const GlassGlyph&) const = default;
};

// Something drawn as coverage (clock digits), one byte per pixel, over a rect in surface coordinates.
struct GlassCoverage {
  std::vector<std::uint8_t> alpha;
  int pixelWidth = 0;
  int pixelHeight = 0;
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  // The digits and letters in it, not its punctuation.
  std::vector<GlassGlyph> glyphs;
  bool operator==(const GlassCoverage&) const = default;
};

// The same as the distance map the compositor cuts glass with (dsk_surface_v1.set_glass_mask_shape, which describes the
// pixels). Lengths are surface px.
struct GlassShape {
  std::vector<std::uint32_t> pixels;
  int pixelWidth = 0;
  int pixelHeight = 0;
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  float spread = 0.0F;
  float thickness = 0.0F;
};

// Clear surface px a coverage needs around its shape: the glass draws a line just outside the outline.
inline constexpr int kGlassShapeMargin = 2;

// Empty for a coverage that is empty or clear. Needs no renderer, so a worker can run it.
[[nodiscard]] GlassShape glassShape(const GlassCoverage& coverage);
