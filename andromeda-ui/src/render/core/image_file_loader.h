#pragma once

#include "render/core/color.h"
#include "render/core/texture_handle.h"

#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

class TextureManager;

struct LoadedImageFile {
  std::vector<std::uint8_t> rgba;
  int width = 0;
  int height = 0;
  // Decoded dimensions before any crop/resize (SVG: rasterized size).
  int sourceWidth = 0;
  int sourceHeight = 0;
};

[[nodiscard]] std::expected<LoadedImageFile, std::string>
loadImageFile(const std::string& path, int targetSize = 0, bool centerSquareCrop = false);

// Decodes encoded image bytes (raster or SVG) held in memory, without a path or data URI.
[[nodiscard]] std::expected<LoadedImageFile, std::string>
loadImageData(const std::vector<std::uint8_t>& data, int targetSize = 0, bool centerSquareCrop = false);

// Decodes and uploads an image file; an invalid handle when it does not load. A free function, not a TextureManager
// virtual, so binaries that never load images link no decoders.
[[nodiscard]] TextureHandle
loadTextureFile(TextureManager& textures, const std::string& path, int targetSize = 0, bool mipmap = false);

// A picture's brightness in a coarse grid, top row first: each cell is the sRGB grey with the cell's mean luminance.
struct LumaGrid {
  int columns = 0;
  int rows = 0;
  std::vector<std::uint8_t> cells;
  // Each cell's mean colour in sRGB, as `cells` is ordered; empty for a grid of greys.
  std::vector<std::array<std::uint8_t, 3>> colours = {};
  [[nodiscard]] bool empty() const noexcept { return cells.empty(); }
  bool operator==(const LumaGrid&) const = default;
};

// Cells on a grid's longer side, at most.
inline constexpr int kLumaGridSide = 128;

// The grid of an RGBA buffer; empty without pixels.
[[nodiscard]] LumaGrid
rgbaLumaGrid(const std::vector<std::uint8_t>& rgba, int width, int height, bool bottomRowFirst = false);

// The one-cell grid of a plain colour.
[[nodiscard]] LumaGrid colorLumaGrid(const Color& color);
