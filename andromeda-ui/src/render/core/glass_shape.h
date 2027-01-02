#pragma once

#include <cstdint>
#include <span>
#include <vector>

// Something drawn as coverage (clock digits), one byte per pixel, over a rect in surface coordinates.
struct GlassCoverage {
  std::vector<std::uint8_t> alpha;
  int pixelWidth = 0;
  int pixelHeight = 0;
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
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

// Clear surface px a coverage needs around its shape: the glass casts a soft shadow outside the outline.
inline constexpr int kGlassShapeMargin = 12;

// The same over fewer pixels, as few as it takes to be at most `most`.
[[nodiscard]] GlassCoverage coarser(const GlassCoverage& coverage, int most);

// Empty for a coverage that is empty or clear. Needs no renderer, so a worker can run it.
[[nodiscard]] GlassShape glassShape(const GlassCoverage& coverage);

// The pixels of set_glass_mask_front for what stands in front, `alpha` one byte per pixel: alpha as it is, and in red
// the soft shadow it casts on the glass behind it. `scale`: pixels per surface px.
[[nodiscard]] std::vector<std::uint32_t>
glassFront(std::span<const std::uint8_t> alpha, int width, int height, float scale);
